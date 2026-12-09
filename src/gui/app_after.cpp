// "When done" per download in the window (AFTER-DOWNLOAD.md section 9; chunk 7a): the rows' choices
// beside Unpack (Open, Show, Move to), set for one row or several at once by the page's "setAfter", and
// what runs once a row's download and its unpack are over (after_done::plan): its Move on the mover
// thread, one at a time (move_to), then Open and Show on where the result ended up.

#include "app.hpp"

#include "after_done.hpp"
#include "cli.hpp"
#include "existing.hpp"
#include "folder.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "move_to.hpp"
#include "open_file.hpp"
#include "queue_row.hpp"
#include "unpack_common.hpp"
#include "unpack_rows.hpp"
#include "util.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab::gui {

namespace {

using after_done::Stage;
using json::Value;

namespace fs = std::filesystem;

Value str(std::string s) { return Value::make_string(std::move(s)); }
Value num(double n) { return Value::make_number(n); }

fs::path::string_type key_of(const fs::path& p) { return local::key(p.lexically_normal()); }

bool runs(const fs::path& p) { return open_file::runs_program(p); }

#ifndef NDEBUG
// Debug builds, GRAB_TEST_OPEN_LOG=<file>: When done's Open and Show add "<what>\t<path>" to the file and
// open nothing, so no live check opens a player or an Explorer window on the screen.
bool open_logged(std::string_view what, const fs::path& path) {
    const auto test = util::getenv_utf8("GRAB_TEST_OPEN_LOG");
    if (!test || test->empty()) return false;
    const auto file = util::path_from_utf8(*test);
    const auto before = util::read_file(file).value_or("");
    if (auto noted = util::write_file_atomic(file, before + std::format("{}\t{}\n", what, util::path_to_utf8(path))); !noted) {
        OutputDebugStringW(util::to_wide(noted.error()).c_str());
    }
    return true;
}
#endif

} // namespace

App::Item& App::after_owner(Item& item) {
    if (item.after_run.with == 0) return item;
    const auto it = std::ranges::find(items_, item.after_run.with, [](const auto& i) { return i->id; });
    return it == items_.end() ? item : **it;
}

const App::AfterRun& App::after_of(const Item& item) const {
    if (item.after_run.with == 0) return item.after_run;
    const auto it = std::ranges::find(items_, item.after_run.with, [](const auto& i) { return i->id; });
    return it == items_.end() ? item.after_run : (*it)->after_run;
}

std::filesystem::path App::folder_now(const Item& item) { return item.moved.empty() ? item_dir(item) : item.moved; }

std::optional<bool> App::archives_of(const Item& item) {
    if (item.mode == Mode::file) return after_done::brings_archive(item.path);
    // A folder by its listed files' names (Item::names: the generation the page shows).
    if (!item.names) return std::nullopt;
    if (!item.archives || item.archives_gen != item.gen) {
        item.archives = after_done::brings_archives(item.names->path);
        item.archives_gen = item.gen;
    }
    return item.archives;
}

void App::set_after(const Value& msg) {
    std::vector<int> ids;
    if (const Value* list = msg.find("ids"); list != nullptr && list->kind == Value::Kind::array) {
        for (const Value& v : list->items) {
            if (v.kind == Value::Kind::number) ids.push_back(static_cast<int>(v.number));
        }
    }
    const std::string what_text = msg.string_of("what").value_or("");
    const auto what = after_done::parse_what(what_text);
    const Value* value = msg.find("value");
    Value answer = Value::make_object();
    answer.set("type", str("afterSet"));
    answer.set("what", str(what_text));
    answer.set("value", value != nullptr ? *value : Value{});
    // The one change, checked before any row takes it.
    std::string error;
    bool on = false;
    fs::path folder;
    if (!what) {
        error = "not a change grab knows";
    } else if (*what == after_done::What::move_to) {
        if (value != nullptr && value->kind == Value::Kind::string) {
            folder = util::path_from_utf8(value->str);
            if (!folder.is_absolute() || util::too_long(folder)) error = "not a folder grab can move to";
        } else if (value == nullptr || value->kind != Value::Kind::null) {
            error = "a folder or null";
        }
    } else if (value != nullptr && value->kind == Value::Kind::boolean) {
        on = value->boolean;
    } else {
        error = "true or false";
    }
    Value applied = Value::make_array();
    Value left = Value::make_array();
    std::vector<NoticeDue> due;
    if (error.empty()) {
        std::lock_guard lock(mutex_);
        for (const int id : ids) {
            const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
            // Unfinished downloads only; Unpack on only rows that may bring archives (decision 5).
            if (it == items_.end() || !after_done::takes(*what, on, is_up(**it), after_status((*it)->status), archives_of(**it))) {
                left.push(num(id));
                continue;
            }
            Item& item = **it;
            switch (*what) {
            case after_done::What::unpack:
                item.unpack_wanted = on;
                if (!on) {
                    decline_sets(item);
                } else {
                    // Its sets left alone (Don't unpack) are decided again by their downloads as they stand.
                    for (const auto& set : item.sets) {
                        if (set->view.state != unpack_rows::State::skipped) continue;
                        set->view.state = unpack_rows::State::parts;
                        set->view.note.clear();
                    }
                }
                break;
            case after_done::What::open: item.after.open = on; break;
            case after_done::What::show: item.after.show = on; break;
            case after_done::What::move_to: item.after.move_to = folder; break;
            }
            applied.push(num(id));
        }
        if (*what == after_done::What::unpack) review_sets();
        due = notices_due();
    }
    // Unpack turned off is the user's stop, as Don't unpack (3.12).
    if (error.empty() && *what == after_done::What::unpack && !on && !applied.items.empty()) stopped_by_user_ = true;
    send_notices(due);
    answer.set("applied", std::move(applied));
    answer.set("left", std::move(left));
    if (!error.empty()) answer.set("error", str(error));
    post(answer);
    request_save();
    dirty_ = true;
    flush();
}

after_done::Status App::after_status(Status status) {
    static_assert(static_cast<int>(Status::skipped) == static_cast<int>(after_done::Status::skipped) &&
                  static_cast<int>(Status::failed) == static_cast<int>(after_done::Status::failed));
    return static_cast<after_done::Status>(status);
}

void App::after_ended(Item& item) {
    item.after_run = AfterRun{};
    // A folder that failed runs it on what it has, unless a try waits for it (its end isn't this one,
    // 3.20) or nothing of it came.
    const auto files_done = static_cast<std::size_t>(
        std::ranges::count_if(item.tree.files, [](const folder::File& f) { return f.status == folder::State::done; }));
    const after_done::End end = after_done::end_of(after_status(item.status), item.mode == Mode::folder,
                                                   item.status == Status::failed && auto_retry_.waiting(item.id).has_value(), files_done);
    if (end == after_done::End::other || !item.after.any()) return;
    item.after_run.stage = Stage::sets;
    item.after_run.end = end;
    // A done row's notification waits for its Move, which says where it went.
    item.after_run.notice = end == after_done::End::done && !item.after.move_to.empty();
}

after_done::Row App::after_row(const Item& item, std::span<const unpack_rows::State> sets) const {
    const bool folder = item.mode == Mode::folder;
    std::error_code ec;
    const fs::path download = folder ? folder_now(item) : item.finished ? item.finished->path : item_target(item);
    return after_done::Row{.folder = folder,
                           .end = item.after_run.end,
                           .sets = sets,
                           .download = download,
                           .kept_own = !folder && !item.finished,
                           .unpacked = item.unpacked,
                           .unpacked_folder = !item.unpacked.empty() && fs::is_directory(item.unpacked, ec),
                           .rule_folder = item.dir_is_dest,
                           .others_inside = written_into(item, {download, item.unpacked})};
}

bool App::written_into(const Item& item, std::initializer_list<fs::path> places) const {
    const queue_row::Row mine = row_of(item);
    const auto inside = [&](const fs::path& p) {
        return std::ranges::any_of(places, [&](const fs::path& place) { return after_done::rebase(p, place, place).has_value(); });
    };
    // Another download not over writing in its place, or into what it came to.
    for (const auto& o : items_) {
        if (o.get() == &item || is_up(*o) || !after_done::unfinished(after_status(o->status))) continue;
        if (queue_row::overlaps(mine, row_of(*o)) || inside(o->mode == Mode::folder ? item_dir(*o) : item_target(*o))) return true;
    }
    // Another row's set still to unpack in there.
    return std::ranges::any_of(unpack_sets_, [&](const auto& s) {
        return unpack_rows::unfinished(s->view.state) && !std::ranges::contains(s->rows, item.id) && inside(s->root);
    });
}

void App::after_ready() {
    bool queued = false;
    // One Open and one Explorer window per place in a pass: the file rows of one set end together.
    std::set<fs::path::string_type> opened;
    std::set<fs::path::string_type> shown;
    for (const auto& ptr : items_) {
        Item& item = *ptr;
        AfterRun& r = item.after_run;
        if (is_up(item) || r.stage != Stage::sets) continue;
        after_done::Plan p;
        if (!r.result.empty()) {
            // Planned before a restart (queue.json "afterResult"): it goes on with what it was to move.
            std::error_code ec;
            const bool folder = fs::is_directory(r.result, ec);
            p = after_done::plan(after_done::Row{.folder = folder,
                                                 .end = after_done::End::done,
                                                 .sets = {},
                                                 .download = r.result,
                                                 .kept_own = false,
                                                 .unpacked = {},
                                                 .unpacked_folder = false,
                                                 .rule_folder = false,
                                                 .others_inside = false},
                                 item.after, runs);
        } else {
            std::vector<unpack_rows::State> states;
            states.reserve(item.sets.size());
            for (const auto& s : item.sets) states.push_back(s->view.state);
            p = after_done::plan(after_row(item, states), item.after, runs);
        }
        if (p.wait) continue;
        r.result = p.result;
        r.folder = p.folder;
        r.open = p.open;
        r.show = p.show;
        r.shown = p.shown;
        r.note = p.not_opened;
        r.not_opened = p.not_opened; // logged once it ends, on where the result is then
        if (p.move) {
            // The file rows of one set share what it unpacked to: the first one's Move carries the others.
            const auto key = key_of(p.result);
            const auto leader = std::ranges::find_if(items_, [&](const auto& o) {
                const AfterRun& l = o->after_run;
                return o.get() != &item && l.with == 0 &&
                       (l.stage == Stage::turn || l.stage == Stage::moving || l.stage == Stage::paused) && key_of(l.result) == key;
            });
            if (leader != items_.end()) {
                Item& lead = **leader;
                AfterRun& l = lead.after_run;
                l.open = l.open || r.open;
                l.show = l.show || r.show;
                r.with = lead.id;
                r.stage = Stage::turn;
                // One notification for the set, the leader's at its Move's end: an unpack's this row kept
                // makes it say "unpacked" too.
                if (r.notice || item.notice_waits) l.notice = true;
                if (item.notice_waits) lead.notice_waits = true;
                item.notice_waits = false;
                r.notice = false;
                continue;
            }
            if (after_done::held_after_restart(r.back, r.resume)) {
                // Nothing moves by itself after a restart: "Move paused", Resume moves it.
                r.stage = Stage::paused;
                r.restart = true;
                r.notice = false;
                continue;
            }
            r.stage = Stage::turn;
            r.turn = next_move_turn_++;
            queued = true;
            continue;
        }
        r.error = p.not_moved;
        r.stage = p.not_moved.empty() ? Stage::done : Stage::not_moved;
        if (!p.not_moved.empty()) {
            log::write("when done", {item.name, "move", util::path_to_utf8(p.result.empty() ? p.shown : p.result),
                                     util::path_to_utf8(item.after.move_to), "failed: " + p.not_moved});
        }
        // The notification it kept for its Move, which won't run, and why not (notices_due hands it on).
        if (auto said = after_notice(item, r.stage, item.after.move_to, r.error)) {
            after_said_.push_back(NoticeDue{.name = item.name, .sets = {}, .id = item.id, .said = std::move(said)});
        }
        if (after_done::held_after_restart(r.back, r.resume)) continue; // nothing opens by itself after a restart
        if (r.open && !opened.insert(key_of(p.result)).second) r.open = false;
        if (r.show && !shown.insert(key_of(p.shown.parent_path())).second) r.show = false;
        after_acts(item, p.result, p.shown);
    }
    if (queued) move_wake_.notify_all();
    dirty_ = true;
}

void App::after_acts(const Item& item, const fs::path& result, const fs::path& shown) {
    const AfterRun& r = item.after_run;
    if (!r.not_opened.empty()) log::write("when done", {item.name, "open", util::path_to_utf8(result), r.not_opened});
    if (!host_.defer) return;
    if (r.open) host_.defer([this, row = item.name, result, folder = r.folder] { after_open(row, result, folder); });
    if (r.show) host_.defer([this, row = item.name, shown] { after_show(row, shown); });
}

void App::after_open(const std::string& row, const fs::path& path, bool folder) {
    log::write("when done", {row, "open", util::path_to_utf8(path)});
#ifndef NDEBUG
    if (open_logged("open", path)) return;
#endif
    if (folder) return open_folder(path);
    const auto name = util::path_to_utf8(path.filename());
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return post_downloads_note(std::format("{} isn't there any more: it was moved or deleted.", name));
    }
    // Its default app, as the row's Open; a program never gets here (after_done::plan).
    const std::wstring file = path.wstring();
    const std::wstring in = path.parent_path().wstring();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.hwnd = host_.hwnd;
    info.lpVerb = L"open";
    info.lpFile = file.c_str();
    info.lpDirectory = in.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        if (code != ERROR_CANCELLED) post_downloads_note(std::format("Couldn't open {}: {}", name, util::error_message(code)));
    }
}

void App::after_show(const std::string& row, const fs::path& path) {
    log::write("when done", {row, "show", util::path_to_utf8(path)});
#ifndef NDEBUG
    if (open_logged("show", path)) return;
#endif
    show_in_explorer(path);
}

void App::run_moves(const std::stop_token& stop) {
    while (!stop.stop_requested()) {
        std::shared_ptr<Item> item;
        {
            std::unique_lock lock(mutex_);
            auto next = [&]() -> std::shared_ptr<Item> {
                std::shared_ptr<Item> first;
                for (const auto& i : items_) {
                    const AfterRun& r = i->after_run;
                    if (r.stage != Stage::turn || r.with != 0 || (first && r.turn >= first->after_run.turn)) continue;
                    // Never beside an unpack of its own sets (Unpack again on the done row): it waits for
                    // them, and notices_due wakes the mover when one ends.
                    if (std::ranges::any_of(i->sets, [](const auto& s) { return unpack_rows::unfinished(s->view.state); })) continue;
                    first = i;
                }
                return first;
            };
            move_wake_.wait(lock, stop, [&] { return next() != nullptr; });
            if (stop.stop_requested()) return;
            item = next();
            AfterRun& r = item->after_run;
            r.stage = Stage::moving;
            r.done = 0;
            r.total = 0;
            r.error.clear();
            r.restart = false;
            r.stop = std::stop_source{};
            r.stop_reason = StopReason::none;
        }
        dirty_ = true;
        run_move(item, stop);
        request_save(true);
        dirty_ = true;
        // Nothing left to move or unpack: grab closed to the tray may leave now (3.19).
        bool idle = false;
        {
            std::lock_guard lock(mutex_);
            // A row carried by another's Move counts once, as the tray counts it.
            idle = std::ranges::none_of(items_, [](const auto& i) { return after_done::busy(i->after_run.stage) && i->after_run.with == 0; }) &&
                   std::ranges::none_of(unpack_sets_, [](const auto& s) { return unpack_rows::busy(s->view.state); });
        }
        if (idle && !stop.stop_requested() && host_.on_unpacked) host_.on_unpacked({}, {}, true);
    }
}

std::optional<unpack_rows::Notice> App::after_notice(Item& item, Stage stage, const fs::path& to, const std::string& why) {
    AfterRun& r = item.after_run;
    if (!r.notice) return std::nullopt;
    // The notification it kept: the download's, or its unpack's, with what its Move came to.
    r.notice = false;
    std::vector<unpack_rows::SetView> views;
    for (const auto& s : item.sets) views.push_back(s->view);
    const auto base = item.notice_waits ? unpack_rows::notice(item.name, views)
                                        : unpack_rows::Notice{.title = "Downloaded", .text = item.name, .ok = true};
    item.notice_waits = false;
    return after_done::notice(base, stage, to, why);
}

void App::run_move(const std::shared_ptr<Item>& item, const std::stop_token& stop) {
    fs::path from;
    fs::path folder;
    fs::path leftover;
    existing::Choice answer{};
    std::stop_token move_stop;
    std::string row;
    {
        std::lock_guard lock(mutex_);
        from = item->after_run.result;
        folder = item->after.move_to;
        answer = item->after_run.existing;
        move_stop = item->after_run.stop.get_token();
        row = item->name;
        leftover = item->after_run.temp;
    }
    const std::string from_text = util::path_to_utf8(from);
    const std::string folder_text = util::path_to_utf8(folder);
    // A temp an earlier copy of it couldn't remove goes first (only that name, and only if it is one).
    if (!leftover.empty() && move_to::is_temp(leftover, folder)) {
        if (const auto why = unpack::common::remove_tree(leftover); !why.empty()) {
            log::write("when done", {row, "leftover", util::path_to_utf8(leftover), why});
        } else {
            std::lock_guard lock(mutex_);
            item->after_run.temp.clear();
        }
    }
    const auto send = [this](const std::optional<unpack_rows::Notice>& said) {
        if (said && host_.on_unpacked) host_.on_unpacked(said->title, said->text, said->ok);
    };
    // Its end: the row (and the rows its Move carried), Open and Show where the result is now, the
    // "Downloaded" notification that waited for it, and grab.log's line.
    const auto end = [&](Stage stage, const fs::path& to, const std::string& why) {
        log::write("when done", {row, "move", from_text, stage == Stage::moved ? util::path_to_utf8(to) : folder_text,
                                 stage == Stage::moved ? (why.empty() ? std::string("done") : "done: " + why) : "failed: " + why});
        std::optional<unpack_rows::Notice> said;
        {
            std::lock_guard lock(mutex_);
            AfterRun& r = item->after_run;
            r.stage = stage;
            r.to = stage == Stage::moved ? to : fs::path{};
            r.error = stage == Stage::not_moved ? why : std::string();
            // Moved, but something stayed in its old place: said beside what Open said.
            if (stage == Stage::moved && !why.empty()) r.note = r.note.empty() ? why : std::format("{} {}", r.note, why);
            r.ask.clear();
            fs::path result = r.result;
            fs::path shown = r.shown;
            if (stage == Stage::moved) {
                result = to;
                if (const auto n = after_done::rebase(r.shown, from, to)) shown = *n;
            }
            after_acts(*item, result, shown);
            for (const auto& o : items_) {
                if (o->after_run.with != item->id) continue;
                o->after_run.with = 0;
                o->after_run.stage = stage;
                o->after_run.to = r.to;
                o->after_run.error = r.error;
            }
            said = after_notice(*item, stage, folder, why);
            ended_by_itself_ = true; // it counts for the queue's end (3.12)
        }
        send(said);
    };
    // Pause, Cancel or grab closing: the result where it was (a copy's temp is gone already).
    const auto halt = [&](StopReason reason, const fs::path& to) {
        log::write("when done", {row, "move", from_text, util::path_to_utf8(to),
                                 reason == StopReason::pause    ? "stopped: paused"
                                 : reason == StopReason::cancel ? "stopped: cancelled"
                                                                : "stopped: grab closing"});
        std::optional<unpack_rows::Notice> said;
        {
            std::lock_guard lock(mutex_);
            AfterRun& r = item->after_run;
            if (reason == StopReason::pause) {
                r.stage = Stage::paused;
            } else if (reason == StopReason::cancel) {
                r.stage = Stage::cancelled;
                // The download ended all the same: its notification, without a Move.
                said = after_notice(*item, Stage::cancelled, {}, {});
                for (const auto& o : items_) {
                    if (o->after_run.with != item->id) continue;
                    o->after_run.with = 0;
                    o->after_run.stage = Stage::cancelled;
                }
            } else {
                r.stage = Stage::turn; // saved waiting: it comes back paused, or goes on after an update's restart
            }
        }
        send(said);
    };
    // The stop asked for, taken: Pause or Cancel of the row, else grab closing; none: it goes on.
    const auto stop_asked = [&]() -> std::optional<StopReason> {
        std::lock_guard lock(mutex_);
        const StopReason reason = std::exchange(item->after_run.stop_reason, StopReason::none);
        if (reason != StopReason::none) return reason;
        if (stop.stop_requested()) return StopReason::none;
        return std::nullopt;
    };
    const auto look = move_to::look(from, folder);
    const auto plan = move_to::plan(from, folder, look, answer, move_to::new_token(), [](const fs::path& p) {
        std::error_code ec;
        return fs::exists(fs::symlink_status(p, ec));
    });
    // A Pause or Cancel that came while it looked: nothing moves, nothing opens.
    if (const auto reason = stop_asked()) return halt(*reason, plan.to.empty() ? folder : plan.to);
    switch (plan.step) {
    case move_to::Step::ask: {
        // The download's own question (Replace / Keep both / Skip): the row's Move waits paused for it.
        const std::string name = util::path_to_utf8(from.filename());
        const auto kind = [](move_to::On on) { return std::string(on == move_to::On::folder ? "folder" : "file"); };
        std::optional<unpack_rows::Notice> said;
        {
            std::lock_guard lock(mutex_);
            AfterRun& r = item->after_run;
            r.stage = Stage::paused;
            r.ask.clear();
            r.ask.push_back(Asked{.name = name,
                                  .size = look.bytes,
                                  .modified = existing::local_file(from).value_or(existing::Local{}).modified,
                                  .mine = existing::local_file(plan.to).value_or(existing::Local{}),
                                  .kind = kind(look.from),
                                  .index = 0,
                                  .folder = folder_text});
            r.ask_mine = kind(look.at_name);
            r.error = after_done::clash_words(name, folder_text);
            // Said now, the question with it: a Move paused isn't busy, and grab closed to the tray may leave.
            said = after_notice(*item, Stage::paused, folder, r.error);
            ended_by_itself_ = true; // a question doesn't keep the PC on (decision 5)
        }
        log::write("when done", {row, "move", from_text, util::path_to_utf8(plan.to), "asks: the name is taken there"});
        send(said);
        return;
    }
    case move_to::Step::here: return end(Stage::moved, from, {});
    case move_to::Step::skip:
    case move_to::Step::refuse: return end(Stage::not_moved, {}, plan.why);
    case move_to::Step::move: break;
    }
    {
        // The temp's name is saved: a copy cut off by grab being killed is removed at the next start.
        std::lock_guard lock(mutex_);
        item->after_run.temp = plan.temp;
        item->after_run.total = plan.bytes;
    }
    request_save(true);
    std::stop_source run_stop;
    const std::stop_callback on_row(move_stop, [&run_stop] { run_stop.request_stop(); });
    const std::stop_callback on_app(stop, [&run_stop] { run_stop.request_stop(); });
    const auto moved = move_to::run(from, plan,
                                    [&](move_to::Progress p) {
                                        std::lock_guard lock(mutex_);
                                        item->after_run.done = p.done;
                                        item->after_run.total = p.total;
                                        dirty_ = true;
                                    },
                                    run_stop.get_token());
    StopReason reason{};
    {
        std::lock_guard lock(mutex_);
        // A temp it couldn't remove stays named (queue.json "moveTemp"): removed before its next move, or
        // at the next start.
        item->after_run.temp = moved.left;
        reason = std::exchange(item->after_run.stop_reason, StopReason::none);
    }
    if (!moved.left.empty()) log::write("when done", {row, "leftover", util::path_to_utf8(moved.left), "couldn't be removed"});
    switch (moved.end) {
    case move_to::End::stopped: return halt(reason, plan.to);
    case move_to::End::failed: {
        if (!moved.partly) return end(Stage::not_moved, {}, moved.why);
        // Part of a folder is in the target: it waits paused, and Resume goes on with the same answer.
        log::write("when done", {row, "move", from_text, util::path_to_utf8(plan.to), "failed: " + moved.why});
        std::optional<unpack_rows::Notice> said;
        {
            std::lock_guard lock(mutex_);
            AfterRun& r = item->after_run;
            r.stage = Stage::paused;
            r.error = moved.why;
            said = after_notice(*item, Stage::paused, folder, moved.why);
        }
        return send(said);
    }
    case move_to::End::done: {
        {
            std::lock_guard lock(mutex_);
            rebase_moved(from, moved.to);
        }
        return end(Stage::moved, moved.to, moved.why);
    }
    }
}

void App::stop_after(Item& item, StopReason reason) {
    Item& owner = after_owner(item);
    AfterRun& r = owner.after_run;
    const auto cancel = [&] {
        r.stage = Stage::cancelled;
        // The download ended all the same: its notification, without a Move (notices_due hands it on).
        if (auto said = after_notice(owner, Stage::cancelled, {}, {})) {
            after_said_.push_back(NoticeDue{.name = owner.name, .sets = {}, .id = owner.id, .said = std::move(said)});
        }
        r.ask.clear();
        r.error.clear();
        r.restart = false;
        for (const auto& o : items_) {
            if (o->after_run.with != owner.id) continue;
            o->after_run.with = 0;
            o->after_run.stage = Stage::cancelled;
        }
    };
    switch (r.stage) {
    case Stage::turn:
        if (reason == StopReason::pause) r.stage = Stage::paused;
        else if (reason == StopReason::cancel) cancel();
        break;
    case Stage::moving:
        if (r.stop_reason == StopReason::none && reason != StopReason::none) {
            r.stop_reason = reason;
            r.stop.request_stop(); // the copy stops, its temp goes (run_move)
        }
        break;
    case Stage::paused:
    case Stage::sets: // Pause leaves it to its sets, which pause
        if (reason == StopReason::cancel) cancel();
        break;
    case Stage::none:
    case Stage::moved:
    case Stage::not_moved:
    case Stage::done:
    case Stage::cancelled: break;
    }
}

bool App::resume_after(Item& item) {
    Item& owner = after_owner(item);
    AfterRun& r = owner.after_run;
    r.back = false; // the user's Resume: the rest runs, also after a restart
    if (r.stage != Stage::paused || !r.ask.empty()) return false;
    r.stage = Stage::turn;
    r.turn = next_move_turn_++;
    r.restart = false;
    r.error.clear();
    return true;
}

void App::rebase_moved(const fs::path& from, const fs::path& to) {
    const auto rebased = [&](const fs::path& p) { return after_done::rebase(p, from, to); };
    for (const auto& i : items_) {
        if (is_up(*i)) continue;
        // What is still to move or to show follows (a row's result carried away inside another's folder).
        AfterRun& r = i->after_run;
        if (after_done::pending(r.stage)) {
            if (const auto n = rebased(r.result)) r.result = *n;
            if (const auto n = rebased(r.shown)) r.shown = *n;
        }
        // Finished rows only: one still going keeps its place (and keeps a Move from it, written_into).
        if (i->status != Status::done) continue;
        if (i->mode == Mode::folder) {
            if (const auto n = rebased(folder_now(*i))) i->moved = *n;
            continue;
        }
        if (i->finished) {
            if (const auto n = rebased(i->finished->path)) {
                i->finished->path = *n;
                if (i->unpacked.empty()) i->moved = *n; // Show selects it there, a Keep-both name too
            }
        }
        if (!i->unpacked.empty()) {
            if (const auto n = rebased(i->unpacked)) i->unpacked = *n;
        } else if (!i->finished) {
            if (const auto n = rebased(i->moved.empty() ? item_target(*i) : i->moved)) i->moved = *n;
        }
    }
    // The sets in there: their folder (Unpack again finds them), where they went and what their notes say.
    const std::string from_text = util::path_to_utf8(from);
    const std::string to_text = util::path_to_utf8(to);
    for (const auto& set : unpack_sets_) {
        if (const auto n = rebased(set->root)) set->root = *n;
        if (set->view.into.empty()) continue;
        if (const auto n = rebased(util::path_from_utf8(set->view.into))) set->view.into = util::path_to_utf8(*n);
        for (auto at = set->view.note.find(from_text); at != std::string::npos; at = set->view.note.find(from_text, at + to_text.size())) {
            set->view.note.replace(at, from_text.size(), to_text);
        }
    }
}

json::Value App::after_json(const Item& item) const {
    const AfterRun& r = after_of(item);
    Value v = after_done::row_json(after_done::View{.unpack = item.unpack_wanted,
                                                    .choices = item.after,
                                                    .stage = r.stage,
                                                    .done = r.done,
                                                    .total = r.total,
                                                    .to = r.to,
                                                    .error = r.error,
                                                    .note = item.after_run.note,
                                                    .restart = r.restart});
    if (r.stage == Stage::paused && !r.ask.empty()) {
        // The question, and what is in the target at its name ("file" or "folder"), so the page words a
        // merge and greys Replace where the kinds differ.
        Value ask = asked_json(r.ask, r.ask.size());
        for (std::size_t k = 0; k < ask.keys.size(); ++k) {
            if (ask.keys[k] == "files" && !ask.items[k].items.empty()) ask.items[k].items.front().set("mineKind", str(r.ask_mine));
        }
        v.set("ask", std::move(ask));
    }
    return v;
}

} // namespace grab::gui
