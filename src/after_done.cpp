#include "after_done.hpp"

#include "json.hpp"
#include "local_name.hpp"
#include "unpack_rows.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace grab::after_done {

namespace {

using json::Value;
using unpack_rows::State;

Value str(std::string s) { return Value::make_string(std::move(s)); }
Value num(double n) { return Value::make_number(n); }

bool digits(std::string_view s) { return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; }); }

// Why an unpack of the row's sets that didn't end well stops Move and Open; "" when none.
std::string_view unpack_trouble(std::span<const State> sets) {
    if (std::ranges::contains(sets, State::failed)) return "the unpack failed";
    if (std::ranges::contains(sets, State::cannot)) return "it can't be unpacked";
    if (std::ranges::contains(sets, State::cancelled)) return "the unpack was cancelled";
    return {};
}

} // namespace

std::optional<What> parse_what(std::string_view text) {
    if (text == "unpack") return What::unpack;
    if (text == "open") return What::open;
    if (text == "show") return What::show;
    if (text == "moveTo") return What::move_to;
    return std::nullopt;
}

std::string_view what_name(What what) {
    switch (what) {
    case What::unpack: return "unpack";
    case What::open: return "open";
    case What::show: return "show";
    case What::move_to: return "moveTo";
    }
    return {};
}

bool unfinished(Status status) {
    return status == Status::queued || status == Status::running || status == Status::paused || status == Status::failed;
}

bool takes(What what, bool on, bool upload, Status status, std::optional<bool> archives) {
    if (upload || !unfinished(status)) return false;
    // Unpack on only where archives may come: one that surely brings none is left out (decision 5).
    return !(what == What::unpack && on && archives == false);
}

End end_of(Status status, bool folder, bool retrying, std::size_t files_done) {
    if (status == Status::done) return End::done;
    if (status == Status::failed && folder && !retrying && files_done > 0) return End::folder_failed;
    return End::other;
}

bool held_after_restart(bool back, bool resume) { return back && !resume; }

std::optional<std::filesystem::path> rebase(const std::filesystem::path& p, const std::filesystem::path& from,
                                            const std::filesystem::path& to) {
    if (p.empty() || from.empty()) return std::nullopt;
    const auto is_sep = [](std::filesystem::path::value_type c) {
        return c == static_cast<std::filesystem::path::value_type>('\\') || c == static_cast<std::filesystem::path::value_type>('/');
    };
    const auto key_of = [&](const std::filesystem::path& q) {
        auto k = local::key(q.lexically_normal());
        while (k.size() > 1 && is_sep(k.back())) k.pop_back();
        return k;
    };
    const auto pk = key_of(p);
    const auto fk = key_of(from);
    if (pk == fk) return to;
    if (pk.size() <= fk.size() || !pk.starts_with(fk) || !is_sep(pk[fk.size()])) return std::nullopt;
    // The rest below `from`, by its elements (the separators at the cut skipped).
    std::size_t skip = 0;
    for (const auto& e : from.lexically_normal()) skip += e.empty() ? 0 : 1;
    std::filesystem::path rest;
    std::size_t k = 0;
    for (const auto& e : p.lexically_normal()) {
        if (e.empty() || k++ < skip) continue;
        rest /= e;
    }
    return to / rest;
}

bool brings_archive(std::string_view name) {
    if (const auto at = name.find_last_of("/\\"); at != std::string_view::npos) name.remove_prefix(at + 1);
    const std::string lower = util::to_lower(name);
    const std::string_view n = lower;
    for (const std::string_view ext : {".rar", ".zip", ".7z"}) {
        if (n.size() > ext.size() && n.ends_with(ext)) return true;
    }
    const auto dot = n.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return false;
    const std::string_view ext = n.substr(dot + 1);
    // x.r00 to x.z99: the old naming's parts after x.rar, and a split zip's pieces.
    if (ext.size() == 3 && ext[0] >= 'r' && ext[0] <= 'z' && digits(ext.substr(1))) return true;
    // x.7z.001, x.zip.001: a byte split.
    if (ext.size() == 3 && digits(ext)) {
        const std::string_view before = n.substr(0, dot);
        return (before.size() > 3 && before.ends_with(".7z")) || (before.size() > 4 && before.ends_with(".zip"));
    }
    return false;
}

bool brings_archives(std::span<const std::string> paths) {
    return std::ranges::any_of(paths, [](const std::string& p) { return brings_archive(p); });
}

Plan plan(const Row& row, const Choices& choices, const std::function<bool(const std::filesystem::path&)>& runs_program) {
    Plan p;
    if (row.end == End::other || !choices.any()) return p;
    // A set still to unpack holds it; a folder that failed doesn't wait for a set missing one of its
    // failed files (that set waits for the folder's Retry).
    const auto holds = [&](State s) { return unpack_rows::unfinished(s) && (s != State::parts || row.end == End::done); };
    if (std::ranges::any_of(row.sets, holds)) {
        p.wait = true;
        return p;
    }
    std::string_view trouble = unpack_trouble(row.sets);
    // The result: after a good unpack, what a file row's set unpacked to; else the download itself.
    if (row.folder) {
        p.result = row.download;
        p.folder = true;
    } else if (trouble.empty() && std::ranges::contains(row.sets, State::done)) {
        if (!row.unpacked.empty()) {
            p.result = row.unpacked;
            p.folder = row.unpacked_folder;
        } else {
            // A good unpack that placed nothing new: its files are where they were unpacked before, and
            // the archive isn't the result (Move would take the parts, Open the .rar).
            trouble = "its files were already unpacked there";
            p.result = row.download;
        }
    } else if (!row.kept_own) {
        p.result = row.download;
    }
    if (!choices.move_to.empty()) {
        if (row.end == End::folder_failed) {
            p.not_moved = "Not moved: some of its files failed. It moves once Retry brings them in.";
        } else if (!trouble.empty()) {
            p.not_moved = std::format("Not moved: {}.", trouble);
        } else if (row.others_inside) {
            p.not_moved = "Not moved: another download still goes into it.";
        } else if (row.folder && row.rule_folder) {
            p.not_moved = "Not moved: it went into a Save-to rule's own folder, which other downloads share.";
        } else if (p.result.empty()) {
            p.not_moved = "Not moved: Skip kept your own file there.";
        } else {
            p.move = true;
        }
    }
    if (choices.open) {
        if (!trouble.empty()) p.not_opened = std::format("Not opened: {}.", trouble);
        else if (p.result.empty()) p.not_opened = "Not opened: Skip kept your own file there.";
        else if (!p.folder && runs_program && runs_program(p.result)) p.not_opened = std::string(program_words);
        else p.open = true;
    }
    if (choices.show) {
        p.show = true;
        p.shown = !trouble.empty() || p.result.empty() ? row.download : p.result;
    }
    return p;
}

bool pending(Stage stage) {
    return stage == Stage::sets || stage == Stage::turn || stage == Stage::moving || stage == Stage::paused;
}

bool busy(Stage stage) { return stage == Stage::turn || stage == Stage::moving; }

std::string_view state_name(Stage stage) {
    switch (stage) {
    case Stage::none: return {};
    case Stage::sets: return "unpack";
    case Stage::turn: return "turn";
    case Stage::moving: return "moving";
    case Stage::paused: return "paused";
    case Stage::moved: return "moved";
    case Stage::not_moved: return "notMoved";
    case Stage::done: return "done";
    case Stage::cancelled: return "cancelled";
    }
    return {};
}

json::Value row_json(const View& v) {
    Value after = Value::make_object();
    after.set("unpack", Value::make_bool(v.unpack));
    after.set("open", Value::make_bool(v.choices.open));
    after.set("show", Value::make_bool(v.choices.show));
    after.set("moveTo", v.choices.move_to.empty() ? Value{} : str(util::path_to_utf8(v.choices.move_to)));
    if (const auto state = state_name(v.stage); !state.empty()) after.set("state", str(std::string(state)));
    if ((v.stage == Stage::moving || v.stage == Stage::paused) && v.total > 0) {
        after.set("done", num(static_cast<double>(v.done)));
        after.set("total", num(static_cast<double>(v.total)));
    }
    if (v.stage == Stage::moved && !v.to.empty()) after.set("to", str(util::path_to_utf8(v.to)));
    if (!v.error.empty()) after.set("error", str(v.error));
    if (!v.note.empty()) after.set("note", str(v.note));
    if (v.restart && v.stage == Stage::paused) after.set("restart", Value::make_bool(true));
    return after;
}

std::string clash_words(std::string_view name, std::string_view folder) {
    return std::format("{} is already in {}. Resume to choose: replace it, keep both, or skip.", name, folder);
}

unpack_rows::Notice notice(const unpack_rows::Notice& base, Stage stage, const std::filesystem::path& to, std::string_view why) {
    const bool unpacked = base.title == "Downloaded and unpacked";
    if (stage == Stage::moved && base.ok) {
        // The folder in the text: a notification's title keeps few characters.
        const std::string title = unpacked ? std::string("Downloaded, unpacked and moved") : std::format("{} and moved", base.title);
        return unpack_rows::Notice{.title = title, .text = std::format("{}\nMoved to {}", base.text, util::path_to_utf8(to)), .ok = true};
    }
    // Its Move waits with its question: said now, so the user hears the download ended.
    if (stage == Stage::paused && base.ok) {
        const std::string title = unpacked ? std::string("Downloaded and unpacked; not moved yet") : std::string("Downloaded; not moved yet");
        return unpack_rows::Notice{.title = title, .text = why.empty() ? base.text : std::format("{}\n{}", base.text, why), .ok = true};
    }
    // Not moved: said unless the unpack's own failure is the reason, which its words say already.
    if (stage == Stage::not_moved && base.ok && !why.empty()) {
        return unpack_rows::Notice{.title = "Downloaded; not moved", .text = std::format("{}\n{}", base.text, why), .ok = false};
    }
    return base;
}

} // namespace grab::after_done
