#include "cli_unpack.hpp"

#include "cli_console.hpp"
#include "cli_then.hpp"
#include "existing.hpp"
#include "folder.hpp"
#include "folder_job.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "process.hpp"
#include "sfv.hpp"
#include "unpack_child.hpp"
#include "unpack_rows.hpp"
#include "unpack_set.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace grab::cli_unpack {

namespace {

namespace fs = std::filesystem;
using unpack_rows::Entry;
using unpack_rows::Ready;
using unpack_rows::Row;

// As a download's [q]uit at a question (cli_download.hpp's exit_aborted).
constexpr int exit_quit = 3;
// The clashes a question lists; it counts the rest.
constexpr std::size_t clashes_listed = 10;

// A relative local path with '/' between its folders, as unpack_set takes it.
std::string slashed(const fs::path& rel) {
    std::string s = util::path_to_utf8(rel);
    std::ranges::replace(s, '\\', '/');
    return s;
}

// The last part of an entry's path.
std::string file_name(std::string_view path) {
    const auto at = path.find_last_of('/');
    return std::string(at == std::string_view::npos ? path : path.substr(at + 1));
}

// `message` without the child's or the decision's own start ("Unpack failed: ", "Can't unpack: "),
// for the command's line that names the set itself.
std::string without(std::string_view message, std::string_view start) {
    if (message.starts_with(start)) message.remove_prefix(start.size());
    return std::string(message);
}

// "  a.txt  (yours: 5 B, 2024-01-02; the archive's: 7 B, 2025-03-04)"
std::string clash_line(const unpack::Clash& c) {
    const auto when = [](std::optional<std::int64_t> t) { return t ? ", " + util::local_date(*t) : std::string(); };
    const std::string yours = c.folder ? std::string("a folder") : util::format_size(c.there_size) + when(c.there_modified);
    return std::format("  {}  (yours: {}; the archive's: {}{})", c.entry, yours, util::format_size(c.size), when(c.modified));
}

// The first part that isn't this run's own (decide's not_own): none of its picks brought it, or one
// ended with your file at its name (a Skip, a Keep both); "" when every part is.
std::string foreign_part(const unpack_rows::Found& f, const std::vector<Entry>& entries) {
    for (const std::size_t e : f.parts) {
        if (e == unpack_rows::no_entry) continue;
        const Entry& part = entries[e];
        if (part.row == Row::done ? !part.servers : part.row == Row::none || part.row == Row::skipped) return file_name(part.path);
    }
    return {};
}

// The .sfv files' names among `entries` on disk under `root` (they tell the sets' last parts).
void read_sfv(std::vector<Entry>& entries, const fs::path& root) {
    for (auto& e : entries) {
        if (!e.on_disk || !unpack_rows::is_sfv(e.path)) continue;
        if (auto loaded = sfv::load(root / util::path_from_utf8(e.path))) {
            for (auto& line : loaded->lines) e.sfv_names.push_back(std::move(line.name));
        }
    }
}

} // namespace

int exit_code(int downloads, bool stopped, bool quit, bool unpack_failed) {
    if (stopped) return proc::exit_stopped;
    if (downloads != 0) return downloads;
    if (quit) return exit_quit;
    return unpack_failed ? exit_unpack_failed : 0;
}

std::vector<Entry> on_disk(const fs::path& folder) {
    std::vector<Entry> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code file_ec;
        if (!it->is_regular_file(file_ec)) continue;
        out.push_back(Entry{.path = util::path_to_utf8(it->path().filename()),
                            .on_disk = true,
                            .row = Row::none,
                            .fetched = false,
                            .servers = false,
                            .verified = false,
                            .declined = false,
                            .sfv_names = {},
                            .ref = -1});
    }
    read_sfv(out, folder);
    return out;
}

std::vector<Entry> with_picks(std::span<const FilePick> picks, const fs::path& folder, std::vector<Entry> disk) {
    const auto folder_key = local::key(folder.lexically_normal());
    std::map<fs::path::string_type, std::size_t> by_name;
    for (std::size_t k = 0; k < disk.size(); ++k) by_name.emplace(local::key(util::path_from_utf8(disk[k].path)), k);
    for (std::size_t k = 0; k < picks.size(); ++k) {
        const FilePick& pick = picks[k];
        if (local::key(pick.target.parent_path().lexically_normal()) != folder_key) continue;
        const bool done = pick.row == Row::done;
        Entry e{.path = util::path_to_utf8(pick.target.filename()),
                .on_disk = false,
                .row = pick.row,
                .fetched = done && pick.fetched,
                .servers = done && pick.servers,
                .verified = done && pick.verified,
                .declined = false,
                .sfv_names = {},
                .ref = static_cast<int>(k)};
        const auto name = local::key(pick.target.filename());
        if (const auto at = by_name.find(name); at != by_name.end()) {
            e.on_disk = disk[at->second].on_disk;
            e.sfv_names = std::move(disk[at->second].sfv_names);
            disk[at->second] = std::move(e);
        } else {
            by_name.emplace(name, disk.size());
            disk.push_back(std::move(e));
        }
    }
    return disk;
}

std::vector<Entry> tree_entries(const folder::Tree& tree, const local::Mapping& mapping) {
    std::vector<Entry> out;
    out.reserve(tree.files.size());
    for (std::size_t k = 0; k < tree.files.size(); ++k) {
        const folder::File& f = tree.files[k];
        Entry e{.path = slashed(local::relative(f.path, mapping)),
                .on_disk = f.status == folder::State::done,
                .row = unpack_rows::folder_file_row(f.status, Row::done, f.connection),
                .fetched = f.fetched,
                .servers = f.status == folder::State::done && f.local.empty(),
                .verified = f.verified,
                .declined = false,
                .sfv_names = {},
                .ref = static_cast<int>(k)};
        // Keep both put the server's file under another name: the one at this name is the user's own.
        if (!f.local.empty()) {
            e.row = Row::none;
            e.on_disk = true;
        }
        out.push_back(std::move(e));
    }
    return out;
}

std::string progress_words(std::string_view name, std::size_t parts, const std::optional<unpack::Progress>& p) {
    const std::string set = std::format("{} ({} {})", name, parts, parts == 1 ? "part" : "parts");
    if (!p) return "Unpacking " + set;
    const auto percent = p->total > 0 ? static_cast<int>(static_cast<double>(std::min(p->done, p->total)) * 100.0 /
                                                         static_cast<double>(p->total))
                                      : 0;
    switch (p->stage) {
    case unpack::Stage::sfv: return std::format("Checking {} against its .sfv {}%", set, percent);
    case unpack::Stage::move: return std::format("Unpacking {}: moving {} of {} files into place", set, p->done, p->total);
    case unpack::Stage::unpack: break;
    }
    return std::format("Unpacking {} {}%", set, percent);
}

Child real_child(fs::path grab_exe, std::stop_token stop) {
    return [grab_exe = std::move(grab_exe), stop = std::move(stop)](const unpack::Request& request,
                                                                    const std::function<void(const unpack::Event&)>& event) {
        return unpack::run_child(request, unpack::ChildRun{.grab_exe = grab_exe,
                                                           .stop = stop,
                                                           .event = event,
                                                           .memory = unpack::child_memory,
                                                           .silence = unpack::child_silence});
    };
}

Unpacker::Unpacker(Setup setup) : s_(std::move(setup)) {}

Went Unpacker::after_file(std::span<const FilePick> picks, std::size_t at, const local::Mapping& mapping) {
    if (at >= picks.size()) return Went::ok;
    const fs::path folder = picks[at].target.parent_path();
    return sets(with_picks(picks, folder, on_disk(folder)), folder, true, false, mapping);
}

Went Unpacker::after_folder(std::vector<Entry> entries, const fs::path& root, bool dir_is_dest, const local::Mapping& mapping) {
    read_sfv(entries, root);
    return sets(entries, root, false, dir_is_dest, mapping);
}

Went Unpacker::sets(const std::vector<Entry>& entries, const fs::path& root, bool file_picks, bool dir_is_dest,
                    const local::Mapping& mapping) {
    Went went = Went::ok;
    for (const auto& f : unpack_rows::sets_among(entries)) {
        // File picks: only the sets the run's picks bring, a part or an .sfv of theirs.
        const auto brought = [&](std::size_t e) { return e != unpack_rows::no_entry && entries[e].row != Row::none; };
        if (file_picks && !std::ranges::any_of(f.parts, brought) && !std::ranges::any_of(f.sfv, brought)) continue;
        const auto key = local::key((root / util::path_from_utf8(unpack_set::path_of(f.set, f.set.parts.front()))).lexically_normal());
        if (handled_.contains(key)) continue;
        // Never asked: only what this run downloaded unpacks. Its words never name the window's menu.
        const auto d = unpack_rows::decide(f, entries, false, false);
        if (d.ready == Ready::waiting) continue; // a later pick completes it
        handled_.insert(key);
        const auto placement = file_picks                               ? unpack::Placement::lone
                               : f.set.folder.empty() && dir_is_dest ? unpack::Placement::rule_folder
                                                                       : unpack::Placement::folder;
        const Went w = d.ready == Ready::ready ? one(f, entries, root, placement, mapping) : not_ready(f, entries, d);
        if (w == Went::stopped || w == Went::quit) return w;
        if (w == Went::failed) went = Went::failed;
    }
    return went;
}

Went Unpacker::not_ready(const unpack_rows::Found& f, const std::vector<Entry>& entries, const unpack_rows::Decision& d) {
    const std::string& name = f.set.base;
    switch (d.ready) {
    case Ready::missing:
        ++failures_;
        log::write("unpack", {"failed", name, d.why});
        s_.line->message(std::format("grab: error: unpacking {} failed: {}", name, without(d.why, "Unpack failed: ")));
        return Went::failed;
    case Ready::cannot:
        log::write("unpack", {"cannot", name, d.why});
        s_.line->message(std::format("grab: note: can't unpack {}: {}", name, d.why));
        return Went::ok;
    case Ready::not_own: {
        const std::string part = foreign_part(f, entries);
        s_.line->message(std::format("grab: note: {} not unpacked: {}", name,
                                     part.empty() ? std::string("its archives were already there")
                                                  : std::format("{} wasn't downloaded by this run", part)));
        return Went::ok;
    }
    case Ready::waiting:
    case Ready::ready:
    case Ready::dropped:
    case Ready::declined: break;
    }
    s_.line->message(std::format("grab: note: {} not unpacked: {}", name, d.why));
    return Went::ok;
}

Unpacker::Answer Unpacker::clash_answer(std::string_view name, const std::optional<unpack::Clashes>& clashes) {
    const std::size_t count = clashes ? std::max<std::size_t>(clashes->files.size() + clashes->more, 1) : 1;
    s_.line->message(std::format("grab: {} from the archive {} {} already there and {}:",
                                 count == 1 ? std::string("1 file") : std::format("{} files", count), name, count == 1 ? "is" : "are",
                                 count == 1 ? "differs" : "differ"));
    std::size_t listed = 0;
    if (clashes) {
        for (const auto& c : clashes->files) {
            if (listed == clashes_listed) break;
            s_.line->message(clash_line(c));
            ++listed;
        }
    }
    if (count > listed && listed > 0) s_.line->message(std::format("  ... and {} more", count - listed));
    // With no console to ask on, the unpack goes on without them (3.7), its archives kept.
    if (!s_.console || !s_.ask) {
        s_.line->message("grab: they are skipped; to say what to do without being asked, add --existing replace, both or skip");
        return Answer{.choice = existing::Choice::skip, .went = Went::ok};
    }
    // Local\grab-busy and keep-awake let go while the question waits (decision 5).
    const cli_then::Asking asking(s_.busy);
    Answer out{.choice = std::nullopt, .went = Went::quit};
    for (;;) {
        const auto typed = s_.ask("[r]eplace, [k]eep both, [s]kip, [q]uit: ");
        if (!typed || s_.stop.stop_requested()) {
            out.went = s_.stop.stop_requested() ? Went::stopped : Went::quit;
            break;
        }
        const auto answer = util::to_lower(util::trim(*typed));
        if (answer == "q" || answer == "quit") break;
        if (answer == "r" || answer == "replace") out.choice = existing::Choice::replace;
        else if (answer == "k" || answer == "keep both" || answer == "both") out.choice = existing::Choice::keep_both;
        else if (answer == "s" || answer == "skip") out.choice = existing::Choice::skip;
        if (out.choice) {
            out.went = Went::ok;
            break;
        }
    }
    return out;
}

void landed(FilePick& pick, const fs::path& at, bool present) {
    pick.servers = at == pick.target;
    pick.fetched = !present;
}

Went Unpacker::one(const unpack_rows::Found& f, const std::vector<Entry>& entries, const fs::path& root,
                   unpack::Placement placement, const local::Mapping& mapping) {
    const std::string& name = f.set.base;
    const std::size_t parts = f.set.parts.size();
    auto request = unpack_rows::request_for(f, entries, root, placement, mapping, s_.existing.value_or(existing::Choice::ask), s_.fate);
    log::write("unpack", {"start", name, util::path_to_utf8(request.target), std::format("{} parts", parts)});
    for (bool asked = false;;) {
        // What the child says besides its progress, kept for its end.
        std::mutex m;
        fs::path work;
        std::optional<unpack::Clashes> clashes;
        s_.line->show(progress_words(name, parts, std::nullopt), true);
        const unpack::Unpacked result = s_.child(request, [&](const unpack::Event& e) {
            if (const auto* p = std::get_if<unpack::Progress>(&e)) {
                s_.line->show(progress_words(name, parts, *p));
                return;
            }
            const std::scoped_lock lock(m);
            if (const auto* w = std::get_if<unpack::Work>(&e)) work = w->path;
            else if (const auto* c = std::get_if<unpack::Clashes>(&e)) clashes = *c;
        });
        // A child stopped, killed or crashed leaves its work folder: it goes now (3.6). One that ended
        // by itself removed its own; a file a failed move couldn't put back keeps it, and
        // remove_work_folder leaves it so.
        if (!work.empty() && result.end != unpack::End::done && result.end != unpack::End::clash) {
            if (const auto why = unpack::remove_work_folder(work); !why.empty()) {
                log::write("unpack", {"leftover", name, util::path_to_utf8(work), why});
            }
        }
        // Files already there that differ: asked once for the set, then the child runs again with the
        // answer (it never waits for one itself).
        if (result.end == unpack::End::clash && !asked && request.existing == existing::Choice::ask) {
            log::write("unpack", {"clash", name, result.message});
            const Answer answer = clash_answer(name, clashes);
            if (!answer.choice) {
                log::write("unpack", {"stopped", name, answer.went == Went::stopped ? "Ctrl+C" : "quit at the question"});
                return answer.went;
            }
            request.existing = *answer.choice;
            asked = true;
            continue;
        }
        return ended(f, entries, root, result);
    }
}

Went Unpacker::ended(const unpack_rows::Found& f, const std::vector<Entry>& entries, const fs::path& root,
                     const unpack::Unpacked& result) {
    const std::string& name = f.set.base;
    if (result.end == unpack::End::cancelled && s_.stop.stop_requested()) {
        log::write("unpack", {"stopped", name, "Ctrl+C"});
        s_.line->finish(std::format("stopped while unpacking {}", name));
        return Went::stopped;
    }
    log::write("unpack", {std::string(unpack::end_name(result.end)), name, result.message});
    switch (result.end) {
    case unpack::End::done: s_.line->finish(result.message); return Went::ok;
    case unpack::End::cannot:
        // A note, not a failure (3.11): a password, a split zip, a method or memory the readers lack.
        s_.line->message(std::format("grab: note: can't unpack {}: {}", name, without(result.message, "Can't unpack: ")));
        return Went::ok;
    case unpack::End::failed:
    case unpack::End::clash:
    case unpack::End::cancelled: break;
    }
    ++failures_;
    if (result.damaged.empty()) {
        s_.line->message(std::format("grab: error: unpacking {} failed: {}", name, without(result.message, "Unpack failed: ")));
        return Went::failed;
    }
    // A part its .sfv found damaged (3.7): deleted when this run fetched it and --verify didn't prove
    // it the server's, so the same command again downloads it; else the release (or your own file) is
    // damaged, and it stays.
    const fs::path folder = f.set.folder.empty() ? root : root / util::path_from_utf8(f.set.folder);
    for (const auto& damaged : result.damaged) {
        const auto part = std::ranges::find_if(f.parts, [&](std::size_t e) {
            return e != unpack_rows::no_entry &&
                   local::key(util::path_from_utf8(file_name(entries[e].path))) == local::key(util::path_from_utf8(damaged));
        });
        const auto how = part == f.parts.end() ? unpack_rows::Damage::kept : unpack_rows::damage_of(entries[*part]);
        std::string words = unpack_rows::damage_text(damaged, how);
        if (how == unpack_rows::Damage::refetch) {
            std::error_code ec;
            fs::remove(folder / util::path_from_utf8(damaged), ec);
            words = ec ? std::format("{} is damaged: it doesn't match the release's .sfv, and it couldn't be deleted ({})", damaged,
                                     ec.message())
                       : std::format("{} is damaged: it doesn't match the release's .sfv, so it was deleted; the same command "
                                     "again downloads it again",
                                     damaged);
        }
        s_.line->message(std::format("grab: error: unpacking {} failed: {}", name, words));
    }
    return Went::failed;
}

} // namespace grab::cli_unpack
