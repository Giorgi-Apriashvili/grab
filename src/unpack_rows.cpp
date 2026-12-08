#include "unpack_rows.hpp"

#include "existing.hpp"
#include "folder.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "unpack_set.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::unpack_rows {

namespace {

using json::Value;

// A path as Windows compares it, '/' and '\' alike.
std::filesystem::path::string_type key_of(std::string_view path) {
    return local::key(util::path_from_utf8(path).lexically_normal());
}

std::string file_name(std::string_view path) {
    const auto at = path.find_last_of("/\\");
    return std::string(at == std::string_view::npos ? path : path.substr(at + 1));
}

Value str(std::string s) { return Value::make_string(std::move(s)); }
Value num(double n) { return Value::make_number(n); }

// The folder part of `path` ("" at the top).
std::string folder_of(std::string_view path) {
    const auto at = path.find_last_of("/\\");
    return std::string(at == std::string_view::npos ? std::string_view() : path.substr(0, at));
}

} // namespace

bool is_sfv(std::string_view path) {
    return path.size() > 4 && local::key(util::path_from_utf8(path.substr(path.size() - 4))) == local::key(L".sfv");
}

Row folder_file_row(folder::State file, Row folder, bool connection) {
    switch (file) {
    case folder::State::queued:
    case folder::State::running: return folder == Row::paused || folder == Row::cancelled ? folder : Row::queued;
    case folder::State::paused: return folder == Row::cancelled ? Row::cancelled : Row::paused;
    case folder::State::failed:
        if (folder == Row::cancelled) return Row::cancelled;
        return folder == Row::retrying && connection ? Row::retrying : Row::failed;
    case folder::State::skipped: return Row::skipped;
    case folder::State::done: return Row::done;
    }
    return Row::none;
}

bool later_row_wins(bool earlier_asked, bool later_asked, bool later_cancelled) {
    return later_asked || (!earlier_asked && !later_cancelled);
}

std::vector<Found> sets_among(std::span<const Entry> entries) {
    std::vector<unpack_set::Listed> listed;
    listed.reserve(entries.size());
    std::map<std::filesystem::path::string_type, std::size_t> by_key;
    for (std::size_t k = 0; k < entries.size(); ++k) {
        listed.push_back(unpack_set::Listed{.path = entries[k].path, .sfv_names = entries[k].sfv_names});
        by_key.emplace(key_of(entries[k].path), k);
    }
    const auto at = [&](const std::string& path) {
        const auto it = by_key.find(key_of(path));
        return it == by_key.end() ? no_entry : it->second;
    };
    std::vector<Found> out;
    for (auto& set : unpack_set::find(listed)) {
        Found f{.set = std::move(set), .parts = {}, .sfv = {}};
        for (const auto& p : f.set.parts) f.parts.push_back(p.on_disk ? at(unpack_set::path_of(f.set, p)) : no_entry);
        for (const auto& name : f.set.sfv) {
            const std::string path = f.set.folder.empty() ? name : f.set.folder + "/" + name;
            if (const auto k = at(path); k != no_entry) f.sfv.push_back(k);
        }
        out.push_back(std::move(f));
    }
    return out;
}

std::optional<std::size_t> set_of(std::span<const Found> found, std::string_view name) {
    const auto wanted = key_of(name);
    for (std::size_t k = 0; k < found.size(); ++k) {
        for (const auto& p : found[k].set.parts) {
            if (key_of(unpack_set::path_of(found[k].set, p)) == wanted) return k;
        }
    }
    return std::nullopt;
}

Decision decide(const Found& found, std::span<const Entry> entries, bool asked, bool lone) {
    Decision d;
    const auto& set = found.set;
    if (!asked && std::ranges::any_of(found.parts, [&](std::size_t e) { return e != no_entry && entries[e].declined; })) {
        d.ready = Ready::declined;
        d.why = std::string(declined_words);
        return d;
    }
    if (set.naming == unpack_set::Naming::split_zip) {
        d.ready = Ready::cannot;
        d.why = "Split zip archives (.z01) aren't supported. Unpack it with 7-Zip or WinRAR.";
        return d;
    }
    // A part that isn't there and that no download brings: the set can never be whole by itself.
    std::string missing;
    std::size_t missing_count = set.more_missing;
    for (std::size_t k = 0; k < set.parts.size(); ++k) {
        const std::size_t e = k < found.parts.size() ? found.parts[k] : no_entry;
        if (e != no_entry && (entries[e].on_disk || entries[e].row != Row::none)) continue;
        if (missing.empty()) missing = set.parts[k].name;
        ++missing_count;
    }
    if (!missing.empty()) {
        d.ready = Ready::missing;
        if (lone && missing_count == 1) d.why = std::format("{} isn't here. Download it, then choose Retry unpack.", missing);
        else if (const auto why = unpack_set::problem(set); !why.empty()) d.why = std::format("Unpack failed: {}.", why);
        else d.why = std::format("Unpack failed: {} is missing.", missing);
        return d;
    }
    std::string cancelled;
    std::string foreign; // a part no download brought, or one a Skip kept as the user's own
    bool fetched = false;
    for (const std::size_t e : found.parts) {
        const Entry& part = entries[e];
        const std::string name = file_name(part.path);
        switch (part.row) {
        case Row::queued:
        case Row::retrying:
            ++d.more;
            d.busy = true;
            d.coming.push_back(name);
            break;
        case Row::paused:
            ++d.more;
            ++d.paused;
            d.coming.push_back(name);
            break;
        case Row::failed:
            ++d.more;
            d.failed.push_back(name);
            d.coming.push_back(name);
            break;
        case Row::cancelled:
            if (cancelled.empty()) cancelled = name;
            break;
        case Row::done:
            if (!part.servers && foreign.empty()) foreign = name;
            fetched = fetched || part.fetched;
            break;
        case Row::none:
        case Row::skipped:
            if (foreign.empty()) foreign = name;
            break;
        }
    }
    // An .sfv a download still brings to the set's folder may name more parts: the set waits for it.
    // It isn't a part, so it isn't counted as one ("Waiting for its .sfv").
    for (const auto& e : entries) {
        if (e.on_disk || !is_sfv(e.path) || key_of(folder_of(e.path)) != key_of(set.folder)) continue;
        if (e.row == Row::queued || e.row == Row::retrying || e.row == Row::paused) {
            ++d.sfv;
            d.busy = d.busy || e.row != Row::paused;
            if (e.row == Row::paused) ++d.paused;
            d.coming.push_back(file_name(e.path));
        }
    }
    if (!cancelled.empty()) {
        d.ready = Ready::dropped;
        d.why = std::format("{} was cancelled", cancelled);
        return d;
    }
    if (d.more > 0 || d.sfv > 0) return d; // waiting
    if (!asked && !foreign.empty()) {
        d.ready = Ready::not_own;
        d.why = std::format("Not unpacked: {} wasn't downloaded by grab. Unpack does it on request.", foreign);
        return d;
    }
    if (!asked && !fetched) {
        d.ready = Ready::not_own;
        d.why = "Not unpacked: its archives were already there. Unpack does it on request.";
        return d;
    }
    d.ready = Ready::ready;
    return d;
}

unpack::Request request_for(const Found& found, std::span<const Entry> entries, const std::filesystem::path& root,
                            unpack::Placement placement, const local::Mapping& mapping, existing::Choice existing,
                            unpack::Fate fate) {
    const std::filesystem::path folder = found.set.folder.empty() ? root : root / util::path_from_utf8(found.set.folder);
    const auto source = [&](std::size_t e, const std::string& name) {
        const bool own = e != no_entry && entries[e].row == Row::done && entries[e].servers;
        return unpack::Source{.path = (folder / util::path_from_utf8(name)).lexically_normal(), .own = own};
    };
    unpack::Request r{.parts = {},
                      .sfv = {},
                      .sfv_passed = false,
                      .target = folder.lexically_normal(),
                      .placement = placement,
                      .mapping = mapping,
                      .existing = existing,
                      .fate = fate};
    for (std::size_t k = 0; k < found.set.parts.size(); ++k) {
        r.parts.push_back(source(k < found.parts.size() ? found.parts[k] : no_entry, found.set.parts[k].name));
    }
    for (const std::size_t e : found.sfv) r.sfv.push_back(source(e, file_name(entries[e].path)));
    return r;
}

Damage damage_of(const Entry& part) {
    if (part.verified) return Damage::server;
    if (part.fetched && part.servers && part.row == Row::done) return Damage::refetch;
    return Damage::kept;
}

std::string damage_text(std::string_view name, Damage damage) {
    switch (damage) {
    case Damage::refetch:
        return std::format("{} is damaged: it doesn't match the release's .sfv. Retry downloads it again, then unpacks.", name);
    case Damage::server:
        return std::format("{} doesn't match the release's .sfv, and it is the same as the server's file: the release is "
                           "damaged on the server.",
                           name);
    case Damage::kept: break;
    }
    return std::format("{} doesn't match the release's .sfv. grab didn't download it, so it is kept.", name);
}

std::string_view saved_name(State state) {
    switch (state) {
    case State::parts:
    case State::turn:
    case State::running: return "waiting";
    case State::paused: return "paused";
    case State::done: return "done";
    case State::failed: return "failed";
    case State::cannot: return "cannot";
    case State::cancelled: return "cancelled";
    case State::skipped: break;
    }
    return "";
}

std::optional<State> parse_saved(std::string_view text) {
    if (text == "waiting") return State::parts;
    if (text == "paused") return State::paused;
    if (text == "done") return State::done;
    if (text == "failed") return State::failed;
    if (text == "cannot") return State::cannot;
    if (text == "cancelled") return State::cancelled;
    return std::nullopt;
}

bool unfinished(State state) {
    return state == State::parts || state == State::turn || state == State::running || state == State::paused;
}

bool busy(State state) { return state == State::turn || state == State::running; }

bool decided_again(State state, bool dropped, bool new_row) {
    return state == State::parts || (state == State::cancelled && dropped) || (new_row && !busy(state));
}

bool unpacks_again(State state, bool row_open) { return !busy(state) && !(state == State::done && row_open); }

Back back_after_restart(bool row_done, bool resume) {
    if (!row_done) return Back{.state = State::parts, .restart = false};
    if (resume) return Back{.state = State::turn, .restart = false};
    return Back{.state = State::paused, .restart = true};
}

json::Value row_json(std::span<const SetView> sets) {
    if (sets.empty()) return Value{};
    // The set the row is about: the one being worked on, else waiting for its turn, paused,
    // waiting for parts, failed, can't, cancelled, done, left alone.
    constexpr std::array order{State::running, State::turn,      State::paused, State::parts,  State::failed,
                               State::cannot,  State::cancelled, State::done,   State::skipped};
    const SetView* shown = nullptr;
    for (const State s : order) {
        const auto it = std::ranges::find(sets, s, &SetView::state);
        if (it != sets.end()) {
            shown = &*it;
            break;
        }
    }
    std::size_t done = 0;
    std::size_t failed = 0;
    std::size_t cannot = 0;
    std::size_t cancelled = 0;
    std::size_t skipped = 0;
    std::size_t paused_sets = 0;
    for (const auto& s : sets) {
        done += s.state == State::done ? 1 : 0;
        failed += s.state == State::failed ? 1 : 0;
        cannot += s.state == State::cannot ? 1 : 0;
        cancelled += s.state == State::cancelled ? 1 : 0;
        skipped += s.state == State::skipped ? 1 : 0;
        paused_sets += s.state == State::paused ? 1 : 0;
    }
    std::string state;
    switch (shown->state) {
    case State::running: state = shown->stage == unpack::Stage::sfv ? "checking" : "unpacking"; break;
    case State::turn: state = "turn"; break;
    case State::paused: state = "paused"; break;
    case State::parts: state = "parts"; break;
    case State::failed: state = "failed"; break;
    case State::cannot: state = done > 0 ? "done" : "cannot"; break;
    case State::cancelled: state = done > 0 ? "done" : "cancelled"; break;
    case State::done: state = "done"; break;
    case State::skipped: state = "none"; break;
    }
    // A row with some sets unpacked and one that can't be or was cancelled shows that one ("Unpacked
    // (9 of 10)", its why in the message row), and the story of the others in its note.
    Value v = Value::make_object();
    v.set("state", str(state));
    v.set("set", str(shown->name));
    if (shown->state == State::running) {
        v.set("stage", str(std::string(unpack::stage_name(shown->stage))));
        v.set("done", num(static_cast<double>(shown->done)));
        v.set("total", num(static_cast<double>(shown->total)));
    } else if (shown->state == State::paused && shown->total > 0) {
        // The bar as it was left (3.8).
        v.set("done", num(static_cast<double>(shown->done)));
        v.set("total", num(static_cast<double>(shown->total)));
    }
    if (!shown->error.empty()) v.set("error", str(shown->error));
    // The first failure, and how many more failed (3.8: "and 2 more").
    if (shown->state == State::failed && failed > 1) v.set("moreFailed", num(static_cast<double>(failed - 1)));
    // Done: the story of every set unpacked, one per line; else the shown set's own note.
    if (state == "done" && done > 0) {
        std::string story;
        for (const auto& s : sets) {
            if (s.state != State::done || s.note.empty()) continue;
            story += (story.empty() ? "" : "\n") + s.note;
        }
        if (!story.empty()) v.set("note", str(story));
    } else if (!shown->note.empty()) {
        v.set("note", str(shown->note));
    }
    if (shown->state == State::cancelled && shown->dropped) v.set("dropped", Value::make_bool(true));
    if (shown->restart) v.set("restart", Value::make_bool(true));
    // Its tooltips (3.8): where it goes, the set ahead of it, and whether the archives are still there.
    if (!shown->into.empty() && (shown->state == State::running || shown->state == State::done)) v.set("into", str(shown->into));
    if (shown->state == State::turn && !shown->after.empty()) v.set("after", str(shown->after));
    if (shown->state == State::done && !shown->archives.empty()) v.set("archives", str(shown->archives));
    if (shown->state == State::parts) {
        Value parts = Value::make_object();
        std::size_t more = 0;
        std::size_t sfv = 0;
        std::size_t paused = 0;
        std::size_t of = 0;
        Value failed_parts = Value::make_array();
        Value coming = Value::make_array(); // which parts, for the tooltip (3.8)
        for (const auto& s : sets) {
            if (s.state != State::parts) continue;
            more += s.more;
            sfv += s.sfv;
            paused += s.paused;
            of += s.of;
            for (const auto& f : s.failed) failed_parts.push(str(f));
            for (const auto& c : s.coming) {
                if (coming.items.size() < coming_shown) coming.push(str(c));
            }
        }
        parts.set("have", num(static_cast<double>(of - std::min(of, more))));
        parts.set("of", num(static_cast<double>(of)));
        if (paused > 0) parts.set("paused", num(static_cast<double>(paused)));
        if (!failed_parts.items.empty()) parts.set("failed", std::move(failed_parts));
        if (!coming.items.empty()) parts.set("coming", std::move(coming));
        if (sfv > 0) parts.set("sfv", num(static_cast<double>(sfv)));
        v.set("parts", std::move(parts));
    }
    // Sets left alone beside the ones shown: the menu's Unpack does them (unpacks_again).
    if (skipped > 0 && state != "none") v.set("left", num(static_cast<double>(skipped)));
    if (sets.size() - skipped > 1) {
        Value counts = Value::make_object();
        counts.set("done", num(static_cast<double>(done)));
        counts.set("of", num(static_cast<double>(sets.size() - skipped)));
        counts.set("failed", num(static_cast<double>(failed)));
        counts.set("cannot", num(static_cast<double>(cannot)));
        if (cancelled > 0) counts.set("cancelled", num(static_cast<double>(cancelled)));
        if (paused_sets > 0) counts.set("paused", num(static_cast<double>(paused_sets))); // "Unpack paused (1 of 10)"
        v.set("sets", std::move(counts));
    }
    return v;
}

std::optional<std::size_t> asking_set(std::span<const SetView> sets) {
    for (std::size_t k = 0; k < sets.size(); ++k) {
        if (sets[k].state == State::paused && sets[k].asking) return k;
    }
    return std::nullopt;
}

Notice notice(std::string_view name, std::span<const SetView> sets) {
    const auto unpacked = [](const SetView& s) { return s.state == State::done || s.state == State::skipped; };
    const bool ok = std::ranges::any_of(sets, [](const SetView& s) { return s.state == State::done; }) &&
                    std::ranges::all_of(sets, unpacked);
    if (ok) return Notice{.title = "Downloaded and unpacked", .text = std::string(name), .ok = true};
    const auto first = std::ranges::find_if(sets, [&](const SetView& s) { return !unpacked(s); });
    std::string why;
    if (first != sets.end()) {
        why = !first->error.empty() ? first->error : first->note;
        if (why.empty()) why = first->state == State::paused ? "it is paused" : "it was cancelled";
    }
    return Notice{.title = "Downloaded; not unpacked", .text = why.empty() ? std::string(name) : std::format("{}\n{}", name, why), .ok = false};
}

} // namespace grab::unpack_rows
