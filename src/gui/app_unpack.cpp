// Unpacking per download in the window (AFTER-DOWNLOAD.md 3.3-3.9; chunk 2): the archive sets each
// download brings, decided as their downloads end (unpack_rows), and the unpacker, which runs
// `grab.exe unpack --for-window` for one set at a time (unpack_child.hpp) and puts its result on the
// set's rows.

#include "app.hpp"

#include "after_done.hpp"
#include "cli.hpp"
#include "existing.hpp"
#include "folder.hpp"
#include "folder_job.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "open_file.hpp"
#include "sfv.hpp"
#include "unpack_child.hpp"
#include "unpack_rows.hpp"
#include "unpack_set.hpp"
#include "unpack_write.hpp"
#include "util.hpp"
#include "verify.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace grab::gui {

namespace {

using json::Value;
using unpack_rows::Entry;
using unpack_rows::Row;
using unpack_rows::State;

namespace fs = std::filesystem;

// A path as Windows compares names: two spellings of one place are one set.
fs::path::string_type place_key(const fs::path& root, std::string_view first) {
    return local::key((root / util::path_from_utf8(first)).lexically_normal());
}

// A relative local path with '/' between its folders, as unpack_set takes it.
std::string slashed(const fs::path& rel) {
    std::string s = util::path_to_utf8(rel);
    std::ranges::replace(s, '\\', '/');
    return s;
}

// The set's base name ("show" for show.part01.rar), from its first part's name alone.
std::string base_of(std::string_view first) {
    const std::vector<unpack_set::Listed> one{unpack_set::Listed{.path = std::string(first), .sfv_names = {}}};
    const auto sets = unpack_set::find(one);
    if (!sets.empty()) return sets.front().base;
    const auto at = first.find_last_of('/');
    return std::string(at == std::string_view::npos ? first : first.substr(at + 1));
}

// The question for a set whose files clash with others already there (3.7).
std::string clash_words(std::size_t count) {
    return std::format("{} from the archive {} already there. Resume to choose: replace {}, keep both, or skip.",
                       count == 1 ? std::string("1 file") : std::format("{} files", count), count == 1 ? "is" : "are",
                       count == 1 ? "it" : "them");
}

// `set` as found among `entries` (sets_among): the set, and each part's file and whether it was on
// disk, which review_sets decides by. Caller holds the queue's lock. (A template: App::UnpackSet is
// App's own.)
template <class Set>
void take_found(Set& set, const unpack_rows::Found& f, const std::vector<Entry>& entries) {
    set.set = f.set;
    set.refs.clear();
    set.on_disk.clear();
    for (const std::size_t e : f.parts) {
        set.refs.push_back(e == unpack_rows::no_entry ? -1 : entries[e].ref);
        set.on_disk.push_back(e != unpack_rows::no_entry && entries[e].on_disk);
    }
    set.view.of = f.set.parts.size();
    set.view.name = f.set.base;
}

} // namespace

std::shared_ptr<App::UnpackSet> App::set_at(const fs::path& root, const std::string& first, bool folder_row) {
    const auto key = place_key(root, first);
    for (const auto& s : unpack_sets_) {
        if (s->folder_row == folder_row && place_key(s->root, s->first) == key) return s;
    }
    auto s = std::make_shared<UnpackSet>();
    s->root = root;
    s->first = first;
    s->folder_row = folder_row;
    s->view.name = base_of(first);
    unpack_sets_.push_back(s);
    return s;
}

void App::attach(Item& item, const std::shared_ptr<UnpackSet>& set) {
    if (std::ranges::find(item.sets, set) == item.sets.end()) item.sets.push_back(set);
    if (std::ranges::find(set->rows, item.id) == set->rows.end()) set->rows.push_back(item.id);
}

unpack_rows::Row App::download_row(const Item& i) const {
    switch (i.status) {
    case Status::queued:
    case Status::running: return Row::queued;
    case Status::paused: return Row::paused;
    case Status::failed: return auto_retry_.waiting(i.id) ? Row::retrying : Row::failed;
    case Status::cancelled: return Row::cancelled;
    case Status::skipped: return Row::skipped;
    case Status::done: return Row::done;
    }
    return Row::none;
}

std::optional<App::Gathered> App::gather(int id) {
    Gathered g;
    std::vector<std::size_t> sfv_files; // entries that are .sfv files on disk, read below without the lock
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find_if(items_, [&](const auto& i) { return i->id == id && !is_up(*i); });
        if (it == items_.end()) return std::nullopt;
        const Item& item = **it;
        g.mapping = item.mapping;
        g.dir_is_dest = item.dir_is_dest;
        if (item.mode == Mode::folder) {
            // The folder's tree, by its files' local names: what the child finds on disk.
            g.folder_row = true;
            g.root = folder_now(item); // where When done's Move put it, if it did (section 9)
            const Row whole = download_row(item);
            for (std::size_t k = 0; k < item.tree.files.size(); ++k) {
                const folder::File& f = item.tree.files[k];
                Entry e{.path = slashed(local::relative(f.path, item.mapping)),
                        .on_disk = f.status == folder::State::done,
                        .row = unpack_rows::folder_file_row(f.status, whole, f.connection),
                        .fetched = f.fetched,
                        .servers = f.status == folder::State::done && f.local.empty(),
                        .verified = f.verified,
                        .declined = !item.unpack_wanted,
                        .sfv_names = {},
                        .ref = static_cast<int>(k)};
                // Keep both put the server's file under another name: the one at this name is the user's own.
                if (!f.local.empty()) {
                    e.row = Row::none;
                    e.on_disk = true;
                }
                if (e.on_disk && unpack_rows::is_sfv(e.path)) sfv_files.push_back(g.entries.size());
                g.entries.push_back(std::move(e));
            }
        } else {
            // A file row: its folder, and the files the list's file downloads bring there.
            const fs::path target = item_target(item);
            g.root = target.parent_path();
            g.target_name = util::path_to_utf8(target.filename());
            const auto root_key = local::key(g.root.lexically_normal());
            // One entry per file (unpack_rows::later_row_wins): a file cancelled, then downloaded
            // again, is the new row's.
            std::map<fs::path::string_type, std::size_t> by_name;
            for (const auto& other : items_) {
                if (is_up(*other) || other->mode != Mode::file) continue;
                const fs::path t = item_target(*other);
                if (local::key(t.parent_path().lexically_normal()) != root_key) continue;
                const bool done = other->status == Status::done;
                Entry e{.path = util::path_to_utf8(t.filename()),
                        .on_disk = false,
                        .row = download_row(*other),
                        .fetched = done && other->fetched,
                        .servers = done && other->servers,
                        .verified = other->check == verify::Mark::ok,
                        .declined = !other->unpack_wanted,
                        .sfv_names = {},
                        .ref = other->id};
                const auto key = local::key(t.filename());
                if (const auto at = by_name.find(key); at == by_name.end()) {
                    by_name.emplace(key, g.entries.size());
                    g.entries.push_back(std::move(e));
                } else if (unpack_rows::later_row_wins(g.entries[at->second].ref == id, other->id == id, other->status == Status::cancelled)) {
                    g.entries[at->second] = std::move(e);
                }
            }
        }
    }
    if (!g.folder_row) {
        // The folder on disk: the other parts and its .sfv files, whoever brought them.
        std::map<fs::path::string_type, std::size_t> by_name;
        for (std::size_t k = 0; k < g.entries.size(); ++k) by_name.emplace(local::key(util::path_from_utf8(g.entries[k].path)), k);
        std::error_code ec;
        for (fs::directory_iterator it(g.root, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code file_ec;
            if (!it->is_regular_file(file_ec)) continue;
            const auto name = it->path().filename();
            if (const auto at = by_name.find(local::key(name)); at != by_name.end()) {
                g.entries[at->second].on_disk = true;
            } else {
                by_name.emplace(local::key(name), g.entries.size());
                g.entries.push_back(Entry{.path = util::path_to_utf8(name),
                                          .on_disk = true,
                                          .row = Row::none,
                                          .fetched = false,
                                          .servers = false,
                                          .verified = false,
                                          .declined = false,
                                          .sfv_names = {},
                                          .ref = 0});
            }
        }
        for (std::size_t k = 0; k < g.entries.size(); ++k) {
            if (g.entries[k].on_disk && unpack_rows::is_sfv(g.entries[k].path)) sfv_files.push_back(k);
        }
    }
    // The .sfv files' names, which tell the sets' last parts (unpack_set::find).
    for (const std::size_t k : sfv_files) {
        if (auto loaded = sfv::load(g.root / util::path_from_utf8(g.entries[k].path))) {
            for (auto& line : loaded->lines) g.entries[k].sfv_names.push_back(std::move(line.name));
        }
    }
    return g;
}

bool App::unpack_after(const std::shared_ptr<Item>& item) {
    bool look = false;
    {
        std::lock_guard lock(mutex_);
        // A done download, or a folder that failed with some of its files in: its own sets (3.3).
        // Unpacking off: they are found too, and left alone with a note, so the menu's Unpack can
        // offer them.
        look = item->status == Status::done || (item->mode == Mode::folder && item->status == Status::failed);
        if (!look) review_sets();
    }
    if (look) find_sets(item->id, false, false);
    std::vector<NoticeDue> due;
    bool waits = false;
    {
        std::lock_guard lock(mutex_);
        item->ending = false;
        // Its when-done (section 9): after its sets' unpack, or now when there is none to wait for
        // (notices_due runs it).
        after_ended(*item);
        due = notices_due();
        if (item->status == Status::done) {
            waits = std::ranges::any_of(item->sets, [](const auto& s) { return unpack_rows::busy(s->view.state); });
            item->notice_waits = waits;
            // A Move queued keeps the "Downloaded" notification for its own end, which says where it went;
            // one that won't run said it already ("Downloaded; not moved").
            waits = waits || item->after_run.notice || std::ranges::any_of(due, [&](const NoticeDue& d) { return d.id == item->id; });
        }
    }
    send_notices(due);
    return waits;
}

void App::find_sets(int id, bool asked, bool restoring) {
    const auto g = gather(id);
    if (!g) return;
    const auto found = unpack_rows::sets_among(g->entries);
    const auto named = [](std::string_view path) { return local::key(util::path_from_utf8(path).lexically_normal()); };
    std::vector<std::size_t> mine; // the sets the row brings: a part, or an .sfv of theirs
    for (std::size_t k = 0; k < found.size(); ++k) {
        const bool sfv = std::ranges::any_of(found[k].sfv, [&](std::size_t e) { return named(g->entries[e].path) == named(g->target_name); });
        if (g->folder_row || sfv || unpack_rows::set_of(std::span(found).subspan(k, 1), g->target_name)) mine.push_back(k);
    }
    bool queued = false;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
        if (it == items_.end()) return;
        Item& item = **it;
        // Retry unpack on a row with a set not done tries those; its good ones aren't unpacked again
        // (3.8). Every set done: Unpack again, for all.
        const bool row_open = std::ranges::any_of(item.sets, [](const auto& s) { return s->view.state != State::done; });
        // An .sfv row's end also decides the sets that waited for it, whatever its names say.
        if (!g->folder_row && unpack_rows::is_sfv(g->target_name)) {
            for (std::size_t k = 0; k < found.size(); ++k) {
                if (std::ranges::contains(mine, k)) continue;
                const auto key = place_key(g->root, unpack_set::path_of(found[k].set, found[k].set.parts.front()));
                if (std::ranges::any_of(unpack_sets_, [&](const auto& s) {
                        return !s->folder_row && place_key(s->root, s->first) == key && std::ranges::contains(s->sfv_rows, id);
                    })) {
                    mine.push_back(k);
                }
            }
        }
        for (const std::size_t k : mine) {
            const auto& f = found[k];
            const std::string first = unpack_set::path_of(f.set, f.set.parts.front());
            auto set = set_at(g->root, first, g->folder_row);
            // A set ended, unpacking, or waiting for its turn is left as it is (a folder that runs
            // again never unpacks a set a second time, 3.3), unless a new download brings it or the
            // menu's Unpack asked for it again.
            const State was = set->view.state;
            const bool new_row = std::ranges::find(set->rows, item.id) == set->rows.end();
            const bool open = unpack_rows::decided_again(was, set->dropped, new_row);
            const bool again = asked && unpack_rows::unpacks_again(was, row_open);
            take_found(*set, f, g->entries);
            // Its rows: the folder's, or each part's own row and its .sfv files' rows, with the rows
            // still bringing an .sfv to its folder (it waits for them: decide).
            attach(item, set);
            if (!g->folder_row) {
                const auto join = [&](std::size_t e) {
                    if (e == unpack_rows::no_entry || g->entries[e].row == Row::none) return;
                    const auto other = std::ranges::find(items_, g->entries[e].ref, [](const auto& i) { return i->id; });
                    if (other != items_.end()) attach(**other, set);
                };
                for (const std::size_t e : f.parts) join(e);
                for (const std::size_t e : f.sfv) join(e);
                set->sfv_rows.clear();
                for (std::size_t e = 0; e < g->entries.size(); ++e) {
                    const Entry& sfv = g->entries[e];
                    if (sfv.on_disk || !unpack_rows::is_sfv(sfv.path) ||
                        (sfv.row != Row::queued && sfv.row != Row::retrying && sfv.row != Row::paused)) {
                        continue;
                    }
                    join(e);
                    set->sfv_rows.push_back(sfv.ref);
                }
            }
            if (!open && !again) continue;
            if (again || new_row) {
                // Decided afresh: by the menu's Unpack, or by the new download's own rules.
                set->asked = again;
                set->existing = existing::Choice::ask;
                set->ask.clear();
                set->ask_count = 0;
                set->view.restart = false;
            }
            const auto d = unpack_rows::decide(f, g->entries, set->asked, !g->folder_row);
            apply_decision(*set, d);
            if (restoring && set->view.state == State::turn) {
                // Nothing unpacks by itself after a restart (3.9).
                const auto back = unpack_rows::back_after_restart(item.status == Status::done, set->resume);
                set->view.state = back.state;
                set->view.restart = back.restart;
            }
            queued = queued || set->view.state == State::turn;
        }
    }
    if (queued) unpack_wake_.notify_all();
    request_save();
    dirty_ = true;
}

void App::apply_decision(UnpackSet& set, const unpack_rows::Decision& d) {
    using unpack_rows::Ready;
    set.dropped = false;
    set.view.more = d.more;
    set.view.sfv = d.sfv;
    set.view.paused = d.paused;
    set.view.failed = d.failed;
    set.view.coming = d.coming;
    set.view.error.clear();
    set.view.note.clear();
    switch (d.ready) {
    case Ready::waiting: set.view.state = State::parts; break;
    case Ready::ready:
        set.view.state = State::turn;
        set.turn = next_turn_++;
        break;
    case Ready::dropped:
        set.view.state = State::cancelled;
        set.view.note = d.why;
        set.dropped = true;
        break;
    case Ready::missing:
        set.view.state = State::failed;
        set.view.error = d.why;
        break;
    case Ready::cannot:
        set.view.state = State::cannot;
        set.view.error = d.why;
        break;
    case Ready::declined:
    case Ready::not_own:
        set.view.state = State::skipped;
        set.view.note = d.why;
        break;
    }
}

void App::review_sets() {
    bool queued = false;
    for (const auto& set : unpack_sets_) {
        const State was = set->view.state;
        if (set->set.parts.empty() || !(was == State::parts || (was == State::cancelled && set->dropped))) continue;
        // The parts as their rows stand now, from what the set was found with.
        std::vector<Entry> entries;
        unpack_rows::Found found{.set = set->set, .parts = {}, .sfv = {}};
        const Item* folder_item = nullptr;
        if (set->folder_row && !set->rows.empty()) {
            const auto it = std::ranges::find(items_, set->rows.front(), [](const auto& i) { return i->id; });
            if (it != items_.end()) folder_item = it->get();
        }
        for (std::size_t k = 0; k < set->set.parts.size(); ++k) {
            const int ref = k < set->refs.size() ? set->refs[k] : -1;
            Entry e{.path = unpack_set::path_of(set->set, set->set.parts[k]),
                    .on_disk = k < set->on_disk.size() && set->on_disk[k],
                    .row = Row::none,
                    .fetched = false,
                    .servers = false,
                    .verified = false,
                    .declined = false,
                    .sfv_names = {},
                    .ref = ref};
            if (set->folder_row) {
                if (folder_item != nullptr && ref >= 0 && static_cast<std::size_t>(ref) < folder_item->tree.files.size()) {
                    const folder::File& f = folder_item->tree.files[static_cast<std::size_t>(ref)];
                    e.row = unpack_rows::folder_file_row(f.status, download_row(*folder_item), f.connection);
                    e.fetched = f.fetched;
                    e.servers = f.status == folder::State::done && f.local.empty();
                    e.declined = !folder_item->unpack_wanted;
                }
            } else if (ref > 0) {
                const auto it = std::ranges::find(items_, ref, [](const auto& i) { return i->id; });
                if (it != items_.end()) {
                    const Item& i = **it;
                    e.row = download_row(i);
                    e.fetched = i.status == Status::done && i.fetched;
                    e.servers = i.status == Status::done && i.servers;
                    e.verified = i.check == verify::Mark::ok;
                    e.declined = !i.unpack_wanted;
                }
            }
            found.parts.push_back(entries.size());
            entries.push_back(std::move(e));
        }
        // The rows still bringing an .sfv it waits for, as they stand now.
        for (const int row : set->sfv_rows) {
            const auto it = std::ranges::find(items_, row, [](const auto& i) { return i->id; });
            if (it == items_.end()) continue;
            entries.push_back(Entry{.path = util::path_to_utf8(item_target(**it).filename()),
                                    .on_disk = false,
                                    .row = download_row(**it),
                                    .fetched = false,
                                    .servers = false,
                                    .verified = false,
                                    .declined = false,
                                    .sfv_names = {},
                                    .ref = row});
        }
        const auto d = unpack_rows::decide(found, entries, set->asked, !set->folder_row);
        // A folder's set that became whole goes to its turn only from the folder's end (find_sets,
        // after its Verify). A file rows' set whose rows all ended done (each after its own Verify)
        // goes now: it waited only for an .sfv whose download ended otherwise. Its unpack reads the
        // disk again before it starts (run_unpack).
        if (d.ready == unpack_rows::Ready::ready && set->folder_row) continue;
        apply_decision(*set, d);
        queued = queued || set->view.state == State::turn;
    }
    if (queued) unpack_wake_.notify_all();
    // A set that ended here (dropped, left alone) lets its rows' When done go on (section 9).
    after_ready();
    dirty_ = true;
}

void App::stop_sets(Item& item, StopReason reason) {
    for (const auto& set : item.sets) {
        switch (set->view.state) {
        case State::turn:
            set->view.state = reason == StopReason::pause ? State::paused : State::cancelled;
            if (reason == StopReason::cancel) set->view.note = "The unpack was cancelled.";
            break;
        case State::running:
            if (set->stop_reason == StopReason::none) {
                set->stop_reason = reason;
                set->stop.request_stop(); // the child's job ends; run_unpack removes its work folder
            }
            break;
        case State::parts:
        case State::paused: {
            // Cancel on a done download cancels its unpack, and on a folder row its paused ones too
            // (a failed folder's set waiting for its answer); a download cancelled before its end
            // drops the set waiting for its parts (review_sets), and its Retry brings it back.
            const bool cancels = item.status == Status::done || (set->view.state == State::paused && set->folder_row);
            if (reason == StopReason::cancel && cancels) {
                set->view.state = State::cancelled;
                set->view.note = "The unpack was cancelled.";
                set->view.error.clear(); // the clash question it waited with
                set->dropped = false;
                set->ask.clear();
                set->ask_count = 0;
            }
            break;
        }
        case State::done:
        case State::failed:
        case State::cannot:
        case State::cancelled:
        case State::skipped: break;
        }
    }
}

void App::run_unpacks(const std::stop_token& stop) {
    while (!stop.stop_requested()) {
        std::shared_ptr<UnpackSet> set;
        {
            std::unique_lock lock(mutex_);
            auto next = [&]() -> std::shared_ptr<UnpackSet> {
                std::shared_ptr<UnpackSet> first;
                for (const auto& s : unpack_sets_) {
                    if (s->view.state == State::turn && (!first || s->turn < first->turn)) first = s;
                }
                return first;
            };
            unpack_wake_.wait(lock, stop, [&] { return next() != nullptr; });
            if (stop.stop_requested()) return;
            set = next();
            set->view.state = State::running;
            set->view.stage = unpack::Stage::unpack;
            set->view.done = 0;
            set->view.total = 0;
            set->view.error.clear();
            set->view.note.clear();
            set->view.restart = false;
            set->view.into.clear();
            set->view.archives.clear();
            set->stop = std::stop_source{};
            set->stop_reason = StopReason::none;
        }
        dirty_ = true;
        run_unpack(set, stop);
        request_save(true);
        dirty_ = true;
        // None left waiting or running: grab closed to the tray may leave now (3.19).
        bool idle = false;
        {
            std::lock_guard lock(mutex_);
            idle = std::ranges::none_of(unpack_sets_, [](const auto& s) { return unpack_rows::busy(s->view.state); });
            // Ended by itself (unpacked, failed, can't, or paused with its clash question): it counts
            // for the queue's end (3.12, 3.19; decision 5: a question doesn't keep the PC on); a
            // pause, a cancel or grab closing doesn't.
            const auto state = set->view.state;
            const bool question = state == State::paused && !set->ask.empty();
            if (state == State::done || state == State::failed || state == State::cannot || question) ended_by_itself_ = true;
        }
        if (idle && !stop.stop_requested() && host_.on_unpacked) host_.on_unpacked({}, {}, true);
    }
}

void App::run_unpack(const std::shared_ptr<UnpackSet>& set, const std::stop_token& stop) {
    // Ends the set's run with `state` and its words, and tells its rows.
    const auto end = [&](State state, std::string error, std::string note) {
        std::vector<NoticeDue> due;
        {
            std::lock_guard lock(mutex_);
            set->view.state = state;
            set->view.error = std::move(error);
            set->view.note = std::move(note);
            due = notices_due();
        }
        send_notices(due);
    };
    int row = 0;
    bool asked = false;
    existing::Choice answer{};
    std::stop_token set_stop;
    {
        std::lock_guard lock(mutex_);
        for (const int id : set->rows) {
            if (std::ranges::any_of(items_, [&](const auto& i) { return i->id == id; })) {
                row = id;
                break;
            }
        }
        asked = set->asked;
        answer = set->existing;
        set_stop = set->stop.get_token();
    }
    const auto g = row != 0 ? gather(row) : std::nullopt;
    if (!g) return end(State::failed, "Unpack failed: its download isn't in the list any more.", {});
    // The set as the disk has it now, decided again: a part removed or changed meanwhile stops it.
    const auto found = unpack_rows::sets_among(g->entries);
    const auto at = unpack_rows::set_of(found, set->first);
    if (!at) return end(State::failed, std::format("Unpack failed: {} isn't there any more.", set->first), {});
    const auto& f = found[*at];
    {
        // The set as found now (a set restored from queue.json had none): what review_sets decides by.
        std::lock_guard lock(mutex_);
        take_found(*set, f, g->entries);
    }
    if (const auto d = unpack_rows::decide(f, g->entries, asked, !g->folder_row); d.ready != unpack_rows::Ready::ready) {
        std::vector<NoticeDue> due;
        {
            std::lock_guard lock(mutex_);
            apply_decision(*set, d);
            due = notices_due();
        }
        return send_notices(due);
    }
    // grab.exe beside grab-gui.exe, never from PATH (3.4).
    const fs::path grab_exe = util::self_exe_path().parent_path() / L"grab.exe";
    if (std::error_code ec; !fs::is_regular_file(grab_exe, ec)) {
        return end(State::cannot, "Can't unpack: grab.exe isn't next to grab-gui.exe.", {});
    }
    const auto placement = !g->folder_row                          ? unpack::Placement::lone
                           : f.set.folder.empty() && g->dir_is_dest ? unpack::Placement::rule_folder
                                                                    : unpack::Placement::folder;
    const auto request = unpack_rows::request_for(f, g->entries, g->root, placement, g->mapping, answer, after_unpack_.load());
    const std::string name = f.set.base;
    {
        std::lock_guard lock(mutex_);
        set->view.into = util::path_to_utf8(request.target); // where it goes, for the row's tooltip
    }
    log::write("unpack", {"start", name, util::path_to_utf8(request.target), std::format("{} parts", request.parts.size())});

    // What the child says as it goes: its progress on the rows, the rest kept for its end.
    struct Heard {
        fs::path work;
        std::optional<unpack::Clashes> clashes;
        std::optional<unpack::Headers> headers;
        fs::path first_placed;
        std::uint64_t first_size = 0;
        std::size_t placed = 0;
    };
    auto heard = std::make_shared<Heard>();
    std::mutex heard_mutex;
    std::stop_source run_stop;
    const std::stop_callback on_set(set_stop, [&run_stop] { run_stop.request_stop(); });
    const std::stop_callback on_app(stop, [&run_stop] { run_stop.request_stop(); });
    const unpack::ChildRun run{.grab_exe = grab_exe,
                               .stop = run_stop.get_token(),
                               .event =
                                   [&](const unpack::Event& e) {
                                       if (const auto* p = std::get_if<unpack::Progress>(&e)) {
                                           std::lock_guard lock(mutex_);
                                           set->view.stage = p->stage;
                                           set->view.done = p->done;
                                           set->view.total = p->total;
                                           dirty_ = true;
                                           return;
                                       }
                                       std::lock_guard lock(heard_mutex);
                                       if (const auto* w = std::get_if<unpack::Work>(&e)) heard->work = w->path;
                                       else if (const auto* c = std::get_if<unpack::Clashes>(&e)) heard->clashes = *c;
                                       else if (const auto* h = std::get_if<unpack::Headers>(&e)) heard->headers = *h;
                                       else if (const auto* placed = std::get_if<unpack::Placed>(&e)) {
                                           if (heard->placed++ == 0) {
                                               heard->first_placed = placed->path;
                                               heard->first_size = placed->size;
                                           }
                                       }
                                   },
                               .memory = unpack::child_memory,
                               .silence = unpack::child_silence};
    const unpack::Unpacked result = unpack::run_child(request, run);

    StopReason reason{};
    {
        std::lock_guard lock(mutex_);
        reason = set->stop_reason;
        set->stop_reason = StopReason::none;
    }
    // A child stopped, killed or crashed leaves its work folder; it goes now (3.6), and nothing in the
    // target changed. (One that ended by itself removed its own; a file a failed move couldn't put
    // back keeps it, and remove_work_folder leaves it so.)
    if (!heard->work.empty() && result.end != unpack::End::done && result.end != unpack::End::clash) {
        if (const auto why = unpack::remove_work_folder(heard->work); !why.empty()) {
            log::write("unpack", {"leftover", name, util::path_to_utf8(heard->work), why});
        }
    }
    if (result.end == unpack::End::cancelled) {
        log::write("unpack", {"stopped", name, reason == StopReason::pause    ? "paused"
                                               : reason == StopReason::cancel ? "cancelled"
                                                                              : "grab closing"});
        if (reason == StopReason::pause) return end(State::paused, {}, {});
        if (reason == StopReason::cancel) return end(State::cancelled, {}, "The unpack was cancelled.");
        // grab closing: it waits for its turn again, and is saved so (it comes back paused).
        std::lock_guard lock(mutex_);
        set->view.state = State::turn;
        return;
    }
    log::write("unpack", {std::string(unpack::end_name(result.end)), name, result.message});
    switch (result.end) {
    case unpack::End::done: {
        // Open and Show on its file rows go to what was unpacked (3.8): the one file, else the
        // folder of its own, else the first thing placed at the top of where they went.
        fs::path shown;
        if (!result.single.empty()) {
            shown = result.single;
        } else if (heard->headers && heard->headers->own_folder) {
            shown = result.into;
        } else if (!heard->first_placed.empty() && !result.into.empty()) {
            const auto rel = heard->first_placed.lexically_relative(result.into);
            shown = rel.empty() || rel.begin() == rel.end() ? result.into : result.into / *rel.begin();
        }
        {
            std::lock_guard lock(mutex_);
            if (!result.into.empty()) set->view.into = util::path_to_utf8(result.into);
            // Whether the archives are still there: Unpack again can run (3.8).
            set->view.archives = result.removed > 0 ? "gone" : "kept";
            for (const int id : set->rows) {
                const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
                if (it == items_.end() || (*it)->mode != Mode::file) continue;
                (*it)->unpacked = shown;
                if (!result.single.empty()) {
                    (*it)->finished = open_file::Finished{.path = result.single, .size = result.bytes};
                }
            }
        }
        return end(State::done, {}, result.message);
    }
    case unpack::End::clash: {
        // The download's own question (3.7): the row pauses its unpack until it is answered.
        std::vector<NoticeDue> due;
        {
            std::lock_guard lock(mutex_);
            set->ask.clear();
            std::size_t count = 0;
            if (heard->clashes) {
                count = heard->clashes->files.size() + heard->clashes->more;
                for (const auto& c : heard->clashes->files) {
                    if (set->ask.size() == 5) break;
                    set->ask.push_back(Asked{.name = c.entry,
                                             .size = c.size,
                                             .modified = c.modified,
                                             .mine = existing::Local{.size = c.there_size, .modified = c.there_modified},
                                             .kind = {},
                                             .index = 0,
                                             .folder = {}});
                }
            }
            set->ask_count = std::max<std::size_t>(count, 1);
            set->view.state = State::paused;
            set->view.error = clash_words(set->ask_count);
            set->view.note.clear();
            due = notices_due();
        }
        send_notices(due);
        return;
    }
    case unpack::End::cannot: return end(State::cannot, result.message, {});
    case unpack::End::failed:
    case unpack::End::cancelled: break;
    }
    // A part its .sfv found damaged (3.7): deleted and fetched again by Retry when grab fetched it
    // and Verify didn't prove it the server's, else the release (or the user's own file) is damaged.
    if (!result.damaged.empty()) {
        std::string first_words;
        bool refetch = false;
        bool later = false; // a part to fetch again whose download runs again now: its end decides the set
        std::vector<fs::path> remove;
        std::vector<NoticeDue> due;
        {
            std::lock_guard lock(mutex_);
            for (const auto& damaged : result.damaged) {
                const auto part = std::ranges::find_if(f.parts, [&](std::size_t e) {
                    return e != unpack_rows::no_entry && local::key(util::path_from_utf8(g->entries[e].path).filename()) ==
                                                             local::key(util::path_from_utf8(damaged));
                });
                if (part == f.parts.end()) continue;
                const Entry& e = g->entries[*part];
                const auto how = unpack_rows::damage_of(e);
                const std::string words = unpack_rows::damage_text(damaged, how);
                if (how != unpack_rows::Damage::refetch) {
                    if (first_words.empty()) first_words = words;
                    continue;
                }
                // The part's download fails with these words; its Retry fetches it again, then the set
                // unpacks. Not while that download runs again (a folder's Retry of other files): its
                // end decides the set again.
                const auto ended = [](const Item& i) { return i.status == Status::done || i.status == Status::failed; };
                if (g->folder_row) {
                    const auto it = std::ranges::find(items_, row, [](const auto& i) { return i->id; });
                    if (it == items_.end() || e.ref < 0 || static_cast<std::size_t>(e.ref) >= (*it)->tree.files.size()) continue;
                    if (!ended(**it)) {
                        later = true;
                        continue;
                    }
                    Item& item = **it;
                    folder::File& file = item.tree.files[static_cast<std::size_t>(e.ref)];
                    file.status = folder::State::failed;
                    file.error = words;
                    file.bytes = 0;
                    file.fetched = false;
                    file.verified = false;
                    item.status = Status::failed;
                    item.error = words;
                    item.touched = true;
                    remove.push_back(folder::target_of(item_dir(item), file, item.mapping));
                } else {
                    const auto it = std::ranges::find(items_, e.ref, [](const auto& i) { return i->id; });
                    if (it == items_.end()) continue;
                    if (!ended(**it)) {
                        later = true;
                        continue;
                    }
                    Item& item = **it;
                    item.status = Status::failed;
                    item.error = words;
                    item.bytes = 0;
                    item.fetched = false;
                    item.finished.reset();
                    item.check = verify::Mark::none;
                    item.servers = false;
                    remove.push_back(item_target(item));
                }
                if (!refetch) first_words = words; // the words of what is done about it come first
                refetch = true;
            }
            if (refetch) {
                // It waits for the part's Retry; the rows say why.
                set->view.state = State::parts;
                set->view.error = first_words;
                review_sets();
                set->view.error = first_words;
            } else if (later && first_words.empty()) {
                set->view.state = State::parts;
                set->view.error.clear();
                review_sets();
            } else {
                set->view.state = State::failed;
                set->view.error = first_words.empty() ? result.message : first_words;
            }
            due = notices_due();
        }
        for (const auto& p : remove) {
            std::error_code ec;
            fs::remove(p, ec);
        }
        send_notices(due);
        request_save(true);
        return;
    }
    end(State::failed, result.message, {});
}

std::vector<App::NoticeDue> App::notices_due() {
    // The when-done of rows whose sets just ended runs first (section 9): a Move queued now keeps the
    // row's notification for its own end.
    after_ready();
    std::vector<NoticeDue> due = std::exchange(after_said_, {});
    // A Move that waits for its row's sets goes once they end (run_moves).
    move_wake_.notify_all();
    for (const auto& item : items_) {
        if (!item->notice_waits) continue;
        if (std::ranges::any_of(item->sets, [](const auto& s) { return unpack_rows::busy(s->view.state); })) continue;
        if (item->after_run.notice && after_done::pending(item->after_run.stage)) continue;
        item->notice_waits = false;
        NoticeDue d{.name = item->name, .sets = {}, .id = item->id, .said = std::nullopt};
        for (const auto& s : item->sets) d.sets.push_back(s->view);
        due.push_back(std::move(d));
    }
    return due;
}

void App::send_notices(const std::vector<NoticeDue>& due) const {
    if (!host_.on_unpacked) return;
    for (const auto& d : due) {
        const auto n = d.said ? *d.said : unpack_rows::notice(d.name, d.sets);
        host_.on_unpacked(n.title, n.text, n.ok);
    }
}

void App::unpack_items(const Value& msg, bool on) {
    std::vector<int> ids;
    if (const Value* list = msg.find("ids"); list != nullptr && list->kind == Value::Kind::array) {
        for (const Value& v : list->items) {
            if (v.kind == Value::Kind::number) ids.push_back(static_cast<int>(v.number));
        }
    }
    std::vector<int> look; // done downloads to unpack now (Unpack, Unpack again, Retry unpack)
    std::vector<std::string> notes; // rows left alone, and why
    std::vector<NoticeDue> due;
    {
        std::lock_guard lock(mutex_);
        for (const int id : ids) {
            const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
            if (it == items_.end() || is_up(**it)) continue;
            Item& item = **it;
            // A finished row whose When done moves it now (section 9): the unpack after the Move, never
            // beside it. One whose own download file was moved is unpacked where it is now, not from here.
            const bool ended = item.status == Status::done || (item.mode == Mode::folder && item.status == Status::failed);
            if (on && ended) {
                if (after_done::busy(after_of(item).stage)) {
                    notes.push_back(std::format("{}: unpack it after its move.", item.name));
                    continue;
                }
                if (item.mode == Mode::file && !item.moved.empty()) {
                    notes.push_back(std::format("{} was moved to {}: unpack it from there.", item.name,
                                                util::path_to_utf8(item.moved.parent_path())));
                    continue;
                }
            }
            item.unpack_wanted = on;
            if (!on) {
                decline_sets(item);
                continue;
            }
            // A download still going unpacks when it ends; a finished one now.
            if (ended) look.push_back(id);
        }
        due = notices_due();
    }
    send_notices(due);
    if (!notes.empty()) post_downloads_note(util::join(notes, " "));
    for (const int id : look) find_sets(id, true, false);
    request_save();
    dirty_ = true;
    flush();
}

void App::decline_sets(Item& item) {
    // Don't unpack: its sets aren't unpacked, one unpacking stops (3.10).
    for (const auto& set : item.sets) {
        if (set->view.state == State::running) {
            if (set->stop_reason == StopReason::none) {
                set->stop_reason = StopReason::cancel;
                set->stop.request_stop();
            }
        } else if (unpack_rows::unfinished(set->view.state)) {
            set->view.state = State::skipped;
            set->view.note = "Not unpacked: Don't unpack was chosen. Unpack does it on request.";
            set->ask.clear();
            set->ask_count = 0;
        }
    }
}

std::vector<unpack_rows::SetView> App::unpack_views(const Item& item) const {
    std::vector<unpack_rows::SetView> views;
    views.reserve(item.sets.size());
    for (const auto& s : item.sets) {
        unpack_rows::SetView v = s->view;
        v.asking = !s->ask.empty();
        v.dropped = s->dropped;
        if (v.state == State::turn) {
            // The set just ahead of it in the queue (3.8: "after show.s01e02").
            const UnpackSet* ahead = nullptr;
            for (const auto& o : unpack_sets_) {
                if (unpack_rows::busy(o->view.state) && o->turn < s->turn && (ahead == nullptr || o->turn > ahead->turn)) ahead = o.get();
            }
            if (ahead != nullptr) v.after = ahead->view.name;
        }
        views.push_back(std::move(v));
    }
    return views;
}

json::Value App::unpack_json(const Item& item) const {
    const auto views = unpack_views(item);
    Value v = unpack_rows::row_json(views);
    if (const auto k = unpack_rows::asking_set(views); k && v.kind == Value::Kind::object) {
        // Which set asks: an answer goes to it only (resolve_existing), never to another set's files
        // that asked since the page showed the question.
        Value ask = asked_json(item.sets[*k]->ask, item.sets[*k]->ask_count);
        ask.set("set", Value::make_string(item.sets[*k]->first));
        v.set("ask", std::move(ask));
    }
    return v;
}

} // namespace grab::gui
