#include "after_done.hpp"

#include "json.hpp"
#include "local_name.hpp"
#include "util.hpp"

#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace grab::after_done {

namespace {

using json::Value;

Value str(std::string s) { return Value::make_string(std::move(s)); }
Value num(double n) { return Value::make_number(n); }

} // namespace

std::optional<What> parse_what(std::string_view text) {
    if (text == "open") return What::open;
    if (text == "show") return What::show;
    if (text == "moveTo") return What::move_to;
    return std::nullopt;
}

std::string_view what_name(What what) {
    switch (what) {
    case What::open: return "open";
    case What::show: return "show";
    case What::move_to: return "moveTo";
    }
    return {};
}

bool unfinished(Status status) {
    return status == Status::queued || status == Status::running || status == Status::paused || status == Status::failed;
}

bool takes(bool upload, Status status) { return !upload && unfinished(status); }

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

Plan plan(const Row& row, const Choices& choices, const std::function<bool(const std::filesystem::path&)>& runs_program) {
    Plan p;
    if (row.end == End::other || !choices.any()) return p;
    // The result: the download itself (nothing of grab's when Skip kept the user's own file).
    if (row.folder) {
        p.result = row.download;
        p.folder = true;
    } else if (!row.kept_own) {
        p.result = row.download;
    }
    if (!choices.move_to.empty()) {
        if (row.end == End::folder_failed) {
            p.not_moved = "Not moved: some of its files failed. It moves once Retry brings them in.";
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
        if (p.result.empty()) p.not_opened = "Not opened: Skip kept your own file there.";
        else if (!p.folder && runs_program && runs_program(p.result)) p.not_opened = std::string(program_words);
        else p.open = true;
    }
    if (choices.show) {
        p.show = true;
        p.shown = p.result.empty() ? row.download : p.result;
    }
    return p;
}

bool pending(Stage stage) {
    return stage == Stage::ended || stage == Stage::turn || stage == Stage::moving || stage == Stage::paused;
}

bool busy(Stage stage) { return stage == Stage::turn || stage == Stage::moving; }

std::string_view state_name(Stage stage) {
    switch (stage) {
    case Stage::none: return {};
    case Stage::ended: return "ended";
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

Notice notice(std::string_view name, Stage stage, const std::filesystem::path& to, std::string_view why) {
    const std::string text(name);
    if (stage == Stage::moved) {
        // The folder in the text: a notification's title keeps few characters.
        return Notice{.title = "Downloaded and moved", .text = std::format("{}\nMoved to {}", text, util::path_to_utf8(to)), .ok = true};
    }
    // Its Move waits with its question: said now, so the user hears the download ended.
    if (stage == Stage::paused) {
        return Notice{.title = "Downloaded; not moved yet", .text = why.empty() ? text : std::format("{}\n{}", text, why), .ok = true};
    }
    if (stage == Stage::not_moved && !why.empty()) {
        return Notice{.title = "Downloaded; not moved", .text = std::format("{}\n{}", text, why), .ok = false};
    }
    return Notice{.title = "Downloaded", .text = text, .ok = true};
}

} // namespace grab::after_done
