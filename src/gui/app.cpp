#include "app.hpp"

#include "about.hpp"
#include "activity.hpp"
#include "after_done.hpp"
#include "browse.hpp"
#include "config.hpp"
#include "conn_budget.hpp"
#include "engine.hpp"
#include "file_list.hpp"
#include "folder.hpp"
#include "folder_job.hpp"
#include "guard.hpp"
#include "gui_state.hpp"
#include "ini.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "learned_limit.hpp"
#include "limit_mark.hpp"
#include "listing.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "move_to.hpp"
#include "notices.hpp"
#include "open_file.hpp"
#include "pins.hpp"
#include "play_server.hpp"
#include "power.hpp"
#include "power_act.hpp"
#include "preview.hpp"
#include "process.hpp"
#include "proxy.hpp"
#include "queue_end.hpp"
#include "queue_row.hpp"
#include "queue_view.hpp"
#include "quote.hpp"
#include "rclone_encoding.hpp"
#include "rclone_import.hpp"
#include "refusal.hpp"
#include "regional.hpp"
#include "remote.hpp"
#include "resources.hpp"
#include "saveto.hpp"
#include "schedule.hpp"
#include "server_ops.hpp"
#include "space.hpp"
#include "speed.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_read.hpp"
#include "ssh_words.hpp"
#include "update.hpp"
#include "upload.hpp"
#include "upload_existing.hpp"
#include "upload_folder.hpp"
#include "util.hpp"
#include "verify.hpp"

#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>   // IWYU pragma: keep (SHGetKnownFolderPath via shlobj_core.h)
#include <shobjidl.h> // IWYU pragma: keep (IFileOpenDialog via shobjidl_core.h)
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#ifndef GRAB_VERSION
#define GRAB_VERSION "dev"
#endif

using Microsoft::WRL::ComPtr;

namespace grab::gui {

namespace {

std::optional<std::int64_t> seconds_to_ns(std::optional<std::int64_t> seconds) {
    if (!seconds) return std::nullopt;
    return *seconds * 1'000'000'000;
}

using json::Value;

// A folder's files go to the page in chunks of this many rows, one per turn of the message loop,
// so the window keeps answering while a 177,000-file folder's list goes (DOWNLOADS-UI.md 6.3).
constexpr std::size_t files_chunk = 5000;
// queue.json is saved at most this often while downloads change it (DOWNLOADS-UI.md 6.5).
constexpr auto queue_save_gap = std::chrono::seconds(2);
// How long closing waits for a change it stopped to end, and a copy to remove what it made (its
// temps, the empty folders it made) once the copy-data piece it was in has ended
// (server_files::close_wait), before every connection is cut.
constexpr auto files_close_wait = std::chrono::seconds(5);

Value str(std::string s) { return Value::make_string(std::move(s)); }
Value num(double n) { return Value::make_number(n); }
// A time in seconds for the page (1.5 for 1500 ms); null when not set.
Value seconds_json(const std::optional<std::chrono::milliseconds>& t) {
    if (!t) return Value{};
    return num(static_cast<double>(t->count()) / 1000);
}

const char* status_name(int s) {
    constexpr const char* names[] = {"queued", "running", "paused", "done", "failed", "cancelled", "skipped"}; // Status order
    return names[s];
}

// A running download's phase for the page; nullptr for none (it is fetching).
const char* phase_name(int p) {
    constexpr std::array<const char*, 4> names = {nullptr, "listing", "checking", "verifying"}; // Phase order
    return names[static_cast<std::size_t>(p)];
}

Mode mode_of(const Value& msg) { return msg.string_of("mode") == "folder" ? Mode::folder : Mode::file; }

int int_of(const Value& msg, std::string_view key, int fallback = 0) {
    const Value* v = msg.find(key);
    return v != nullptr && v->kind == Value::Kind::number ? static_cast<int>(v->number) : fallback;
}

bool bool_of(const Value& msg, std::string_view key) {
    const Value* v = msg.find(key);
    return v != nullptr && v->kind == Value::Kind::boolean && v->boolean;
}

// The route the server form gives (PROXIES.md 3.5): "proxyKind" none (directly), socks5 or http,
// with "proxyHost", "proxyPort" and "proxyUser" as typed; its password ("proxySecret") is read
// apart. nullopt: no kind chosen (an Edit whose proxy grab can't offer has to choose one).
std::optional<proxy::Proxy> proxy_of(const Value& msg) {
    const std::string kind = msg.string_of("proxyKind").value_or("");
    if (kind == "none") return proxy::Proxy{};
    if (kind != "socks5" && kind != "http") return std::nullopt;
    return proxy::Proxy{.kind = kind == "socks5" ? proxy::Kind::socks5 : proxy::Kind::http,
                        .host = std::string(util::trim_typed(msg.string_of("proxyHost").value_or(""))),
                        .port = int_of(msg, "proxyPort"),
                        .user = std::string(util::trim_typed(msg.string_of("proxyUser").value_or(""))),
                        .password = {}};
}

// A server change with its proxy's password, typed in the form, put back for the one call that
// needs it (the checks, the host-key fetch, the save); wiped when it goes.
class WithProxyPassword {
public:
    WithProxyPassword(servers::NewServer s, const std::string& password) : s_(std::move(s)) {
        if (s_.proxy) s_.proxy->password = password;
    }
    ~WithProxyPassword() {
        if (s_.proxy) SecureZeroMemory(s_.proxy->password.data(), s_.proxy->password.size());
    }
    WithProxyPassword(const WithProxyPassword&) = delete;
    WithProxyPassword& operator=(const WithProxyPassword&) = delete;
    WithProxyPassword(WithProxyPassword&&) = delete;
    WithProxyPassword& operator=(WithProxyPassword&&) = delete;
    [[nodiscard]] const servers::NewServer& get() const { return s_; }

private:
    servers::NewServer s_;
};

// "socks5", "http", or "none".
const char* proxy_kind_name(proxy::Kind kind) {
    return kind == proxy::Kind::socks5 ? "socks5" : kind == proxy::Kind::http ? "http" : "none";
}

// "line" (grab.conf's `proxy` line), "kept" (grab's store, in rclone's form), or "" (directly).
const char* proxy_from_name(guard::ProxyFrom from) {
    return from == guard::ProxyFrom::line ? "line" : from == guard::ProxyFrom::kept ? "kept" : "";
}

// An upload question's choices for single files, "overrides" {"<place in its list>": choice}:
// those of upload_existing.hpp's names but Ask, the rest left out.
std::map<std::size_t, upload::Existing> own_choices(const Value& msg) {
    std::map<std::size_t, upload::Existing> own;
    const Value* o = msg.find("overrides");
    if (o == nullptr || o->kind != Value::Kind::object) return own;
    for (std::size_t k = 0; k < o->keys.size() && k < o->items.size(); ++k) {
        const std::string& key = o->keys[k];
        std::size_t at = 0;
        const auto [end, ec] = std::from_chars(key.data(), key.data() + key.size(), at);
        if (ec != std::errc{} || end != key.data() + key.size() || o->items[k].kind != Value::Kind::string) continue;
        if (const auto e = upload::parse_existing(o->items[k].str); e && *e != upload::Existing::ask) own[at] = *e;
    }
    return own;
}

// Bandwidth priority names and weights (4:2:1).
int weight_of(std::string_view priority) { return priority == "high" ? 4 : priority == "low" ? 1 : 2; }
const char* priority_name(int weight) { return weight >= 4 ? "high" : weight <= 1 ? "low" : "normal"; }

// The speed limits' directions as the page names them ("limit" {down, up}, setLimit's dir).
const char* dir_key(schedule::Dir dir) { return dir == schedule::Dir::up ? "up" : "down"; }

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// A search's notes (engine::SearchResult::notes) on its server's status, for the status line.
void set_notes(Value& status, const std::vector<std::string>& notes) {
    if (notes.empty()) return;
    Value list = Value::make_array();
    for (const auto& n : notes) list.push(str(n));
    status.set("notes", std::move(list));
}

double ms_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

std::string known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::string out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = util::to_utf8(p);
    CoTaskMemFree(p);
    return out;
}

} // namespace

App::App(Host host, std::filesystem::path config_path, std::filesystem::path state_path)
    : host_(std::move(host)),
      config_path_(std::move(config_path)),
      state_path_(std::move(state_path)),
      queue_path_(state_path_.parent_path() / "queue.json"),
      uploads_path_(state_path_.parent_path() / "uploads.json"),
      records_dir_(state_path_.parent_path() / "uploads"),
      recent_path_(state_path_.parent_path() / "recent"),
      pins_path_(state_path_.parent_path() / "pins"),
      saveto_path_(state_path_.parent_path() / "saveto"),
      limits_path_(state_path_.parent_path() / "limits.json"),
      marks_(std::make_shared<limit_mark::Marks>(limit_mark::file_for(limits_path_))),
      limits_(limits_path_, marks_),
      connections_([this](const std::string& server, int budget) { on_budget_learned(server, budget); }) {
    if (auto saved = read_gui_state(state_path_); !saved) {
        set_aside("grab's settings", state_path_, saved.error(), "the defaults are used");
    } else if (*saved) {
        state_ = std::move(**saved);
    }
    parallel_ = state_.parallel;
    // What a server's pool is turned away (LIMITS.md 3.3): the window's tries at one more hear it
    // first (a try turned away is judged there), then every user of the server counts it, and a
    // limit the pool confirmed lowers the seats here too (on_budget_learned keeps it). Its pool wrote
    // the log's line. Each pool holds the two programs' mark while it has connections (3.8).
    pools_.mark(marks_);
    pools_.on_refusal([this](const std::string& server, const ssh::Report& report) {
        limits_.refused(server, report.verdict, learned::now());
        connections_.refused(server, report.verdict);
        report_limits();
    });
    // A server's changed key, met by whatever connected to it, and when it is over: its card says so
    // (ADD-SERVER.md 5.4). On the thread that met it.
    key_check::on_change([this](const std::string& host, int port, bool changed) {
        Value v = Value::make_object();
        v.set("type", str("keyChanged"));
        v.set("host", str(host));
        v.set("port", num(port));
        v.set("changed", Value::make_bool(changed));
        post(v);
        // The trusted key was met there again: what had stopped at the other one goes on, for every server at
        // that address and behind it, as their cards now say. Not on this thread, which is in a login.
        if (changed) return;
        host_.defer([this, host = std::string(host), port] {
            if (closed_) return;
            for (const auto& server : let_again(host, port, {})) browse_one(server, false);
        });
    });
    // Learned connection limits are in limits.json, shared with the command (G195); what gui.json
    // held before moves there once.
    if (std::error_code ec; !state_.server_limits.empty() && !std::filesystem::exists(limits_path_, ec)) {
        const auto& [server, n] = *state_.server_limits.begin();
        report_save("the learned connection limits", save_learned_limit(limits_path_, server, n, state_.server_limits),
                    limits_unsaved_);
    }
    timings_ = state_.timings;
    verify_downloads_ = state_.verify_downloads;
    auto_retry_.set(state_.auto_retry);
    apply_formats();
    // grab's log (log.hpp): [grab]'s keys as grab.conf holds them now (read again when Settings
    // opens and after each change there); a log that can't be written is said once, in the banner,
    // and Settings' status line follows it both ways (an empty why: it is written again).
    log::set_program("gui");
    log::apply(config_path_);
    log::on_failure([this](const std::string& why) {
        host_.defer([this, why] {
            if (why.empty()) {
                if (page_ready_) post_log_status();
                return;
            }
            const std::string text = std::format("grab couldn't write its log ({}); it goes on without it.", why);
            if (!page_ready_) {
                notices_.push_back(text);
                return;
            }
            Value v = Value::make_object();
            v.set("type", str("error"));
            v.set("message", str(text));
            post(v);
            post_log_status();
        });
    });
    log::write("start", {std::format("grab-gui {}", GRAB_VERSION), util::path_to_utf8(config_path_)});
    upload_existing_ = upload::parse_existing(state_.upload_existing).value_or(upload::Existing::ask);
    // The speed limits that hold now; the first tick() tells the page and drops a change that no
    // longer holds.
    for (const auto dir : {schedule::Dir::down, schedule::Dir::up}) {
        if (const auto applied = current_limit(dir, schedule::local_now()); applied.limit.on) {
            (dir == schedule::Dir::up ? up_limiter_ : down_limiter_).set_rate(schedule::bytes_per_s(applied.limit.mibps));
        }
    }
    // Output of an earlier update: an installer update outlives the window that followed it. One
    // still open stays: its `grab update` (or grab-gui) still runs and writes it, and what an
    // update did is kept apart from it (update::Result).
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::temp_directory_path(ec), ec)) {
        const auto name = e.path().filename().wstring();
        if ((name.starts_with(L"grab-update-") && name.ends_with(L".log")) || name == L"grab-gui-restart.log") {
            util::remove_if_unused(e.path());
        }
    }
    ui_thread_ = GetCurrentThreadId();
    restore_queue();
#ifndef NDEBUG
    // Tests: a synthetic folder of N files that advance by themselves, without a server or disk.
    if (const auto fake = util::getenv_utf8("GRAB_TEST_FAKE_FOLDER")) {
        std::size_t n = 0;
        if (std::from_chars(fake->data(), fake->data() + fake->size(), n).ec == std::errc{} && n > 0) add_fake_folder(n);
    }
    // Live checks of the queue's end: a shorter countdown (AFTER-DOWNLOAD.md 3.18), 1 to 3600 s, over
    // Settings' (below and in set_setting).
    if (const auto s = util::getenv_utf8("GRAB_TEST_COUNTDOWN")) {
        int n = 0;
        if (std::from_chars(s->data(), s->data() + s->size(), n).ec == std::errc{} && n > 0) {
            test_countdown_ = std::chrono::seconds(std::min(n, 3600));
        }
    }
#endif
    // The countdown's length: Settings → Transfers' (gui.json's queueEndCountdown).
    queue_end_.length = test_countdown_.value_or(state_.queue_end_countdown);
    // What this PC can do when the queue ends (3.13): asked now, and again at each choice.
    caps_ = power::ask();
    lists_dir_ = file_list::dir_for(config_path_);
    prune_lists();
    // grab 0.19's servers move from rclone.conf into grab.conf once (rclone_import.hpp), here on
    // the settings thread before its first server list, so the page's list (send_init, UI thread)
    // never waits on the settings lock for it; the list is sent again once it's done. Then the
    // one-time notice naming the servers moved (by this window or by a command before it), with
    // what each still needs (server_ops::import_banner); imported.json forgets them as it's made.
    // The settings' notices not shown yet in this configuration follow it (notices.hpp).
    settings_task([this](std::stop_token) {
        const auto files = rclone_import::files_for(config_path_);
        auto applied = rclone_import::apply(files);
        std::vector<std::string> notes;
        if (applied) {
            for (const auto& note : applied->notes) notes.push_back(std::format("[{}] {}", note.server, note.text));
            // Recorded, the note on grab's own old files comes with the notices below.
            if (!applied->old_files.empty() && !applied->old_files_recorded) notes.push_back(applied->old_files);
        }
        // The names leave imported.json only once the notice can be made (a grab.conf load_env
        // refuses keeps them for a later window).
        std::string banner;
        if (!notes.empty() || rclone_import::banner_waiting(files.state_dir)) {
            if (auto env = load_env()) {
                const auto names = rclone_import::take_banner(files.state_dir).value_or(std::vector<std::string>{});
                if (!names.empty() || !notes.empty()) {
                    banner = server_ops::import_banner(names, server_ops::list_servers(*env), notes);
                }
            }
        }
        if (auto all = notices::for_config(config_path_)) {
            auto fresh = notices::take_new(notices::path_in(state_dir(config_path_)), *all);
            for (const auto& n : fresh ? *fresh : *all) banner += (banner.empty() ? "" : "\n") + n.text;
        }
        const bool changed = !applied || !applied->imported.empty() || !applied->failed.empty();
        if (!changed && banner.empty()) return;
        host_.defer([this, changed, banner = std::move(banner), why = applied ? std::string() : applied.error()] {
            if (!why.empty()) notices_.push_back(why);
            if (!banner.empty()) import_banner_ = banner;
            if (!page_ready_) return; // its init takes the list, the notices and the banner
            if (changed) send_init();
            post_import_banner();
            if (!notices_.empty()) {
                Value v = Value::make_object();
                v.set("type", str("error"));
                v.set("message", str(util::join(std::exchange(notices_, {}), " ")));
                post(v);
            }
        });
    });
    discarder_ = std::jthread([this](const std::stop_token& stop) { run_discards(stop); });
    // What uploads left on servers before (a cancel that couldn't reach them) is tried again now.
    cleaner_ = std::jthread([this](const std::stop_token& stop) { run_cleanups(stop); });
    {
        std::set<std::string> servers;
        for (const auto& l : leftovers_) servers.insert(l.server);
        for (const auto& server : servers) wake_cleaner(server);
    }
    {
        // Restored When done: a Move comes back paused, or goes to its turn after an update's restart
        // (section 9).
        std::lock_guard lock(mutex_);
        after_ready();
    }
    // One Move at a time, beside the downloads.
    mover_ = std::jthread([this](const std::stop_token& stop) { run_moves(stop); });
    saver_ = std::jthread([this](const std::stop_token& stop) { run_saves(stop); });
    // Up to max_parallel downloads at once; parallel_ decides how many actually run.
    for (int i = 0; i < max_parallel; ++i) {
        workers_.emplace_back([this](std::stop_token stop) { worker_loop(std::move(stop)); });
    }
}

App::~App() {
    try {
        close();
    } catch (...) {
        // A save that threw (no memory left): the threads still stop as their members go, and
        // nothing waits on a server meanwhile.
        ssh::close_all_connections();
    }
}

void App::close() {
    if (closed_) return;
    closed_ = true;
    log::write("stop", {"grab-gui"});
    log::on_failure({}); // nothing deferred onto a window that is going
    key_check::on_change({});
    busy_mark_.hold(false); // another grab's queue end no longer waits for this one
    // The mover first (section 9): no Move starts from here on. A copy running stops, its temp goes,
    // and it is saved waiting: it comes back paused, or goes on after an update's restart; the saver's
    // last save has what it came to (mover_ ends before saver_).
    mover_.request_stop();
    move_wake_.notify_all();
    // First what outlives the program: running downloads are saved as unfinished (marked to go
    // on by themselves when an update restarts grab-gui), however the threads end below.
    save_state();
    save_queue();
    // Previews and Play first (review G42): nothing queued starts any more, and the running ones
    // stop at their next READs; their workers are joined before the members they use.
    {
        std::scoped_lock lock(play_mutex_);
        play_next_.reset();
        play_current_.request_stop(); // its wait for the warm part ends, and no player starts
    }
    play_thread_.request_stop();
    play_wake_.notify_all();
    preview_jobs_.stop_all();
    {
        std::scoped_lock lock(preview_mutex_);
        preview_queue_.clear();
        for (auto& worker : preview_workers_) worker.request_stop();
    }
    preview_wake_.notify_all();
    // Every other thread is told now, not only when its member is destroyed: a Browse or a list
    // refresh left for its turn could log in again meanwhile.
    if (search_thread_.joinable()) search_thread_.request_stop();
    if (browse_thread_.joinable()) browse_thread_.request_stop();
    {
        std::scoped_lock lock(lists_mutex_);
        for (auto& [server, refresh] : refresh_threads_) refresh.request_stop();
    }
    if (settings_thread_.joinable()) settings_thread_.request_stop();
    {
        std::scoped_lock lock(checks_mutex_);
        for (const auto& c : checks_) c->thread.request_stop();
    }
    {
        // Browse's changes and looks stop too: a copy or delete between its files or pieces (what
        // they changed starts no list refresh now: files_changed).
        files_closing_ = true;
        std::scoped_lock lock(files_mutex_);
        for (const auto& t : files_tasks_) t->thread.request_stop();
    }
    cleaner_.request_stop(); // what it hasn't removed yet stays in uploads.json, for the next start
    if (update_check_thread_.joinable()) update_check_thread_.request_stop();
    if (update_thread_.joinable()) update_thread_.request_stop(); // `grab update` carries on by itself
    cancel_pending();
    // Running downloads stop where they are: file downloads keep their partial file and come
    // back paused on the next start (saved above as unfinished).
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (item->status == Status::running) item->stop.request_stop();
        }
    }
    for (auto& w : workers_) w.request_stop();
    wake_.notify_all();
    // A copy stopped above ends the copy-data piece it is in (sized to end within its connection's
    // timeout), then removes its temps and the empty folders it made over its connection: the time
    // for both (server_files::close_wait) before they are cut; another change, and any change when
    // grab restarts or the session ends (Windows gives up on a program that takes ~30 s), stops
    // between its requests and gets the cleanup's time only. What a copy cut here leaves is saved
    // with the leftovers (copy_undo_) for the next start's cleaner.
    const auto stopped_at = std::chrono::steady_clock::now();
    bool changing = false;
    for (;;) {
        bool running = false;
        std::vector<std::chrono::milliseconds> copies; // the connection timeouts of the copies running
        {
            std::scoped_lock lock(files_mutex_);
            for (const auto& t : files_tasks_) {
                if (!t->change || t->over) continue;
                running = true;
                if (t->copying) copies.push_back(t->timeout);
            }
        }
        if (!running) break;
        changing = true;
        const auto wait = server_files::close_wait(copies, resume_after_restart_ || ending_session_, files_close_wait);
        if (std::chrono::steady_clock::now() >= stopped_at + wait) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // A login, read or command waiting on a server ends now; whatever is still connecting fails
    // at once. Without this a login stuck in the handshake held the exit for io_timeout, twice.
    ssh::close_all_connections();
    // Then the jump hosts' logins (JUMPHOSTS.md 3.3), their threads joined here, never left to a
    // static destructor: their sockets are cut already, so they end at once.
    jump::stop_all();
    // What the changes left is saved as it is now: a copy that ended removed its records, one cut
    // above keeps them as leftovers (the saver's last save may come before its thread ends).
    if (changing) save_queue();
}

void App::save_state() const { report_save("the window's settings", save_gui_state(state_path_, state_), state_unsaved_); }

std::expected<void, std::string> App::save_state_said() const {
    auto saved = save_gui_state(state_path_, state_);
    report_save("the window's settings", saved, state_unsaved_);
    return saved;
}

void App::post_setting(SettingAnswer answer, Value value, const std::expected<void, std::string>& saved) const {
    Value message = Value::make_object();
    message.set("type", str(std::string(answer.type)));
    message.set(std::string(answer.key), std::move(value));
    if (!saved) message.set("error", str(saved.error()));
    post(message);
}

// The one-time notice after an import, once: a reloaded page doesn't get it again.
void App::post_import_banner() {
    if (import_banner_.empty()) return;
    Value v = Value::make_object();
    v.set("type", str("importBanner"));
    v.set("text", str(std::exchange(import_banner_, {})));
    post(v);
}

// A saved file that exists but can't be read: moved aside, so nothing this run saves replaces
// it, with a notice for the page once it's open (reviews G212, G213).
void App::set_aside(std::string_view what, const std::filesystem::path& p, const std::string& why,
                    std::string_view instead) {
    auto moved = util::move_aside(p, "bad");
    notices_.push_back(moved ? std::format("{} couldn't be read ({}), so {}; the old file is kept as {}.", what, why,
                                           instead, util::path_to_utf8(*moved))
                             : std::format("{} couldn't be read ({}), so {}.", what, why, instead));
}

// gui.json and queue.json are saved often: a failure shows once, until a save works again (G214).
void App::report_save(std::string_view what, const std::expected<void, std::string>& saved,
                      std::atomic<bool>& failing) const {
    if (saved) {
        failing = false;
        return;
    }
    if (failing.exchange(true)) return;
    Value v = Value::make_object();
    v.set("type", str("error"));
    v.set("message", str(std::format("Couldn't save {}: {}", what, saved.error())));
    post(v);
}

// ---- the status bar's activities ------------------------------------------------------------

namespace {

// 4925 -> "4,925"
std::string thousands(std::uint64_t n) {
    std::string digits = std::to_string(n);
    for (auto at = digits.size(); at > 3; at -= 3) digits.insert(at - 3, ",");
    return digits;
}

// "1 entry", "4,925 entries"
std::string count_of(std::uint64_t n, std::string_view one, std::string_view many) {
    return std::format("{} {}", thousands(n), n == 1 ? one : many);
}

} // namespace

App::Activity::Activity(App& app, std::string text, std::string timing, bool background)
    : app_(app), id_(app.next_activity_++), timing_(std::move(timing)), started_(std::chrono::steady_clock::now()),
      text_(std::move(text)) {
    Value v = Value::make_object();
    v.set("type", str("activity"));
    v.set("id", num(id_));
    v.set("text", str(text_));
    if (background) v.set("bg", Value::make_bool(true));
    if (!timing_.empty()) {
        std::lock_guard lock(app_.timings_mutex_);
        const auto it = app_.timings_.find(timing_);
        v.set("estimate", num(it != app_.timings_.end() ? it->second : activity::guess(timing_)));
    }
    app_.post(v);
    sent_ = started_;
}

App::Activity::~Activity() {
    Value v = Value::make_object();
    v.set("type", str("activity"));
    v.set("id", num(id_));
    v.set("end", Value::make_bool(true));
    app_.post(v);
    if (failed_ || timing_.empty()) return;
    const auto ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started_).count());
    int remembered = 0;
    {
        std::lock_guard lock(app_.timings_mutex_);
        const auto it = app_.timings_.find(timing_);
        remembered = activity::blend(it != app_.timings_.end() ? std::optional(it->second) : std::nullopt, ms);
        app_.timings_[timing_] = remembered;
    }
    app_.host_.defer([&app = app_, key = timing_, remembered] {
        app.state_.timings[key] = remembered;
        app.save_state();
    });
}

void App::Activity::text(std::string text) {
    std::lock_guard lock(mutex_);
    text_ = std::move(text);
    send(false);
}

void App::Activity::progress(std::uint64_t done, std::uint64_t total, std::string text) {
    std::lock_guard lock(mutex_);
    const bool first = !total_;
    done_ = done;
    total_ = total;
    if (!text.empty()) text_ = std::move(text);
    send(first); // the bar switches from the estimate to real numbers at once
}

void App::Activity::detail(std::string detail) {
    std::lock_guard lock(mutex_);
    detail_ = std::move(detail);
    send(true);
}

void App::Activity::timing(std::string key) {
    std::lock_guard lock(mutex_);
    timing_ = std::move(key);
    Value v = Value::make_object();
    v.set("type", str("activity"));
    v.set("id", num(id_));
    {
        std::lock_guard times(app_.timings_mutex_);
        const auto it = app_.timings_.find(timing_);
        v.set("estimate", num(it != app_.timings_.end() ? it->second : activity::guess(timing_)));
    }
    app_.post(v);
}

void App::Activity::send(bool force) {
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - sent_ < std::chrono::milliseconds(100)) return;
    sent_ = now;
    Value v = Value::make_object();
    v.set("type", str("activity"));
    v.set("id", num(id_));
    v.set("text", str(text_));
    if (!detail_.empty()) v.set("detail", str(detail_));
    if (done_ && total_ && *total_ > 0) {
        v.set("done", num(static_cast<double>(*done_)));
        v.set("total", num(static_cast<double>(*total_)));
    }
    app_.post(v);
}

// ---- previews ------------------------------------------------------------------------------

namespace {

// How long the viewer keeps its seat on a server after its last preview.
constexpr auto preview_seat_idle = std::chrono::seconds(60);
// Extra connections for a big image or PDF (ssh::ReadOptions::extra_from), on free seats only: a
// Storage Box connection gives 0.7-2.5 MiB/s, one of Main's reaches its link.
constexpr int preview_extra_box = 4;
constexpr int preview_extra_other = 2;

// Play's connections, for the whole film (decision 2, "burst all the time"): 8 on a Storage Box,
// whose connections give 0.7-2.5 MiB/s each, 2 elsewhere (one of Main's reaches its link, the
// other stays idle for a seek); fewer beside downloads from that server, as Play's High share
// allows. Its logins 8 at once on a Storage Box (box part 1: accepted, 0.7 s sooner than 4), the
// pool's 4 elsewhere (Main's fail2ban). Read-ahead in front of each of the player's requests. READs
// in flight per connection: 4 on a Storage Box (as fast there as 8, and half the wait behind them),
// 8 elsewhere (Main's link fills at 8); connections kept idle for a seek once the warm part is in.
constexpr int play_burst_box = 8;
constexpr int play_burst_other = 2;
constexpr int play_logins_box = 8;
constexpr std::uint64_t play_ahead_box = std::uint64_t{32} << 20;
constexpr std::uint64_t play_ahead_other = std::uint64_t{16} << 20;
constexpr int play_depth_box = 4;
constexpr int play_depth_other = 8;
constexpr int play_spares_box = 2;
constexpr int play_spares_other = 1;

} // namespace

void App::queue_preview(std::function<void()> job, bool first) {
    {
        std::scoped_lock lock(preview_mutex_);
        if (first) preview_queue_.push_front(std::move(job));
        else preview_queue_.push_back(std::move(job));
        while (preview_workers_.size() < 2) {
            preview_workers_.emplace_back([this](const std::stop_token& stop) { run_preview_jobs(stop); });
        }
    }
    preview_wake_.notify_all();
}

void App::run_preview_jobs(const std::stop_token& stop) {
    while (true) {
        std::function<void()> job;
        {
            std::unique_lock lock(preview_mutex_);
            if (!preview_wake_.wait(lock, stop, [this] { return !preview_queue_.empty(); })) return;
            if (stop.stop_requested()) return; // the window is closing: nothing more is taken (review G42)
            job = std::move(preview_queue_.front());
            preview_queue_.pop_front();
        }
        job();
    }
}

void App::preview_request(const std::string& url, std::function<void(WebResource)> reply) {
    auto request = preview::parse_url(url);
    if (!request) return reply(preview::failed(400, "not a preview"));
    const bool shown = !request->ahead;
    // Kept, or joining the fetch of the same file (review G50), or a new one: the one shown goes
    // first, neighbours fetched ahead wait their turn.
    if (auto job = preview_jobs_.ask(std::move(*request), std::move(reply))) {
        queue_preview([this, job] { run_preview(job); }, shown);
    }
}

void App::run_preview(const std::shared_ptr<preview::Previews::Job>& job) {
    if (!preview_jobs_.begin(job)) return;
    PreviewHold hold;
    const auto fetched = preview_answer(*job, hold);
    preview_jobs_.end(job, fetched);
    // After the answer: the connections go back to the pool (the extra ones' seats with them),
    // then the viewer's seat.
    hold.reader.reset();
    if (hold.seated) return_viewer_seat(job->server);
}

bool App::take_viewer_seat(const std::string& server, const preview::Previews::Job& job, const std::stop_token& stop) {
    std::unique_lock lock(preview_mutex_);
    ViewerSeat& seat = viewer_seats_[server];
    if (seat.id == 0) {
        seat.id = connections_.new_id();
        seat.idle_since = std::chrono::steady_clock::now();
    }
    connections_.join(server, seat.id, 4); // High; nothing when it has joined already
    // Counted for the whole wait, so release_viewer_seats leaves the seat's id alone meanwhile.
    ++seat.taking;
    const bool got = [&] {
        for (;;) {
            if (stop.stop_requested()) return false;
            if (seat.held > seat.in_use) return true; // the one it kept
            if (connections_.try_acquire(server, seat.id)) {
                ++seat.held;
                return true;
            }
            if (!preview_jobs_.ahead(job)) {
                // Shown now: it waits as a download does, and downloads above their share step aside.
                const int id = seat.id;
                lock.unlock();
                const bool acquired = connections_.acquire(server, id, stop, false);
                lock.lock();
                if (!acquired) return false;
                ++seat.held;
                return true;
            }
            // Fetched ahead: the kept seat once it's back, or one that comes free.
            preview_wake_.wait_for(lock, stop, std::chrono::milliseconds(250), [] { return false; });
        }
    }();
    --seat.taking;
    if (got) ++seat.in_use;
    return got;
}

void App::return_viewer_seat(const std::string& server) {
    {
        std::scoped_lock lock(preview_mutex_);
        auto& seat = viewer_seats_[server];
        seat.in_use = std::max(seat.in_use - 1, 0);
        // One is kept while the viewer is idle; any more go back now.
        if (const int keep = std::max(seat.in_use, 1); seat.held > keep) {
            connections_.release(server, seat.id, seat.held - keep);
            seat.held = keep;
        }
        seat.idle_since = std::chrono::steady_clock::now();
    }
    preview_wake_.notify_all();
}

void App::release_viewer_seats() {
    std::scoped_lock lock(preview_mutex_);
    const auto now = std::chrono::steady_clock::now();
    for (auto& [server, seat] : viewer_seats_) {
        if (seat.id == 0 || seat.in_use > 0 || seat.taking > 0) continue;
        if (now - seat.idle_since < preview_seat_idle) continue;
        if (seat.held > 0) connections_.release(server, seat.id, seat.held);
        connections_.leave(server, seat.id);
        seat.held = 0;
        seat.id = 0;
    }
}

void App::forget_server_previews(const std::string& server) {
    preview_jobs_.forget_server(server);
    pools_.forget_login_failure(server);
}

void App::forget_server(const std::string& server) {
    forget_server_previews(server);
    pools_.forget(server);
    limits_.drop(server);
    {
        std::lock_guard lock(mutex_);
        // What uploads left there: the name may now lead to another account or host, where
        // nothing is grab's to remove.
        std::erase_if(leftovers_, [&](const SavedLeftover& l) { return l.server == server; });
    }
    {
        std::lock_guard lock(browse_mutex_);
        std::erase_if(changed_folders_, [&](const auto& kv) { return kv.first.first == server; });
    }
    request_save();
    // "<step>:<server>"; a copy of the name, for the UI thread's turn below.
    const auto of_server = [server](const auto& kv) {
        const auto colon = kv.first.find(':');
        return colon != std::string::npos && std::string_view(kv.first).substr(colon + 1) == server;
    };
    {
        std::lock_guard lock(timings_mutex_);
        std::erase_if(timings_, of_server);
    }
    host_.defer([this, of_server] {
        if (std::erase_if(state_.timings, of_server) > 0) save_state();
    });
}

preview::Fetched App::preview_answer(const preview::Previews::Job& job, PreviewHold& hold) {
    auto fail = [](preview::Answer answer) {
        return preview::Fetched{.answer = std::move(answer), .stamp = {}, .keep = false};
    };
    const auto& remote = job.server;
    const auto& path = job.path;
    const auto stop = job.stop.get_token();
    const auto kind = preview::kind_of(path);
    if (preview::max_bytes(kind) == 0) return fail(preview::failed(415, "This kind of file has no preview."));
    auto ctx = engine::load_context(config_path_, remote);
    if (!ctx) return fail(preview::failed(500, ctx.error()));
    // Through grab's own connections (RCLONE-REPLACEMENT.md, phase 6): its pool, shared with the
    // downloads, Browse and verification, logs in once.
    auto target = engine::ssh_target(*ctx);
    if (!target) return fail(preview::failed(502, std::format("Can't preview from {}: {}", remote, target.error())));
    connections_.configure(remote, connection_budget(remote, *ctx));
    hold.pool = pools_.get(remote, *target, connections_.budget(remote));
    const auto name = remote_basename(path);
    Activity loading(*this, std::format("Opening {} on {}…", name, remote), std::string(), preview_jobs_.ahead(job));
    if (!take_viewer_seat(remote, job, stop)) return fail(preview::cancelled());
    hold.seated = true;
    int seat_id = 0;
    {
        std::scoped_lock lock(preview_mutex_);
        seat_id = viewer_seats_[remote].id;
    }

    ssh::ReadOptions o;
    o.stop = stop;
    // A big image or PDF also over free seats; text reads its first MiB only.
    o.extra = kind == preview::Kind::text ? 0
              : budget::is_storage_box(ctx->remote.host) ? preview_extra_box
                                                         : preview_extra_other;
    o.seat = [this, remote, seat_id] { return connections_.try_acquire(remote, seat_id); };
    o.seat_back = [this, remote, seat_id] { connections_.release(remote, seat_id); };
    o.yield = [this, remote, seat_id] { return connections_.yield_if_over_share(remote, seat_id); };
    // Never called once read() has returned, so `loading` may go first.
    o.progress = [&loading, &name](std::uint64_t done, std::uint64_t total) {
        loading.progress(done, total,
                         std::format("Loading {}: {} of {}", name, util::format_size(done), util::format_size(total)));
    };
    hold.reader.emplace(hold.pool, rclone_enc::raw_path(path), std::move(o));
    auto fetched = preview::fetch(*hold.reader, remote, path);
    if (fetched.answer.status != 200 && !stop.stop_requested()) loading.failed();
    return fetched;
}

void App::play(const Value& msg) {
    const std::string remote = msg.string_of("remote").value_or("");
    const std::string path = msg.string_of("path").value_or("");
    if (remote.empty() || path.empty()) return;
    {
        std::scoped_lock lock(play_mutex_);
        play_next_ = PlayJob{.remote = remote, .path = path};
        play_current_.request_stop(); // one still preparing gives way: no player opens for it
        if (!play_thread_.joinable()) {
            play_thread_ = std::jthread([this](const std::stop_token& stop) { run_plays(stop); });
        }
    }
    play_wake_.notify_all();
}

void App::run_plays(const std::stop_token& stop) {
    while (true) {
        PlayJob job;
        std::stop_source current;
        {
            std::unique_lock lock(play_mutex_);
            if (!play_wake_.wait(lock, stop, [this] { return play_next_.has_value(); })) return;
            job = std::move(*play_next_);
            play_next_.reset();
            play_current_ = current;
            play_job_ = job;
        }
        // The window closing stops it as well (review G42).
        const std::stop_callback closing(stop, [&current] { current.request_stop(); });
        run_play(job, current.get_token());
        std::scoped_lock lock(play_mutex_);
        play_job_.reset(); // its stream says from now on whether the player uses the file
    }
}

void App::run_play(const PlayJob& job, const std::stop_token& stop) {
    const auto& remote = job.remote;
    const auto name = remote_basename(job.path);
    Value v = Value::make_object();
    auto fail = [&](const std::string& message) {
        v.set("type", str("error"));
        v.set("message", str(message));
        post(v);
    };
    // Only videos and audio go to a player (review G127).
    if (const auto kind = preview::kind_of(name); kind != preview::Kind::video && kind != preview::Kind::audio) {
        return fail(std::format("Can't play {}: only videos and audio play.", name));
    }
    auto ctx = engine::load_context(config_path_, remote);
    if (!ctx) return fail(ctx.error());
    auto target = engine::ssh_target(*ctx);
    if (!target) return fail(std::format("Can't play {}: {}", name, target.error()));
    connections_.configure(remote, connection_budget(remote, *ctx));
    const bool box = budget::is_storage_box(ctx->remote.host);
    play::Server::File file{.server = remote,
                            .pool = pools_.get(remote, *target, connections_.budget(remote)),
                            .path = rclone_enc::raw_path(job.path),
                            .name = name,
                            .connections = box ? play_burst_box : play_burst_other,
                            .logins_at_once = box ? play_logins_box : 0,
                            .ahead = box ? play_ahead_box : play_ahead_other,
                            .depth = box ? play_depth_box : play_depth_other,
                            .spares = box ? play_spares_box : play_spares_other};
    std::string address;
    {
        // The player starts once the warm part is in (decision 3): the status bar shows it coming.
        Activity preparing(*this, std::format("Preparing {}…", name), "warm:" + remote);
        auto got = play_server_.play(
            std::move(file),
            [&preparing, &name](std::uint64_t done, std::uint64_t total) {
                preparing.progress(done, total, std::format("Preparing {}: {} of {}", name, util::format_size(done),
                                                            util::format_size(total)));
            },
            stop);
        if (!got) {
            preparing.failed(); // a stopped run's time isn't a warm part's
            if (stop.stop_requested()) return; // another Play, or the window closing
            return fail(std::format("Can't play {}: {}.", name, got.error()));
        }
        address = std::move(*got);
    }
    // Nothing stopped it meanwhile: only then the player (review G42).
    if (stop.stop_requested()) return;
    const auto dot = name.rfind('.');
    auto program = open_with_player(dot == std::string::npos ? "" : util::to_lower(name.substr(dot + 1)), address);
    if (!program) return fail(program.error());
    v.set("type", str("played"));
    v.set("name", str(name));
    v.set("program", str(*program));
    post(v);
}

void App::post(const Value& message) const { host_.post(json::stringify(message)); }

TrayStatus App::tray_status() const {
    TrayStatus s;
    s.change = running_change();
    std::lock_guard lock(mutex_);
    for (const auto& i : items_) {
        // A failure to be tried again by itself (3.20): grab doesn't leave the tray meanwhile.
        if (i->status == Status::failed && auto_retry_.waiting(i->id)) ++s.retrying;
        // When done's Move waiting for its turn or moving.
        if (after_done::busy(i->after_run.stage)) ++s.moving;
        // A download whose When done isn't planned yet after its end counts as running: no idle queue
        // shows between a download's end and its Move.
        if (i->status == Status::running || i->ending) ++s.running;
        else if (i->status == Status::queued) ++s.queued;
        else if (i->status == Status::paused) ++s.paused;
        else continue;
        s.bytes += i->bytes;
        s.total += std::max(i->total, i->bytes);
    }
    return s;
}

// ---- messages -----------------------------------------------------------------------------

void App::on_message(const std::string& text, std::vector<std::filesystem::path> paths) {
    auto msg = json::parse(text);
    if (!msg || msg->kind != Value::Kind::object) return;
    const std::string type = msg->string_of("type").value_or("");

    if (type == "init") {
        // A page load: it asks again for the files of the folders it shows, and gets the total
        // speed at the next flush.
        page_ready_ = true;
        watches_.clear();
        totals_posted_.reset();
        {
            // Quick access as the file has it now: another grab's `grab server remove` or add may
            // have changed it since.
            std::scoped_lock lock(pins_mutex_);
            if (auto said = reload_pins(); !said.empty()) notices_.push_back(std::move(said));
        }
        {
            // The save-to rules too, for the same reason.
            std::scoped_lock lock(saveto_mutex_);
            if (auto said = reload_saveto(); !said.empty()) notices_.push_back(std::move(said));
        }
        send_init();
        post_update(); // the page may have been reloaded
        maybe_check_updates();
        post_import_banner();
        if (!notices_.empty()) {
            Value v = Value::make_object();
            v.set("type", str("error"));
            v.set("message", str(util::join(std::exchange(notices_, {}), " ")));
            post(v);
        }
    } else if (type == "updateCheckNow") {
        start_update_check(true);
    } else if (type == "setUpdateCheck") {
        // Settings → Updates, answered with "updateCheck" (SETTINGS.md 3.11).
        state_.update_check = bool_of(*msg, "on");
        post_setting({.type = "updateCheck", .key = "on"}, Value::make_bool(state_.update_check), save_state_said());
    } else if (type == "updateStart") {
        start_update();
    } else if (type == "updateRestart") {
        restart_for_update();
    } else if (type == "updateDismiss") {
        dismiss_update();
    } else if (type == "openReleasePage") {
        open_release_page();
    } else if (type == "prefs") {
        if (auto remote = msg->string_of("remote")) state_.last_remote = *remote;
        // The results' sort: null for the default order; an invalid one changes nothing.
        if (const Value* sort = msg->find("sort")) {
            if (sort->kind == Value::Kind::null) state_.sort.reset();
            else if (auto order = sort_from_json(*sort)) state_.sort = std::move(order);
        }
        // The split between the list and Downloads, as the panel's share: null for the default;
        // anything else that isn't a number changes nothing.
        if (const Value* split = msg->find("split")) {
            if (split->kind == Value::Kind::null) state_.split.reset();
            else if (auto share = split_from_json(*split)) state_.split = share;
        }
        // The Downloads table's sort and column widths, as a whole.
        if (const Value* view = msg->find("downloads")) state_.downloads = downloads_view_from_json(*view);
        save_state();
    } else if (type == "search") {
        start_search(*msg);
    } else if (type == "previewCancel") {
        // The viewer moved or closed: {keep: [the preview URLs it still wants]}.
        std::set<std::string> keep;
        if (const Value* urls = msg->find("keep"); urls != nullptr && urls->kind == Value::Kind::array) {
            for (const Value& url : urls->items) {
                if (url.kind != Value::Kind::string) continue;
                if (auto at = preview::parse_url(url.str)) keep.insert(preview::key_of(at->server, at->path));
            }
        }
        preview_jobs_.cancel(keep); // they stop at their next READs (review G50)
        preview_wake_.notify_all(); // one waiting for a seat
    } else if (type == "play") {
        play(*msg);
    } else if (type == "browse") {
        // live: Refresh or F5; fresh: Settings → Interface lists each folder from the server.
        const Listing listing = bool_of(*msg, "live") ? Listing::live : bool_of(*msg, "fresh") ? Listing::fresh : Listing::newest;
        // The click asks for one more login where one was refused (ADD-SERVER.md 5.9), here once for
        // everything F5 asks of the server (this listing and its account check).
        if (listing == Listing::live) pools_.try_again(msg->string_of("remote").value_or(""));
        run_browse(int_of(*msg, "id"), msg->string_of("remote").value_or(""), msg->string_of("path").value_or(""),
                   bool_of(*msg, "top"), listing, false, bool_of(*msg, "typed"), bool_of(*msg, "pin"));
    } else if (type == "suggest") {
        suggest(msg->string_of("remote").value_or(""), msg->string_of("path").value_or(""));
    } else if (type == "refreshLists") {
        const std::string remote = msg->string_of("remote").value_or("");
        if (remote == "*") {
            // Not one used only as a jump host: nothing is listed there (JUMPHOSTS.md decision 5).
            if (auto cfg = load_grab_config(config_path_)) {
                // As F5: one more login where one was refused. Every server's first, as two may share a
                // jump host, whose one login then decides for both.
                for (const auto* r : cfg->listed()) pools_.try_again(r->name);
                for (const auto* r : cfg->listed()) start_refresh(r->name, true);
            }
        } else if (!remote.empty()) {
            pools_.try_again(remote);
            start_refresh(remote, true);
        }
    } else if (type == "cancelSearch") {
        if (search_thread_.joinable()) search_thread_.request_stop();
    } else if (type == "pickFolder") {
        // Not from inside WebView2's event handler: the dialog runs its own message loop.
        std::wstring current = util::to_wide(msg->string_of("current").value_or(""));
        std::string purpose = msg->string_of("purpose").value_or("dest");
        std::string folder = msg->string_of("folder").value_or(""); // a save-to rule's server folder, for the title
        host_.defer([this, current = std::move(current), purpose = std::move(purpose), folder = std::move(folder)] {
            pick_folder(current, purpose, folder);
        });
    } else if (type == "enqueue") {
        enqueue(*msg);
    } else if (type == "uploadPick") {
        // Not from inside WebView2's event handler: the dialog runs its own message loop.
        std::string server = msg->string_of("server").value_or("");
        std::string dir = msg->string_of("dir").value_or("");
        const bool folders = bool_of(*msg, "folders");
        const int token = int_of(*msg, "token");
        if (server.empty() || token <= 0) return;
        host_.defer([this, server = std::move(server), dir = std::move(dir), folders, token] {
            pick_upload(server, dir, folders, token);
        });
    } else if (type == "uploadDrop") {
        // Files and folders dropped on Browse: their paths come from WebView2 beside the message,
        // the page names only the server folder and whether a URL came with them.
        const std::string server = msg->string_of("server").value_or("");
        const int token = int_of(*msg, "token");
        if (server.empty() || token <= 0) return;
        drop_upload(token, server, msg->string_of("dir").value_or(""), bool_of(*msg, "url"), std::move(paths));
    } else if (type == "uploadCheckCancel") {
        cancel_check(int_of(*msg, "token"));
    } else if (type == "uploadStart") {
        // The files already there: Skip for all unless said (UPLOADS.md decision 3); Ask only when
        // the dialog had none to show.
        upload::Answer answer;
        answer.all = upload::parse_existing(msg->string_of("choice").value_or("")).value_or(upload::Existing::skip);
        answer.own = own_choices(*msg);
        start_upload(int_of(*msg, "token"), answer, bool_of(*msg, "always"));
    } else if (type == "setUploadExisting") {
        if (const auto choice = upload::parse_existing(msg->string_of("choice").value_or(""))) set_upload_existing(*choice);
    } else if (type == "cancelItem") {
        cancel_items(int_of(*msg, "id", -1));
    } else if (type == "pauseItem") {
        pause_items(int_of(*msg, "id", -1));
    } else if (type == "resumeItem") {
        resume_items(int_of(*msg, "id", -1));
    } else if (type == "resolveExisting") {
        resolve_existing(int_of(*msg, "id", -1), *msg);
    } else if (type == "setAfter") {
        // A row's When done, or several rows' at once (AFTER-DOWNLOAD.md 9: decision 5): {ids, what, value}.
        set_after(*msg);
    } else if (type == "whenDone") {
        // The queue's end (AFTER-DOWNLOAD.md 3.14): {action}, answered with "whenDone".
        if (const auto a = queue_end::parse(msg->string_of("action").value_or(""))) choose_when_done(*a);
        else post_when_done("not a choice grab knows", false);
    } else if (type == "whenDoneLook") {
        // The page's menu opening (3.13: looked at when the menu opens): who else is signed in, asked
        // again, as power_offers(true) does for the tray's menu; answered with "whenDone" (the page
        // builds its open menu again when that changed what it offers).
        caps_.others = power::others_signed_in();
        post_when_done({}, false);
    } else if (type == "whenDoneNow") {
        when_done_now();
    } else if (type == "whenDoneCancel") {
        cancel_when_done();
    } else if (type == "cancelAll") {
        cancel_items(0);
    } else if (type == "pauseAll") {
        pause_items(0);
    } else if (type == "resumeAll") {
        resume_items(0);
    } else if (type == "watchFiles") {
        watch_files(int_of(*msg, "id", -1));
    } else if (type == "unwatchFiles") {
        watches_.erase(int_of(*msg, "id", -1));
    } else if (type == "fileAction") {
        file_action(*msg);
    } else if (type == "setFilePriority") {
        set_file_priority(*msg);
    } else if (type == "showFile") {
        const int id = int_of(*msg, "id", -1);
        const int gen = int_of(*msg, "gen", -1);
        const int index = int_of(*msg, "index", -1);
        if (index >= 0) host_.defer([this, id, gen, index] { show_file(id, gen, static_cast<std::size_t>(index)); });
    } else if (type == "openFile") {
        // Not from inside WebView2's event handler: Windows' own dialogs (Open with) run their
        // own message loop.
        const int id = int_of(*msg, "id", -1);
        const int gen = int_of(*msg, "gen", -1);
        const int index = int_of(*msg, "index", -1);
        const bool run = bool_of(*msg, "run");
        host_.defer([this, id, gen, index, run] {
            open_finished(id, gen, index >= 0 ? std::optional<std::size_t>(index) : std::nullopt, run);
        });
    } else if (type == "openDir") {
        const int id = int_of(*msg, "id", -1);
        host_.defer([this, id] { open_dir(id); });
    } else if (type == "setExpanded") {
        // The user's ▸/▾ on a folder, kept in queue.json.
        const int id = int_of(*msg, "id", -1);
        const bool open = bool_of(*msg, "open");
        {
            std::lock_guard lock(mutex_);
            for (auto& item : items_) {
                if (item->id == id) item->expanded = open;
            }
        }
        request_save();
        dirty_ = true;
    } else if (type == "moveItem") {
        move_item(int_of(*msg, "id", -1), int_of(*msg, "before", 0));
    } else if (type == "setPriority") {
        set_priority(int_of(*msg, "id", -1), weight_of(msg->string_of("priority").value_or("normal")));
    } else if (type == "setLimit") {
        // {dir: 'down' | 'up', on, mibps, token}: one of the two limits.
        const auto dir = msg->string_of("dir") == "up" ? schedule::Dir::up : schedule::Dir::down;
        const Value* mibps = msg->find("mibps");
        set_limit(dir, bool_of(*msg, "on"),
                  mibps != nullptr && mibps->kind == Value::Kind::number ? mibps->number
                  : dir == schedule::Dir::up                            ? state_.upload_limit_mibps
                                                                         : state_.limit_mibps,
                  int_of(*msg, "token"));
    } else if (type == "setRecent") {
        if (const Value* items = msg->find("items")) save_recent(recent_path_, *items);
    } else if (type == "setVerify") {
        // Settings → Transfers → Checksums, answered with "verify".
        state_.verify_downloads = bool_of(*msg, "on");
        verify_downloads_ = state_.verify_downloads;
        post_setting({.type = "verify", .key = "on"}, Value::make_bool(state_.verify_downloads), save_state_said());
    } else if (type == "setTheme") {
        // Settings → Interface → Appearance: {mode: 'auto' | 'light' | 'dark'}, applied at once (the
        // page's colours and the title bar) and said back; anything else changes nothing.
        const std::string mode = msg->string_of("mode").value_or("");
        if (!is_theme(mode)) return;
        std::expected<void, std::string> saved;
        if (mode != state_.theme) {
            state_.theme = mode;
            saved = save_state_said();
            if (host_.theme_changed) host_.theme_changed();
        }
        post_setting({.type = "theme", .key = "mode"}, str(state_.theme), saved);
    } else if (type == "setSchedule") {
        if (const Value* rules = msg->find("rules")) set_schedule(*rules);
    } else if (type == "setParallel") {
        set_parallel(int_of(*msg, "value", state_.parallel));
    } else if (type == "retryItem") {
        std::vector<int> ids; // {id}, or {ids}: several rows at once
        if (const Value* list = msg->find("ids"); list != nullptr && list->kind == Value::Kind::array) {
            for (const Value& v : list->items) {
                if (v.kind == Value::Kind::number) ids.push_back(static_cast<int>(v.number));
            }
        } else {
            ids.push_back(int_of(*msg, "id"));
        }
        retry_items(ids);
    } else if (type == "stopRetry") {
        stop_auto_retry(int_of(*msg, "id"));
    } else if (type == "setSetting") {
        set_setting(*msg);
    } else if (type == "clearFinished") {
        clear_finished();
    } else if (type == "openFolder") {
        // A download's folder ({id}), Settings → Logging's and About's log folder ({which: 'log'}),
        // or About's settings folder ({which: 'settings'}); no other folder has a name.
        if (const auto which = msg->string_of("which"); which == "log") {
            host_.defer([this] { open_log_folder(); });
        } else if (which == "settings") {
            host_.defer([this] { open_settings_folder(); });
        } else if (!which) {
            const int id = int_of(*msg, "id");
            host_.defer([this, id] { open_item_folder(id); });
        }
    } else if (type == "pickSaveFile") {
        // Settings → Logging's Choose…: a Save As dialog, not from inside WebView2's handler.
        std::filesystem::path current = util::path_from_utf8(msg->string_of("current").value_or(""));
        host_.defer([this, current = std::move(current)] { pick_log_file(current); });
    } else if (type == "clearLogs") {
        clear_logs();
    } else if (type == "pickFile") {
        std::wstring current = util::to_wide(msg->string_of("current").value_or(""));
        host_.defer([this, current = std::move(current)] { pick_file(current); });
    } else if (type == "copyText") {
        // A clipboard another program holds: nobody to tell, the page's Copy says nothing either way.
        (void)copy_text(msg->string_of("text").value_or(""));
    } else if (type == "openLink") {
        // The browser is started once this handler has returned, as Explorer is for a folder.
        host_.defer([this, which = msg->string_of("which").value_or("")] { open_link(which); });
    } else if (type == "licence") {
        post_licence(msg->string_of("which").value_or(""));
    } else if (type == "copyVersionInfo") {
        copy_version_info();
    } else if (type == "openConfig") {
        open_config();
    } else if (type == "servers") {
        settings_task([this](std::stop_token) {
            if (auto env = load_env()) post_servers(*env);
            else settings_error(env.error());
        });
    } else if (type == "serverSave") {
        save_server(*msg);
    } else if (type == "serverConfirm") {
        std::optional<Pending> pending;
        {
            std::lock_guard lock(settings_mutex_);
            pending.swap(pending_);
        }
        if (!pending || !bool_of(*msg, "trust")) return; // not trusted: the secret is wiped here
        settings_task([this, p = std::make_shared<Pending>(std::move(*pending))](std::stop_token stop) {
            apply_pending(std::move(*p), stop);
        });
    } else if (type == "serverCancel") {
        cancel_pending();
    } else if (type == "serverTrust" || type == "serverHostKey") {
        // The same reading: Trust… is on a card with no key pinned, Host key… on one with a key.
        settings_task([this, name = msg->string_of("name").value_or("")](std::stop_token stop) { read_host_key(name, stop); });
    } else if (type == "serverTest") {
        const std::string name = msg->string_of("name").value_or("");
        settings_task([this, name = std::string(name)](std::stop_token stop) { (void)test_server(name, stop); });
    } else if (type == "serverForgetLimit") {
        settings_task([this, name = std::make_shared<const std::string>(msg->string_of("name").value_or(""))](std::stop_token) {
            forget_limit(*name);
        });
    } else if (type.starts_with("files")) {
        files_message(type, *msg);
    } else if (type.starts_with("pins")) {
        pins_message(type, *msg);
    } else if (type.starts_with("saveTo")) {
        saveto_message(type, *msg);
    } else if (type == "serverRemove" || type == "serverDefault") {
        const bool remove = type == "serverRemove";
        const std::string name = msg->string_of("name").value_or("");
        settings_task([this, remove, name](std::stop_token) {
            auto env = load_env();
            if (!env) return settings_error(env.error());
            if (remove) {
                auto note = server_ops::remove_server(*env, name);
                if (!note) return settings_error(note.error());
                if (!note->empty()) settings_error(*note);
                forget_server(name);
                // Its Save to went from gui.json (SAVETO.md 3.10); the window writes the file whole
                // from state_, so its copy goes too. Only for a Remove: an Edit to another login
                // (forget_server above runs for it as well) keeps Save to. Before servers_changed's
                // init, on the UI thread, whose state_ it is; that init tells the page to drop its own.
                host_.defer([this, name = std::string(name)] { drop_destination(name); });
            } else if (auto done = server_ops::set_default(*env, name); !done) {
                return settings_error(done.error());
            }
            servers_changed();
        });
    }
}

// ---- Quick access: the pinned folders (PINS.md, chunk 1) ------------------------------------

namespace {

// The pins as the page takes them (init.pins, "pins"): {server: [{path, name?}]}, of the servers the
// window lists only (GrabConfig::listed: not one used only as a jump host, whose pins stay in the
// file), in grab.conf's order; none while grab.conf can't be read.
Value pins_json(const pins::Pins& all, const std::expected<GrabConfig, std::string>& cfg) {
    Value out = Value::make_object();
    if (!cfg) return out;
    for (const auto* r : cfg->listed()) {
        const auto it = all.find(r->name);
        if (it == all.end() || out.find(r->name) != nullptr) continue;
        Value list = Value::make_array();
        for (const pins::Pin& p : it->second) {
            Value e = Value::make_object();
            e.set("path", str(p.path));
            if (!p.name.empty()) e.set("name", str(p.name));
            list.push(std::move(e));
        }
        out.set(r->name, std::move(list));
    }
    return out;
}

// What a pins file that couldn't be read says: moved aside (`aside`), or left where it is.
std::string pins_unread(const std::string& why, const std::filesystem::path& aside) {
    if (aside.empty()) {
        return std::format("Quick access couldn't be read ({}); its file is left as it is, and no pin can be changed "
                           "until it can be read.",
                           why);
    }
    return std::format("Quick access couldn't be read ({}), so it starts empty; the old file is kept as {}.", why,
                       util::path_to_utf8(aside));
}

} // namespace

void App::pins_message(const std::string& type, const Value& msg) {
    const std::string server = msg.string_of("server").value_or("");
    const std::string path = msg.string_of("path").value_or("");
    const std::string name = msg.string_of("name").value_or("");
    if (server.empty()) return;
    // The login folder's real path, once Browse asked it this session: one folder however spelled.
    std::string home;
    {
        std::scoped_lock lock(files_mutex_);
        if (const auto it = accounts_.find(server); it != accounts_.end()) home = it->second.home;
    }
    // Each change runs within change_pins below, so it takes these by reference.
    std::optional<std::size_t> at;
    std::ptrdiff_t index = 0;
    std::function<std::expected<bool, std::string>(pins::Pins&)> edit;
    if (type == "pinsAdd") {
        if (const Value* a = msg.find("at"); a != nullptr && a->kind == Value::Kind::number && a->number >= 0) {
            at = static_cast<std::size_t>(std::min(a->number, static_cast<double>(pins::max_per_server)));
        }
        edit = [&](pins::Pins& p) { return pins::add(p, server, path, name, at, home).transform([] { return true; }); };
    } else if (type == "pinsRemove") {
        edit = [&](pins::Pins& p) -> std::expected<bool, std::string> { return pins::remove(p, server, path, home); };
    } else if (type == "pinsRename") {
        edit = [&](pins::Pins& p) { return pins::rename(p, server, path, name, home); };
    } else if (type == "pinsMove") {
        const Value* to = msg.find("to");
        if (to == nullptr || to->kind != Value::Kind::number) return;
        index = static_cast<std::ptrdiff_t>(std::clamp(to->number, -1.0, static_cast<double>(pins::max_per_server)));
        edit = [&](pins::Pins& p) -> std::expected<bool, std::string> { return pins::move(p, server, path, index, home); };
    } else if (type == "pinsClear") {
        // Unpin all on the server: every pin of it in this one change, one write under the lock.
        edit = [&](pins::Pins& p) -> std::expected<bool, std::string> { return pins::forget_server(p, server); };
    } else {
        return;
    }
    // Only a server of grab.conf's (the UI thread's read, without the import).
    if (const auto cfg = load_grab_config(config_path_); !cfg || !std::ranges::contains(cfg->remotes, server, &RemoteSettings::name)) {
        std::scoped_lock lock(pins_mutex_);
        return post_pins(pins_, std::format("{} isn't one of your servers any more.", server));
    }
    change_pins(edit);
}

void App::change_pins(const std::function<std::expected<bool, std::string>(pins::Pins&)>& edit) {
    std::scoped_lock lock(pins_mutex_);
    auto done = pins::update(pins_path_, edit);
    took_pins(done);
    post_pins(pins_, done.error);
}

void App::carry_pins(const std::function<bool(pins::Pins&)>& edit) {
    std::scoped_lock lock(pins_mutex_);
    // None of the window's pins is there: nothing to read or write (only this window adds pins).
    if (pins::Pins mine = pins_; !edit(mine)) return;
    auto done = pins::update(pins_path_, [&](pins::Pins& p) -> std::expected<bool, std::string> { return edit(p); });
    const pins::Pins before = pins_;
    took_pins(done);
    // Also when this change was nobody's but the file had changed (a Remove or Add by `grab server`,
    // a file moved aside): the page shows what the file has.
    if (done.changed || !done.error.empty() || pins_ != before) post_pins(pins_, done.error);
}

std::string App::reload_pins() {
    auto loaded = pins::load(pins_path_);
    // Left where it is (it couldn't be read at all): what was shown stays.
    if (!loaded.damaged.empty() && loaded.aside.empty()) return pins_unread(loaded.damaged, loaded.aside);
    pins_ = std::move(loaded.pins);
    return loaded.damaged.empty() ? std::string{} : pins_unread(loaded.damaged, loaded.aside);
}

void App::took_pins(pins::Updated& done) {
    if (!done.aside.empty()) tell(pins_unread(done.damaged, done.aside));
    if (!done.unread) pins_ = std::move(done.pins);
}

void App::tell(std::string text) {
    host_.defer([this, text = std::move(text)] {
        notices_.push_back(text);
        if (!page_ready_) return; // its init tells them
        Value v = Value::make_object();
        v.set("type", str("error"));
        v.set("message", str(util::join(std::exchange(notices_, {}), " ")));
        post(v);
    });
}

void App::post_pins(const pins::Pins& all, const std::string& error) const {
    Value v = Value::make_object();
    v.set("type", str("pins"));
    v.set("pins", pins_json(all, load_grab_config(config_path_)));
    if (!error.empty()) v.set("error", str(error));
    post(v);
}

// ---- Save-to rules (SAVETO.md, chunk 1a) --------------------------------------------------------

namespace {

// What a rules file that couldn't be read says: moved aside (`aside`), or left where it is.
std::string saveto_unread(const std::string& why, const std::filesystem::path& aside) {
    if (aside.empty()) {
        return std::format("The save-to rules couldn't be read ({}); their file is left as it is, and no rule can be "
                           "changed until it can be read.",
                           why);
    }
    return std::format("The save-to rules couldn't be read ({}), so they start empty; the old file is kept as {}.", why,
                       util::path_to_utf8(aside));
}

} // namespace

void App::saveto_message(const std::string& type, const Value& msg) {
    const std::string server = msg.string_of("server").value_or("");
    // Settings' Add types the folder: read as Browse's address bar reads it ("~/x" is x).
    const std::string folder = bool_of(msg, "typed") ? browse::address_path(msg.string_of("folder").value_or(""))
                                                     : msg.string_of("folder").value_or("");
    const std::string to = msg.string_of("to").value_or("");
    if (server.empty()) return;
    const bool adding = type == "saveToAdd";
    if (!adding && type != "saveToChange" && type != "saveToRemove") return;
    // The login folder's real path, once Browse asked it this session: one folder however spelled.
    std::string home;
    {
        std::scoped_lock lock(files_mutex_);
        if (const auto it = accounts_.find(server); it != accounts_.end()) home = it->second.home;
    }
    // Only a server the window lists (the UI thread's read of grab.conf, without the import): not
    // one used only as a jump host, from which nothing downloads. A refusal names the value it is
    // about (`field`: "server", "folder" or "to"), which Settings' Add says beside its box.
    const auto refuse = [&](const std::string& why, const std::string& field) {
        std::scoped_lock lock(saveto_mutex_);
        post_saveto(why, field);
    };
    const auto cfg = load_grab_config(config_path_);
    const auto listed = cfg ? cfg->listed() : std::vector<const RemoteSettings*>{};
    if (!std::ranges::any_of(listed, [&](const RemoteSettings* r) { return r->name == server; })) {
        return refuse(std::format("{} isn't one of your servers any more.", server), "server");
    }
    std::string target;
    if (type != "saveToRemove") {
        // The folder first (the whole server is Save to's), then the target, which asks the disk
        // whether it is a file: outside the lock.
        if (adding) {
            std::string kept;
            {
                std::scoped_lock lock(saveto_mutex_);
                const auto left = saveto_left_.find(server);
                kept = saveto::home_to_add(saveto_, server, home, left == saveto_left_.end() ? nullptr : &left->second);
            }
            if (auto why = saveto::bad_folder(folder, kept)) return refuse(*why, "folder");
        }
        auto checked = saveto::check_target(to);
        if (!checked) return refuse(checked.error(), "to");
        target = std::move(*checked);
    }
    // Each change runs within change_saveto below, so it takes these by reference; an edit refused
    // names its value in `field`, which change_saveto reads once it ran.
    std::function<std::expected<bool, std::string>(saveto::Rules&)> edit;
    std::string field;
    if (adding) {
        edit = [&](saveto::Rules& r) -> std::expected<bool, std::string> {
            // The login folder Browse knows, else the file's, else the one the server's last rule
            // removed here had (an Undo makes it again as it was).
            const auto left = saveto_left_.find(server);
            const std::string h = saveto::home_to_add(r, server, home, left == saveto_left_.end() ? nullptr : &left->second);
            auto added = saveto::add(r, server, folder, target, h);
            if (added) return true;
            // The folder's (it has a rule, or turned out to be the whole server), else the server's
            // list is full.
            const auto it = r.find(server);
            const bool full = it != r.end() && it->second.rules.size() >= saveto::max_per_server &&
                              !saveto::find(r, server, folder, h);
            field = full ? "server" : "folder";
            return util::fail(std::move(added.error()));
        };
    } else if (type == "saveToChange") {
        edit = [&](saveto::Rules& r) {
            auto changed = saveto::change(r, server, folder, target, home);
            if (!changed) field = "to";
            return changed;
        };
    } else {
        edit = [&](saveto::Rules& r) -> std::expected<bool, std::string> {
            const saveto::Rules before = r;
            if (!saveto::remove(r, server, folder, home)) return false;
            // The server's last: its login folder kept here for an Undo (saveto_mutex_ is held).
            if (auto left = saveto::home_left(before, r, server); !left.empty()) saveto_left_.insert_or_assign(server, std::move(left));
            return true;
        };
    }
    change_saveto(edit, field);
}

void App::change_saveto(const std::function<std::expected<bool, std::string>(saveto::Rules&)>& edit,
                        const std::string& field) {
    std::scoped_lock lock(saveto_mutex_);
    auto done = saveto::update(saveto_path_, edit);
    took_saveto(done);
    post_saveto(done.error, field);
}

void App::carry_saveto(const std::function<bool(saveto::Rules&)>& edit) {
    std::scoped_lock lock(saveto_mutex_);
    // None of the window's rules is touched: nothing to read or write (only this window adds rules).
    if (saveto::Rules mine = saveto_; !edit(mine)) return;
    auto done = saveto::update(saveto_path_, [&](saveto::Rules& r) -> std::expected<bool, std::string> { return edit(r); });
    const saveto::Rules before = saveto_;
    took_saveto(done);
    // Also when this change was nobody's but the file had changed (a Remove or Add by `grab server`,
    // a file moved aside): the page shows what the file has.
    if (done.changed || !done.error.empty() || saveto_ != before) post_saveto(done.error);
}

std::string App::reload_saveto() {
    auto loaded = saveto::load(saveto_path_);
    // Left where it is (it couldn't be read at all): what was shown stays.
    if (!loaded.damaged.empty() && loaded.aside.empty()) return saveto_unread(loaded.damaged, loaded.aside);
    saveto_ = std::move(loaded.rules);
    return loaded.damaged.empty() ? std::string{} : saveto_unread(loaded.damaged, loaded.aside);
}

void App::took_saveto(saveto::Updated& done) {
    if (!done.aside.empty()) tell(saveto_unread(done.damaged, done.aside));
    if (!done.unread) saveto_ = std::move(done.rules);
}

Value App::saveto_json() const {
    Value servers = Value::make_object();
    const auto cfg = load_grab_config(config_path_);
    if (cfg) {
        for (const auto* r : cfg->listed()) {
            const auto it = saveto_.find(r->name);
            if (it == saveto_.end() || it->second.rules.empty() || servers.find(r->name) != nullptr) continue;
            std::string home;
            {
                std::scoped_lock lock(files_mutex_);
                if (const auto a = accounts_.find(r->name); a != accounts_.end()) home = a->second.home;
            }
            Value list = Value::make_array();
            for (const saveto::Rule& rule : it->second.rules) {
                Value e = Value::make_object();
                e.set("folder", str(rule.folder));
                e.set("to", str(rule.to));
                list.push(std::move(e));
            }
            Value entry = Value::make_object();
            entry.set("home", str(saveto::home_of(saveto_, r->name, home)));
            entry.set("rules", std::move(list));
            servers.set(r->name, std::move(entry));
        }
    }
    Value out = Value::make_object();
    out.set("servers", std::move(servers));
    return out;
}

void App::post_saveto(const std::string& error, const std::string& field) const {
    Value v = saveto_json();
    v.set("type", str("saveTo"));
    if (!error.empty()) v.set("error", str(error));
    if (!error.empty() && !field.empty()) v.set("field", str(field));
    post(v);
}

void App::drop_destination(const std::string& name) {
    if (state_.destinations.erase(name) > 0) save_state();
    if (std::ranges::find(destinations_gone_, name) == destinations_gone_.end()) destinations_gone_.push_back(name);
}

void App::send_init() {
    Value init = Value::make_object();
    init.set("type", str("init"));
    init.set("version", str(GRAB_VERSION));
    init.set("updateCheck", Value::make_bool(state_.update_check));
    init.set("verifyDownloads", Value::make_bool(state_.verify_downloads));
    // The queue's end (AFTER-DOWNLOAD.md 3.14, 3.16): keep-awake, the choices this PC offers, and the
    // choice now as the whenDone message has it (Do nothing at every start; a page reloaded during a
    // countdown gets the countdown here too).
    init.set("keepAwake", Value::make_bool(state_.keep_awake));
    init.set("queueEndCountdown", num(static_cast<double>(state_.queue_end_countdown.count())));
    init.set("power", power_json());
    init.set("whenDone", when_done_json({}));
    init.set("uploadExisting", str(std::string(upload::name(upload_existing_.load()))));
    init.set("theme", str(state_.theme));
    // Settings → Interface (SETTINGS.md 3.6): the folders' setting, the formats, and Windows' date
    // patterns for "Like Windows" (again in "locale" when Windows says they changed).
    init.set("browseLive", Value::make_bool(state_.browse_live));
    init.set("dateFormat", str(state_.date_format));
    init.set("sizeFormat", str(state_.size_format));
    init.set("locale", regional::to_json(regional::user_patterns()));
    init.set("configPath", str(util::path_to_utf8(config_path_)));
    // Settings → Updates' "Last checked" line (again in "updateStatus" after each check) and what
    // About shows of this build (SETTINGS.md 3.8, 3.10).
    init.set("updates", update_status_json());
    init.set("about", about_json());
    // Settings → Connection: what grab offers over SSH, from the very lists its logins set
    // (ssh.hpp), so the page can't say other than the code does (decision 3).
    {
        Value ssh = Value::make_object();
        auto list = [](std::string_view csv) {
            Value out = Value::make_array();
            for (const auto& name : util::split(csv, ',')) out.push(str(name));
            return out;
        };
        ssh.set("kex", list(ssh::kex_algorithms));
        ssh.set("ciphers", list(ssh::cipher_algorithms));
        ssh.set("macs", list(ssh::mac_algorithms));
        Value keys = Value::make_array();
        for (const auto k : ssh::scan_algorithms) keys.push(str(std::string(k)));
        ssh.set("hostKeys", std::move(keys));
        init.set("ssh", std::move(ssh));
    }
    init.set("recent", load_recent(recent_path_));

    Value remotes = Value::make_array();
    std::string selected;
    // No grab.conf yet is a first run, not an error: Settings creates it with the first server.
    std::error_code ec;
    auto cfg = std::filesystem::exists(config_path_, ec) ? load_grab_config(config_path_)
                                                          : std::expected<GrabConfig, std::string>(GrabConfig{});
    init.set("connection", connection_json(cfg ? cfg->defaults : GrabDefaults{}));
    if (!cfg) {
        init.set("configError", str(cfg.error()));
    } else {
        // Not one used only as a jump host (JUMPHOSTS.md decision 5): the picker, Browse and All
        // servers never show it, nor start on it.
        for (const auto* r : cfg->listed()) {
            Value entry = Value::make_object();
            entry.set("name", str(r->name));
            // Without the import, which the settings thread runs: this is the UI thread.
            auto ctx = engine::load_context(config_path_, r->name, false);
            if (ctx) {
                entry.set("host", str(ctx->remote.host));
                entry.set("user", str(ctx->remote.user));
                // find, walk or probe (search_method).
                entry.set("method", str(std::string(search_method(ctx->settings, ctx->remote))));
            } else {
                entry.set("error", str(ctx.error()));
            }
            remotes.push(std::move(entry));
        }
        selected = cfg->window_server(state_.last_remote);
    }
    init.set("remotes", std::move(remotes));
    init.set("remote", str(selected));
    {
        // Every init's: a Remove or an Add changed them (servers_changed).
        std::scoped_lock lock(pins_mutex_);
        init.set("pins", pins_json(pins_, cfg));
    }
    {
        // The same for the save-to rules.
        std::scoped_lock lock(saveto_mutex_);
        init.set("saveTo", saveto_json());
    }
    if (state_.sort) init.set("sort", sort_to_json(*state_.sort));
    // The page takes these from its first init only: init comes again after every server change.
    if (state_.split) init.set("split", num(*state_.split));
    if (state_.downloads != DownloadsView{}) init.set("downloads", downloads_view_to_json(state_.downloads));
    Value dests = Value::make_object();
    for (const auto& [remote, path] : state_.destinations) dests.set(remote, str(path));
    init.set("destinations", std::move(dests));
    if (!destinations_gone_.empty()) {
        // Said once: the page forgets its own Save to for these (a Remove or an Add dropped it).
        Value gone = Value::make_array();
        for (const std::string& name : destinations_gone_) gone.push(str(name));
        init.set("destinationsGone", std::move(gone));
        destinations_gone_.clear();
    }
    init.set("defaultDest", str(known_folder(FOLDERID_Downloads)));
    init.set("parallel", num(state_.parallel));
    Value limit = limit_message(schedule::local_now());
    limit_posted_ = json::stringify(limit);
    init.set("limit", std::move(limit));
    post(init);
    queue_changed_ = true;
    flush();
}

void App::start_search(const Value& msg) {
    engine::SearchRequest req;
    req.target = msg.string_of("query").value_or("");
    req.mode = mode_of(msg);
    req.exact = bool_of(msg, "exact");
    if (int depth = int_of(msg, "depth"); depth > 0) req.depth = depth;
    std::optional<std::string> under;
    if (const Value* u = msg.find("under"); u != nullptr && u->kind == Value::Kind::string) under = u->str;
    run_search(int_of(msg, "id"), msg.string_of("remote").value_or(""), req, false, msg.string_of("mode") == "any",
               under);
}

// A server's search answers from its saved file list when it has one that fits; a list older
// than file_list::fresh_for, or an older grab's without dates, is refreshed in the background,
// and the search then runs again. A server without a list is searched live (one server) while
// its list is fetched for next time.
void App::run_search(int id, const std::string& remote, const engine::SearchRequest& req, bool update, bool both,
                     const std::optional<std::string>& under) {
    // A new search replaces the previous one; stopping ends its find or walk at once.
    if (search_thread_.joinable()) {
        search_replaced_ = true;
        search_thread_.request_stop();
        search_thread_.join();
        search_replaced_ = false;
    }
    {
        std::lock_guard lock(lists_mutex_);
        last_search_ = LastSearch{id, remote, req, both, under};
    }
    search_thread_ = std::jthread([this, id, remote, req, update, both, under](std::stop_token stop) {
        const auto t0 = std::chrono::steady_clock::now();
        auto fail = [&](const std::string& message, bool cancelled) {
            if (cancelled && search_replaced_) return; // the next search reports instead
            Value v = Value::make_object();
            v.set("type", str("searchError"));
            v.set("id", num(id));
            v.set("message", str(message));
            v.set("cancelled", Value::make_bool(cancelled));
            add_trouble(v, remote, message);
            post(v);
        };
        if (util::trim(req.target).empty()) return fail("type something to search for", false);

        const bool all = remote == "*" && !under;
        std::vector<std::string> servers;
        if (all) {
            auto cfg = load_grab_config(config_path_);
            if (!cfg) return fail(cfg.error(), false);
            // Not one used only as a jump host (JUMPHOSTS.md decision 5).
            for (const auto* r : cfg->listed()) servers.push_back(r->name);
        } else {
            servers.push_back(remote);
        }
        proc::RunOptions run;
        run.stop = stop;
        run.detached = true;
        const auto now = unix_now();
        std::vector<file_list::ServerHit> hits;
        Value lists = Value::make_array(); // per server: where the answer came from
        Value v = Value::make_object();
        // The kinds asked for: one, or folders and files (`both`; folder hits marked).
        const std::vector<Mode> kinds = both ? std::vector<Mode>{Mode::folder, Mode::file} : std::vector<Mode>{req.mode};
        auto add = [&](std::optional<engine::SearchResult>& into, engine::SearchResult got, Mode kind) {
            if (both) {
                for (auto& h : got.hits) h.dir = kind == Mode::folder;
            }
            if (!into) {
                into = std::move(got);
                return;
            }
            std::ranges::move(got.hits, std::back_inserter(into->hits));
        };
        std::optional<Activity> across; // All servers: by server
        if (servers.size() > 1) across.emplace(*this, "Searching all servers…", std::string());
        std::size_t index = 0;
        for (const auto& server : servers) {
            if (stop.stop_requested()) return fail("search cancelled", true);
            if (across) {
                across->progress(index, servers.size(),
                                 std::format("Searching {} ({} of {})…", server, index + 1, servers.size()));
            }
            ++index;
            Value status = Value::make_object();
            status.set("remote", str(server));
            auto ctx = engine::load_context(config_path_, server);
            if (!ctx) {
                if (!all) return fail(ctx.error(), false);
                status.set("error", str(ctx.error()));
                lists.push(std::move(status));
                continue;
            }
            if (under) {
                auto below = search_below(*ctx, server, req, *under, update, run, status);
                if (stop.stop_requested()) return fail("search cancelled", true);
                if (!below) return fail(below.error(), false);
                for (auto& h : *below) hits.push_back(file_list::ServerHit{server, std::move(h)});
                lists.push(std::move(status));
                continue;
            }
            std::optional<engine::SearchResult> found;
            const bool listable = file_list::can_answer(*ctx, req);
            if (listable) {
                std::shared_ptr<const file_list::List> list;
                {
                    std::lock_guard lock(lists_mutex_);
                    auto& s = list_slot(server);
                    if (s.list && s.list->fingerprint == file_list::fingerprint(*ctx)) list = s.list;
                }
                if (!update && (!list || !file_list::fresh(*list, now))) start_refresh(server);
                if (list) {
                    for (const Mode kind : kinds) {
                        auto r = req;
                        r.mode = kind;
                        add(found, file_list::search(*ctx, *list, r), kind);
                    }
                    status.set("age", num(static_cast<double>(now - list->fetched)));
                    set_notes(status, list->notes);
                }
                std::lock_guard lock(lists_mutex_);
                const auto& s = list_slot(server);
                status.set("refreshing", Value::make_bool(s.refreshing));
                if (!s.error.empty()) status.set("error", str(s.error));
            }
            // One server without a usable list, or a search lists can't answer: live, as before.
            if (!found && (!all || !listable)) {
                bool with_find = false; // once find is chosen: it counts matches, the walk entries
                std::string doing = std::format("Searching {}", server);
                Activity act(*this, doing + "…", "search:" + server);
                auto counted_text = [&](std::size_t n) {
                    act.text(with_find ? std::format("{}… {} found so far", doing, thousands(n))
                                       : std::format("{}… {} looked at", doing, count_of(n, "entry", "entries")));
                };
                // The seat is one connection, widened for a walk (review G191); one find or walk
                // lists both kinds (G197).
                auto r = req;
                std::optional<fetch::Listing> walk;
                std::optional<std::string> no_way; // grab's client couldn't be set up
                if (auto side = grab_side(*ctx, server, walk, stop)) {
                    r.grab = std::move(*side);
                    r.grab.on_lookup = [&](const ssh::Lookup& way) {
                        with_find = way.find;
                        doing = std::format("Searching {} {}", server, way.find ? "with find" : "by listing folders");
                        act.timing(std::format("{}:{}", way.find ? "find" : "walk", server));
                        act.text(doing + "…");
                    };
                    r.grab.progress = counted_text;
                } else {
                    no_way = side.error();
                }
                const auto hook = [&](const std::vector<std::string>& argv) { act.detail(quote::display_cmdline(argv)); };
                std::vector<std::pair<Mode, std::expected<engine::SearchResult, std::string>>> results;
                if (no_way) {
                    results.emplace_back(kinds.front(), std::unexpected(*no_way));
                } else if (kinds.size() == 2) {
                    if (auto walked = engine::search_both(*ctx, r, run, hook)) {
                        results.emplace_back(Mode::folder, std::move(walked->first));
                        results.emplace_back(Mode::file, std::move(walked->second));
                    } else {
                        results.emplace_back(Mode::folder, std::unexpected(walked.error()));
                    }
                } else {
                    r.mode = kinds.front();
                    results.emplace_back(kinds.front(), engine::search(*ctx, r, run, hook));
                }
                walk.reset();
                for (auto& [kind, live] : results) {
                    if (!live) act.failed();
                    if (stop.stop_requested()) return fail("search cancelled", true);
                    if (!live) {
                        if (!all) return fail(live.error(), false);
                        status.set("error", str(live.error()));
                        found.reset();
                        break;
                    }
                    if (kind == results.front().first) set_notes(status, live->notes); // one lookup's, once
                    add(found, std::move(*live), kind);
                    status.set("live", Value::make_bool(true));
                }
            }
            if (found) {
                if (!all) {
                    v.set("maxDepth", num(found->max_depth));
                    Value roots = Value::make_array();
                    for (const auto& r : found->roots) roots.push(str(r.empty() ? "~" : r));
                    v.set("roots", std::move(roots));
                }
                for (auto& h : found->hits) hits.push_back(file_list::ServerHit{server, std::move(h)});
            }
            lists.push(std::move(status));
        }
        if (all || both || under) file_list::rank_across(hits, req); // folders and files together

        v.set("type", str("searchResult"));
        v.set("id", num(id));
        v.set("update", Value::make_bool(update));
        if (under) v.set("under", str(*under));
        if (both) v.set("both", Value::make_bool(true));
        if (all || under) {
            v.set("maxDepth", num(0));
            v.set("roots", Value::make_array());
        }
        Value out = Value::make_array();
        for (const auto& [server, h] : hits) {
            Value hit = Value::make_object();
            hit.set("remote", str(server));
            hit.set("path", str(h.path));
            hit.set("name", str(h.name));
            hit.set("size", h.size ? num(static_cast<double>(*h.size)) : Value{});
            if (h.dir) hit.set("dir", Value::make_bool(true));
            if (h.modified) hit.set("modified", num(static_cast<double>(*h.modified)));
            out.push(std::move(hit));
        }
        v.set("hits", std::move(out));
        v.set("elapsedMs", num(static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                       std::chrono::steady_clock::now() - t0)
                                                       .count())));
        std::scoped_lock lock(lists_mutex_);
        settle_lists(lists);
        v.set("lists", std::move(lists));
        post(v);
    });
}

App::ListSlot& App::list_slot(const std::string& server) {
    auto& s = lists_[server];
    if (!s.loaded) {
        s.loaded = true;
        if (auto list = file_list::load(file_list::path_for(lists_dir_, server))) {
            s.list = std::make_shared<const file_list::List>(std::move(*list));
        }
    }
    return s;
}

void App::start_refresh(const std::string& server, bool asked) {
    std::lock_guard lock(lists_mutex_);
    auto& s = list_slot(server);
    if (s.refreshing) return;
    // After a failed one, not again by itself for a while (1, 2, 4... up to 15 minutes): each is
    // a whole walk of the server; Refresh still asks at once (review G196).
    if (!asked && std::chrono::steady_clock::now() < s.retry_after) return;
    // Nor while the login that ended it is still refused: it would only fail again, without a login.
    if (!asked && !s.refused.empty() && pools_.refused(server)) return;
    s.refreshing = true;
    // The previous refresh of this server, if any, has finished: replacing it joins it at once.
    const std::size_t before = s.list ? s.list->entries.size() : 0; // the last list's entries
    refresh_threads_[server] = std::jthread([this, server, before](std::stop_token stop) {
        proc::RunOptions run;
        run.stop = stop;
        run.detached = true;
        const std::string base = std::format("{} {}'s file list", before > 0 ? "Refreshing" : "Building", server);
        std::string doing = base; // and how, once that's chosen
        Activity act(*this, doing + "…", "list:" + server, true);
        if (before > 0) act.progress(0, before); // against the last list's count, from the start
        auto counted_text = [&](std::uint64_t n) {
            if (before > 0) {
                act.progress(std::min<std::uint64_t>(n, before), before,
                             std::format("{}: {} of ~{} entries", doing, thousands(n), thousands(before)));
            } else {
                act.text(std::format("{}: {}", doing, count_of(n, "entry", "entries")));
            }
        };
        auto ctx = engine::load_context(config_path_, server);
        // The seat is one connection, widened for a walk (review G191).
        std::optional<fetch::Listing> walk;
        engine::GrabSide side;
        std::expected<void, std::string> ready;
        if (!ctx) {
            ready = std::unexpected(ctx.error());
        } else if (auto got = grab_side(*ctx, server, walk, stop)) {
            side = std::move(*got);
            side.on_lookup = [&](const ssh::Lookup& way) {
                doing = std::format("{} {}", base, way.find ? "with find" : "by listing folders");
                act.timing(std::format("{}:{}", way.find ? "list.find" : "list.walk", server));
                if (before > 0) act.progress(0, before, doing + "…");
                else act.text(doing + "…");
            };
            side.progress = counted_text;
        } else {
            ready = std::unexpected(got.error());
        }
        auto fetched = ready ? file_list::fetch(*ctx, unix_now(), run, [&](const std::vector<std::string>& argv) {
            act.detail(quote::display_cmdline(argv));
        }, side)
                             : std::expected<file_list::List, std::string>(std::unexpected(ready.error()));
        walk.reset();
        if (!fetched) act.failed();
        log::write("list", {server, fetched ? std::format("{} entries", fetched->entries.size()) : "failed: " + fetched.error()});
        if (fetched) (void)file_list::save(file_list::path_for(lists_dir_, server), *fetched);
        const bool answered = fetched.has_value();
        // By a refused login: nothing on that server gets in until someone acts.
        std::string refused;
        if (!fetched) {
            if (const auto why = pools_.refused(server)) refused = refusal::cause(*why);
        }
        bool again = false; // Browse changed the server meanwhile (files_changed): fetched once more
        {
            std::lock_guard inner(lists_mutex_);
            auto& slot = list_slot(server);
            slot.refreshing = false;
            again = std::exchange(slot.again, false);
            if (stop.stop_requested()) return;
            if (fetched) {
                slot.list = std::make_shared<const file_list::List>(std::move(*fetched));
                slot.index.reset(); // built again from the new list on the next browse
                slot.error.clear();
                slot.refused.clear();
                slot.failures = 0;
            } else {
                slot.error = fetched.error();
                slot.refused = refused;
                // After a refused login there is nothing to wait out: asking again makes no login until
                // someone acts (the pool remembers it), and the first use after that fetches the list.
                if (refused.empty()) {
                    slot.retry_after = std::chrono::steady_clock::now() +
                                       std::min(std::chrono::minutes(1 << std::min(slot.failures, 4)), std::chrono::minutes(15));
                    ++slot.failures;
                }
            }
        }
        if (answered) { // the server answered: folders are listed from it again (unreachable_)
            std::scoped_lock inner(browse_mutex_);
            unreachable_.erase(server);
        }
        host_.defer([this, of = std::string(server), again, was_refused = !refused.empty()] {
            if (was_refused) post_list_failed(of);
            else on_list_refreshed(of);
            if (again) start_refresh(of, true);
        });
    });
}

void App::on_list_refreshed(const std::string& server) {
    LastSearch last;
    {
        std::lock_guard lock(lists_mutex_);
        last = last_search_;
    }
    if (last.id != 0 && (last.remote == server || last.remote == "*")) {
        run_search(last.id, last.remote, last.req, true, last.both, last.under);
    }
    LastBrowse browsed;
    {
        std::lock_guard lock(browse_mutex_);
        browsed = last_browse_;
    }
    if (browsed.id != 0 && browsed.remote == server) {
        run_browse(browsed.id, browsed.remote, browsed.path, browsed.top, Listing::newest, true, browsed.typed, browsed.pin);
    }
}

void App::browse_again(const std::string& server, bool works) {
    std::vector<std::string> servers{server};
    // A server reached through it was out of reach for the same reason.
    if (const auto env = load_env()) {
        const auto list = server_ops::list_servers(*env);
        if (const auto it = std::ranges::find(list, server, &server_ops::ServerInfo::name); it != list.end()) {
            servers.insert(servers.end(), it->jump_for.begin(), it->jump_for.end());
        }
    }
    for (const auto& one : servers) browse_one(one, works);
}

void App::browse_one(const std::string& server, bool works) {
    if (pools_.refused(server)) return; // nothing there gets in until someone acts
    bool list_failed = false;
    if (works) {
        // What held back its next try (retry_after, the refusal) is over: its next use fetches it.
        std::scoped_lock lock(lists_mutex_);
        auto& s = list_slot(server);
        list_failed = !s.refreshing && !s.error.empty();
        if (list_failed) {
            s.error.clear();
            s.refused.clear();
            s.failures = 0;
            s.retry_after = {};
        }
    }
    {
        std::scoped_lock lock(browse_mutex_);
        unreachable_.erase(server);
    }
    host_.defer([this, list_failed, server = std::string(server)] { list_again(server, list_failed); });
}

void App::list_again(const std::string& server, bool list_too) {
    if (closed_) return;
    const bool refused = pools_.refused(server).has_value();
    LastBrowse browsed;
    BrowseEnd end;
    {
        std::scoped_lock lock(browse_mutex_);
        browsed = last_browse_;
        end = browse_end_;
    }
    const refusal::Shown shown{.server = browsed.remote, .asked = browsed.id, .answered = end.id, .unreached = end.unreached};
    if (refusal::ask_again(shown, server, refused)) {
        run_browse(browsed.id, browsed.remote, browsed.path, browsed.top, end.listing, true, browsed.typed, browsed.pin, list_too);
        return;
    }
    if (!list_too) return;
    std::string searched;
    {
        std::scoped_lock lock(lists_mutex_);
        if (last_search_.id != 0) searched = last_search_.remote;
    }
    // Only for what is on screen: a list is a whole walk of the server.
    if (browsed.remote == server || searched == server || searched == "*") start_refresh(server);
}

void App::post_list_failed(const std::string& server) {
    Value v = Value::make_object();
    v.set("type", str("listFailed"));
    v.set("remote", str(server));
    {
        std::scoped_lock lock(lists_mutex_);
        const auto& s = list_slot(server);
        if (s.refreshing || s.error.empty()) return; // another refresh has started, or worked, since
        v.set("error", str(s.error));
        v.set("refused", str(s.refused));
    }
    post(v);
}

void App::settle_lists(Value& lists) {
    for (Value& status : lists.items) {
        const Value* under_way = status.find("refreshing");
        if (under_way == nullptr || !under_way->boolean) continue;
        const auto& s = list_slot(status.string_of("remote").value_or(""));
        if (s.refreshing) continue;
        status.set("refreshing", Value::make_bool(false));
        if (!s.error.empty()) status.set("error", str(s.error));
    }
}

App::ListView App::list_view(const std::string& server, const engine::Context& ctx) {
    ListView view;
    {
        std::lock_guard lock(lists_mutex_);
        auto& s = list_slot(server);
        if (!s.list || s.list->fingerprint != file_list::fingerprint(ctx)) return view;
        view.list = s.list;
        view.index = s.index;
    }
    if (view.index) return view;
    // Built outside the lock (a few ms for a large list), then kept unless the list changed.
    view.index = std::make_shared<const browse::Index>(view.list, engine::search_roots(ctx), ctx.settings.max_depth);
    std::lock_guard lock(lists_mutex_);
    auto& s = list_slot(server);
    if (s.list == view.list) s.index = view.index;
    return view;
}

std::expected<std::vector<engine::Hit>, std::string> App::search_below(const engine::Context& ctx, const std::string& server,
                                                                       const engine::SearchRequest& req,
                                                                       const std::string& under, bool update,
                                                                       const proc::RunOptions& run, Value& status) {
    std::vector<engine::Hit> hits;
    auto add = [&](engine::SearchResult found, bool dir) {
        for (auto& h : found.hits) {
            if (!browse::is_below(h.path, under)) continue;
            h.dir = dir;
            hits.push_back(std::move(h));
        }
    };
    const auto now = unix_now();
    const auto view = file_list::can_answer(ctx, req) ? list_view(server, ctx) : ListView{};
    if (view.index && view.index->folder(under)) {
        if (!update && !file_list::fresh(*view.list, now)) start_refresh(server);
        for (const Mode m : {Mode::folder, Mode::file}) {
            auto r = req;
            r.mode = m;
            add(file_list::search(ctx, *view.list, r), m == Mode::folder);
        }
        status.set("age", num(static_cast<double>(now - view.list->fetched)));
        set_notes(status, view.list->notes);
        return hits;
    }
    // Deeper than the list (or a search lists can't answer): live, the folder the only root.
    engine::Context below = ctx;
    below.settings.search_roots = {under};
    bool with_find = false; // once find is chosen: it counts matches, the walk entries
    const std::string base = !under.empty() ? std::format("Searching below {} on {}", under, server)
                                            : std::format("Searching all of {}", server);
    // How it goes is said once it's chosen.
    std::string doing = base;
    Activity act(*this, doing + "…", "search:" + server);
    auto counted_text = [&](std::size_t n) {
        act.text(with_find ? std::format("{}… {} found so far", doing, thousands(n))
                           : std::format("{}… {} looked at", doing, count_of(n, "entry", "entries")));
    };
    // The seat is one connection, widened for a walk (review G191); one find or walk lists both
    // kinds (G197).
    auto r = req;
    std::optional<fetch::Listing> walk;
    auto side = grab_side(ctx, server, walk, run.stop);
    if (!side) {
        act.failed();
        return util::fail(side.error());
    }
    r.grab = std::move(*side);
    r.grab.on_lookup = [&](const ssh::Lookup& way) {
        with_find = way.find;
        doing = std::format("{} {}", base, way.find ? "with find" : "by listing folders");
        act.timing(std::format("{}:{}", way.find ? "find" : "walk", server));
        act.text(doing + "…");
    };
    r.grab.progress = counted_text;
    auto found = engine::search_both(below, r, run, [&](const std::vector<std::string>& argv) {
        act.detail(quote::display_cmdline(argv));
    });
    if (!found) {
        act.failed();
        return util::fail(found.error());
    }
    set_notes(status, found->first.notes); // one walk's, the same for both kinds
    add(std::move(found->first), true);
    add(std::move(found->second), false);
    status.set("live", Value::make_bool(true));
    return hits;
}

std::expected<engine::GrabSide, std::string> App::grab_side(const engine::Context& ctx, const std::string& server,
                                                            std::optional<fetch::Listing>& seat, std::stop_token stop) {
    auto target = engine::ssh_target(ctx);
    if (!target) return util::fail(target.error());
    connections_.configure(server, connection_budget(server, ctx));
    engine::GrabSide side;
    side.pool = pools_.get(server, *target, connections_.budget(server));
    // The find check as a command or an earlier run left it, beside the learned limits.
    side.memory = engine::find_memory(limits_path_, *target, [this](const std::expected<void, std::string>& saved) {
        report_save("the find checks", saved, limits_unsaved_);
    });
    seat.emplace(connections_, server, stop, 1);
    side.walk_seat = [this, &seat, server, stop] {
        seat.reset();
        seat.emplace(connections_, server, stop, 8);
        return seat->connections();
    };
    return side;
}

namespace {

Value item_value(const browse::Item& it) {
    Value v = Value::make_object();
    v.set("name", str(it.name));
    v.set("path", str(it.path));
    if (it.dir) v.set("dir", Value::make_bool(true));
    if (it.size) v.set("size", num(static_cast<double>(*it.size)));
    if (it.items) v.set("items", num(static_cast<double>(*it.items)));
    if (it.modified) v.set("modified", num(static_cast<double>(*it.modified)));
    return v;
}

} // namespace

void App::run_browse(int id, const std::string& remote, const std::string& path, bool top, Listing listing, bool update,
                     bool typed, bool pin, bool list_after) {
    if (browse_thread_.joinable()) {
        browse_thread_.request_stop();
        browse_thread_.join();
    }
    {
        std::lock_guard lock(browse_mutex_);
        last_browse_ = LastBrowse{.id = id, .remote = remote, .path = path, .top = top, .typed = typed, .pin = pin};
    }
    browse_thread_ = std::jthread([this, id, remote = std::string(remote), path = std::string(path), top, listing, update, typed, pin,
                                  list_after](std::stop_token stop) {
        const auto t0 = std::chrono::steady_clock::now();
        // A typed address or a pin: a file's path opens its folder, and a failure leaves the
        // window where it was.
        const bool asked = typed || pin;
        Value v = Value::make_object();
        v.set("type", str("browseResult"));
        v.set("id", num(id));
        v.set("remote", str(remote));
        v.set("update", Value::make_bool(update));
        if (typed) v.set("typed", Value::make_bool(true));
        if (pin) v.set("pin", Value::make_bool(true));
        bool listed_too = false; // the answer says how the server's file list stands (below)
        // `unreached`: the folder on screen couldn't be listed for want of a connection (browse_again);
        // nullopt: this answer leaves that folder as it is.
        auto send = [&](std::optional<bool> unreached) {
            {
                std::scoped_lock lock(browse_mutex_);
                browse_end_.id = id;
                if (unreached) {
                    browse_end_.unreached = *unreached;
                    browse_end_.listing = listing;
                }
            }
            v.set("elapsedMs", num(static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                           std::chrono::steady_clock::now() - t0)
                                                           .count())));
            // The list as it stands now, read and posted under its lock: the "listFailed" of a refresh
            // ending meanwhile comes after this answer, never before it.
            std::scoped_lock lock(lists_mutex_);
            if (listed_too) {
                const auto& s = list_slot(remote);
                v.set("refreshing", Value::make_bool(s.refreshing));
                v.set("listError", str(s.error));
                v.set("listRefused", str(s.refused));
            }
            post(v);
            // After the folder, over the connection it was listed on: not a login more at the same time.
            if (list_after && unreached == false) {
                host_.defer([this, of = std::string(remote)] {
                    if (!closed_) start_refresh(of);
                });
            }
        };
        // A typed path or a pin that fails leaves the window where it was, and so does a list
        // refresh after it; any other failure is shown as the folder's. `failure`: "notFound" or
        // "denied" when the folder isn't there or can't be listed (a pin's then dims, with Unpin).
        auto fail = [&](const std::string& error, std::string_view failure = {}) {
            v.set("path", str(path));
            v.set("top", Value::make_bool(top));
            v.set("error", str(error));
            add_trouble(v, remote, error);
            if (!failure.empty()) v.set("failure", str(std::string(failure)));
            v.set("uploadable", Value::make_bool(false));
            {
                std::lock_guard lock(browse_mutex_);
                if (!asked) {
                    shown_browse_ = LastBrowse{.id = id, .remote = remote, .path = path, .top = top, .typed = false, .pin = false};
                } else if (last_browse_.id == id) {
                    last_browse_ = shown_browse_;
                    last_browse_.id = id;
                }
            }
            send(asked ? std::nullopt : std::optional(failure.empty()));
        };
        auto ctx = engine::load_context(config_path_, remote);
        if (!ctx) return fail(ctx.error());
        const auto roots = engine::search_roots(*ctx);
        const auto now = unix_now();
        const auto view = list_view(remote, *ctx);
        if (!update && (!view.list || !file_list::fresh(*view.list, now))) start_refresh(remote);
        bool list_failed = false; // the list's last refresh failed: the server may be out of reach
        {
            std::lock_guard lock(lists_mutex_);
            list_failed = !list_slot(remote).error.empty();
            listed_too = true;
        }

        // A typed path as browse uses it, a pin's exactly as saved; a server's one root is its top.
        // Several roots make a top of their own; with one, the top is that root's folder.
        auto opened = browse::opening(roots, path, top,
                                      pin ? browse::Asked::pin : typed ? browse::Asked::typed : browse::Asked::browsed);
        std::string folder = std::move(opened.folder);
        const bool at_top = opened.top;
        const bool roots_top = opened.roots_top;
        std::string select; // a typed file's path: its folder opens with it picked

        // A folder's rows: this session's live listing or the list, whichever is newer, else
        // listed live now (Listing::newest); listed live now (live, fresh: see Listing).
        struct Rows {
            std::vector<browse::Item> items;
            std::string source;
            std::int64_t listed = 0;
            bool new_listing = false; // listed live just now, not kept yet
            bool unreached = false;   // a fresh listing's stand-in: the server couldn't be reached
            std::string refused = {}; // ... as it refused the login (refusal::cause)
        };
        auto rows_of = [&](const std::string& at) -> std::expected<Rows, browse::ListError> {
            const bool live = listing == Listing::live;
            const bool fresh = listing == Listing::fresh;
            std::optional<LiveFolder> cached;
            std::optional<std::int64_t> changed; // an upload ended there: older listings aren't shown
            bool dropped = false;
            if (!live) {
                std::lock_guard lock(browse_mutex_);
                changed = changed_at(remote, at, view.list ? view.list->fetched : 0, dropped);
                if (const auto it = live_folders_.find({remote, at}); it != live_folders_.end()) cached = it->second;
            }
            if (dropped) request_save();
            if (cached && changed && cached->listed < *changed) cached.reset();
            const bool list_older = changed && (!view.list || view.list->fetched <= *changed);
            auto from_list = !live && !list_older && view.index ? view.index->folder(at) : std::nullopt;
            // A live listing made after the list was fetched is newer; otherwise the list wins,
            // which also knows the sub-folders' item counts.
            const bool cached_newer = cached && (!from_list || cached->listed > view.list->fetched);
            auto newest = [&]() -> std::optional<Rows> {
                if (cached_newer) {
                    return Rows{.items = std::move(cached->items), .source = "live", .listed = cached->listed,
                                .new_listing = false, .unreached = false};
                }
                if (from_list) {
                    return Rows{.items = std::move(*from_list), .source = "list", .listed = view.list->fetched,
                                .new_listing = false, .unreached = false};
                }
                return std::nullopt;
            };
            // A listing on the server failed for want of a connection in the last minute.
            auto away = [&] {
                std::lock_guard lock(browse_mutex_);
                const auto it = unreachable_.find(remote);
                return it != unreachable_.end() && now - it->second < 60;
            };
            if (fresh) {
                // Listed from the server, unless it just was (a double-click, Back then Forward).
                // While the server seems out of reach, the newest rows there are open at once
                // rather than wait on a connect.
                if (cached && now - cached->listed < fresh_for) {
                    return Rows{.items = std::move(cached->items), .source = "live", .listed = cached->listed,
                                .new_listing = false, .unreached = false};
                }
                if (away()) {
                    if (auto rows = newest()) {
                        rows->unreached = true;
                        return std::move(*rows);
                    }
                }
            } else {
                // The newer of the two; the list's rows, unless it shows the folder empty: one the
                // account can't read looks the same there, so it is listed live once (PINS.md, B6).
                // Not while the server seems out of reach (its list's refresh failed, or such a
                // listing did in the last minute): the folder then opens from the list at once
                // rather than wait on a connect.
                const bool out_of_reach = list_failed || (from_list && from_list->empty() && away());
                if (cached_newer || (from_list && (!from_list->empty() || out_of_reach))) {
                    if (auto rows = newest()) return std::move(*rows);
                }
            }
            proc::RunOptions run;
            run.stop = stop;
            run.detached = true;
            const std::string doing = std::format("Listing {} on {}", at.empty() ? "~" : at, remote);
            Activity act(*this, doing + "…", "readdir:" + remote);
            // One connection of the server's budget (fetch::Listing, review G191).
            std::optional<fetch::Listing> seat;
            auto side = grab_side(*ctx, remote, seat, stop);
            std::expected<std::vector<browse::Item>, browse::ListError> got;
            if (side) {
                got = browse::list_live(*ctx, at, run, [&](const std::vector<std::string>& argv) {
                    act.detail(quote::display_cmdline(argv));
                }, *side);
            } else {
                got = std::unexpected(browse::ListError{.kind = browse::ListError::Kind::other, .message = side.error()});
            }
            if (!got) {
                act.failed();
                // The list's empty folder stands when the listing couldn't say (no connection), and
                // so do the rows a fresh listing would have replaced; the server counts as out of
                // reach for a minute.
                if (browse::empty_stands(got.error()) && (from_list || fresh)) {
                    // A stopped listing says nothing of the server, and a server that refuses the login
                    // is there: asking it again waits for nothing (the pool remembers).
                    const auto& refused = got.error().login_refused;
                    if (!stop.stop_requested() && !refused) {
                        std::lock_guard lock(browse_mutex_);
                        unreachable_[remote] = unix_now();
                    }
                    if (auto rows = newest()) {
                        rows->unreached = fresh;
                        if (refused) rows->refused = refusal::cause(*refused);
                        return std::move(*rows);
                    }
                }
                return std::unexpected(got.error());
            }
            {
                // Any listing that worked (⟳ and F5's too) says the server is back.
                std::lock_guard lock(browse_mutex_);
                unreachable_.erase(remote);
            }
            return Rows{.items = std::move(*got), .source = "live", .listed = now, .new_listing = true, .unreached = false};
        };

        std::vector<browse::Item> items;
        std::string source;
        std::int64_t listed = now;
        bool unreached = false;
        std::string refused;
        if (roots_top) {
            if (view.index) {
                items = view.index->top();
                source = "list";
                listed = view.list->fetched;
            } else {
                for (const auto& r : roots) items.push_back(browse::Item{r.empty() ? "~" : r, r, true, {}, {}});
                source = "roots";
            }
        } else {
            // A file the list holds: its folder.
            if (asked && view.index) {
                if (const auto e = view.index->entry(folder); e && !e->dir) {
                    select = folder;
                    folder = parent_of(folder);
                }
            }
            auto rows = rows_of(folder);
            if (stop.stop_requested()) return; // the next request answers instead
            if (!rows && asked && select.empty() && rows.error().kind == browse::ListError::Kind::file) {
                // One STAT said it's a file; its folder opens with it picked, when the folder shows
                // it (a dot-name may be left out).
                const std::string parent = parent_of(folder);
                if (auto up = rows_of(parent)) {
                    const auto name = remote_basename(folder);
                    if (std::ranges::find(up->items, name, &browse::Item::name) != up->items.end()) select = folder;
                    folder = parent;
                    rows = std::move(up);
                }
                if (stop.stop_requested()) return;
            }
            // The address bar's crumbs: also for a folder that failed to open where the window
            // shows it, so the bar names the folder whose error is shown.
            auto set_crumbs = [&] {
                Value crumbs = Value::make_array();
                for (const auto& c : browse::crumbs(roots, folder)) {
                    Value cv = Value::make_object();
                    cv.set("name", str(c.name));
                    cv.set("path", str(c.path));
                    crumbs.push(std::move(cv));
                }
                v.set("crumbs", std::move(crumbs));
            };
            if (!rows) {
                if (!asked) set_crumbs();
                // A folder that isn't there or can't be listed, in the window's words on every
                // route (an unreadable one the list showed empty too, B6).
                const auto& e = rows.error();
                if (auto said = browse::asked_failure(remote, folder, e)) {
                    return fail(*said, e.kind == browse::ListError::Kind::denied ? "denied" : "notFound");
                }
                return fail(e.message);
            }
            if (rows->new_listing) {
                std::lock_guard lock(browse_mutex_);
                live_folders_[{remote, folder}] = LiveFolder{rows->items, rows->listed};
            }
            items = std::move(rows->items);
            source = std::move(rows->source);
            listed = rows->listed;
            unreached = rows->unreached;
            refused = std::move(rows->refused);
            set_crumbs();
        }
        const std::string at = roots_top ? std::string() : folder;
        {
            // Where the window now is (a typed path resolved), also for the next list refresh.
            std::lock_guard lock(browse_mutex_);
            shown_browse_ = LastBrowse{.id = id, .remote = remote, .path = at, .top = at_top, .typed = false, .pin = false};
            if (asked && last_browse_.id == id) last_browse_ = shown_browse_;
        }
        v.set("path", str(at));
        v.set("top", Value::make_bool(at_top));
        if (!select.empty()) v.set("select", str(select));
        v.set("source", str(source));
        v.set("age", num(static_cast<double>(now - listed)));
        // Listed from the list (or an earlier listing) because the server couldn't be reached, or
        // refused the login.
        if (unreached) v.set("unreached", Value::make_bool(true));
        if (unreached && !refused.empty()) v.set("refused", str(refused));
        v.set("severalRoots", Value::make_bool(roots.size() > 1));
        // Uploads go into a folder: not the made-up top of several roots (UPLOADS.md 5.10).
        v.set("uploadable", Value::make_bool(!roots_top));
        Value list = Value::make_array();
        for (const auto& it : items) list.push(item_value(it));
        v.set("items", std::move(list));
        send(unreached);
    });
}

void App::suggest(const std::string& remote, const std::string& path) {
    Value v = Value::make_object();
    v.set("type", str("suggestions"));
    v.set("remote", str(remote));
    v.set("path", str(path));
    Value names = Value::make_array();
    // On the UI thread, so without the import (the settings thread does it at start-up): it
    // would take the settings lock and decrypt the stores on every key typed.
    if (auto ctx = engine::load_context(config_path_, remote, false)) {
        const std::string folder = browse::address_path(path);
        const auto view = list_view(remote, *ctx);
        if (!view.list) {
            // No list yet (a server not used since grab started): fetched now, for the next ask.
            start_refresh(remote);
            v.set("later", Value::make_bool(true));
        }
        std::optional<LiveFolder> cached;
        {
            std::lock_guard lock(browse_mutex_);
            if (const auto it = live_folders_.find({remote, folder}); it != live_folders_.end()) cached = it->second;
        }
        const auto from_list = view.index ? view.index->folder(folder) : std::nullopt;
        // As browse picks: the newer of the two.
        const std::vector<browse::Item>* items = nullptr;
        if (cached && (!from_list || cached->listed > view.list->fetched)) items = &cached->items;
        else if (from_list) items = &*from_list;
        if (items != nullptr) {
            for (const auto& it : *items) {
                if (it.dir) names.push(str(it.name));
            }
        }
    }
    v.set("folders", std::move(names));
    post(v);
}

void App::prune_lists() {
    auto cfg = load_grab_config(config_path_);
    if (!cfg) return;
    std::set<std::filesystem::path> keep;
    for (const auto& r : cfg->remotes) keep.insert(file_list::path_for(lists_dir_, r.name).filename());
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(lists_dir_, ec)) {
        if (e.path().extension() == L".list" && !keep.contains(e.path().filename())) std::filesystem::remove(e.path(), ec);
    }
    std::lock_guard lock(lists_mutex_);
    std::erase_if(lists_, [&](const auto& kv) {
        return !kv.second.refreshing && !keep.contains(file_list::path_for(lists_dir_, kv.first).filename());
    });
}

std::vector<std::filesystem::path> App::pick_paths(const std::wstring& title, bool folders, bool multi,
                                                   const std::filesystem::path& start) const {
    std::vector<std::filesystem::path> picked;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) {
        return picked;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | (folders ? FOS_PICKFOLDERS | FOS_PATHMUSTEXIST : FOS_FILEMUSTEXIST);
    if (multi) options |= FOS_ALLOWMULTISELECT;
    dialog->SetOptions(options);
    dialog->SetTitle(title.c_str());
    ComPtr<IShellItem> folder;
    if (!start.empty() &&
        SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        dialog->SetFolder(folder.Get());
    }
    if (FAILED(dialog->Show(host_.hwnd))) return picked; // cancelled
    ComPtr<IShellItemArray> results;
    DWORD count = 0;
    if (FAILED(dialog->GetResults(&results)) || FAILED(results->GetCount(&count))) return picked;
    for (DWORD k = 0; k < count; ++k) {
        ComPtr<IShellItem> result;
        PWSTR path = nullptr;
        if (SUCCEEDED(results->GetItemAt(k, &result)) && SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            picked.emplace_back(path);
        }
        CoTaskMemFree(path);
    }
    return picked;
}

void App::pick_folder(std::wstring current, std::string purpose, std::string_view folder) {
    // Start in the current folder, or its nearest existing parent.
    std::filesystem::path start(current);
    std::error_code ec;
    while (!start.empty() && !std::filesystem::is_directory(start, ec)) {
        if (start == start.parent_path()) break;
        start = start.parent_path();
    }
    // A save-to rule's folder on this PC (Browse's menus, Settings' Add and Change…): named by its
    // server folder. Choose… while Browse's field shows where the rules send the picks is for this
    // download only ("thisTime", SAVETO.md 3.6), as Download to… is.
    std::wstring title = purpose == "downloadTo" || purpose == "thisTime" ? L"Download to" : L"Save downloads to";
    if (purpose == "saveToRule" || purpose == "saveToTarget") title = util::to_wide(saveto::picker_title(folder));
    // When done's Move to... for the rows it was chosen for (AFTER-DOWNLOAD.md section 9).
    if (purpose == "moveTo") title = L"When done, move to";
    const auto picked = pick_paths(title, true, false, start);
    if (picked.empty()) return;
    Value v = Value::make_object();
    v.set("type", str("folderPicked"));
    v.set("path", str(util::path_to_utf8(picked.front())));
    v.set("purpose", str(purpose));
    post(v);
}

void App::pick_file(std::wstring current) {
    // Start next to the current key, else in ~/.ssh when it exists.
    std::filesystem::path start = std::filesystem::path(current).parent_path();
    std::error_code ec;
    if (start.empty() || !std::filesystem::is_directory(start, ec)) {
        start = util::path_from_utf8(known_folder(FOLDERID_Profile)) / ".ssh";
    }
    if (!std::filesystem::is_directory(start, ec)) start.clear();
    const auto picked = pick_paths(L"Private key file", false, false, start);
    if (picked.empty()) return;
    Value v = Value::make_object();
    v.set("type", str("filePicked"));
    v.set("path", str(util::path_to_utf8(picked.front())));
    post(v);
}

std::optional<std::filesystem::path> App::pick_save_file(const std::filesystem::path& current) const {
    ComPtr<IFileSaveDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return std::nullopt;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
    options &= ~static_cast<DWORD>(FOS_OVERWRITEPROMPT); // grab appends to a file that is there
    dialog->SetOptions(options);
    dialog->SetTitle(L"Log file");
    const std::array<COMDLG_FILTERSPEC, 2> types{{{.pszName = L"Log files (*.log)", .pszSpec = L"*.log"},
                                                  {.pszName = L"All files", .pszSpec = L"*.*"}}};
    dialog->SetFileTypes(static_cast<UINT>(types.size()), types.data());
    dialog->SetDefaultExtension(L"log");
    dialog->SetFileName(current.filename().c_str());
    // Start in the file's folder, or its nearest existing parent.
    std::filesystem::path start = current.parent_path();
    std::error_code ec;
    while (!start.empty() && !std::filesystem::is_directory(start, ec)) {
        if (start == start.parent_path()) break;
        start = start.parent_path();
    }
    ComPtr<IShellItem> folder;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
        dialog->SetFolder(folder.Get());
    }
    if (FAILED(dialog->Show(host_.hwnd))) return std::nullopt; // cancelled
    ComPtr<IShellItem> result;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(&result)) || FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
    std::filesystem::path picked(path);
    CoTaskMemFree(path);
    return picked;
}

void App::pick_log_file(std::filesystem::path current) {
    if (current.empty()) current = log::file();
    const auto picked = pick_save_file(current);
    if (!picked) return;
    Value v = Value::make_object();
    v.set("type", str("fileSaved"));
    v.set("purpose", str("log"));
    v.set("path", str(util::path_to_utf8(*picked)));
    post(v);
}

void App::apply_log(const GrabDefaults& defaults) const { log::configure(log::settings_of(defaults), config_path_); }

json::Value App::log_status_json() const {
    const auto s = log::status();
    Value v = Value::make_object();
    v.set("on", Value::make_bool(log::on()));
    v.set("path", str(util::path_to_utf8(s.path)));
    v.set("folder", str(util::path_to_utf8(s.path.parent_path())));
    v.set("defaultFile", str(util::path_to_utf8(log::default_file(config_path_))));
    v.set("bytes", num(static_cast<double>(s.bytes)));
    v.set("error", str(s.error)); // why the last write failed; "" when it worked
    // The page's words for the hints: the cap and log_keep's range.
    v.set("capMiB", num(static_cast<double>(log::cap()) / (1024 * 1024)));
    v.set("defaultKeep", num(log::default_keep));
    v.set("minKeep", num(min_log_keep));
    v.set("maxKeep", num(max_log_keep));
    return v;
}

void App::post_log_status() const {
    Value v = Value::make_object();
    v.set("type", str("logStatus"));
    v.set("status", log_status_json());
    post(v);
}

void App::open_log_folder() const {
    const auto file = log::file();
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    show_in_explorer(file); // selected when it exists, else its folder
}

void App::clear_logs() {
    const auto cleared = log::clear();
    Value v = Value::make_object();
    v.set("type", str("logsCleared"));
    v.set("deleted", num(cleared.value_or(0)));
    if (!cleared) v.set("error", str(cleared.error()));
    v.set("status", log_status_json());
    post(v);
    if (cleared) log::write("log", {"cleared", std::format("{} file(s) deleted", *cleared)});
}

// Like `grab config`: [grab] editor, $VISUAL, $EDITOR, else Notepad. Started, not waited for.
void App::open_config() const {
    std::error_code ec;
    if (!std::filesystem::exists(config_path_, ec)) {
        if (auto created = util::write_file_atomic(config_path_, generate_grab_config(nullptr, "")); !created) {
            return settings_error(created.error());
        }
    }
    std::vector<std::string> candidates;
    if (auto doc = ini::parse_file(config_path_)) {
        if (const auto* g = doc->find("grab")) candidates.push_back(g->get("editor").value_or(""));
    }
    candidates.push_back(util::getenv_utf8("VISUAL").value_or(""));
    candidates.push_back(util::getenv_utf8("EDITOR").value_or(""));
    const auto argv = editor_command(candidates, config_path_);
    // By its full path: ShellExecute would look in the current folder first (G3). Like
    // ShellExecute, a bare name may be a .cmd ("code" is code.cmd).
    const auto exe = proc::find_program(argv.front(), true);
    if (!exe) return settings_error(std::format("could not start the editor: {}", exe.error()));
    const std::wstring params =
        util::to_wide(quote::windows_cmdline(std::span<const std::string>(argv).subspan(1)));
    const auto rc = reinterpret_cast<INT_PTR>(
        ShellExecuteW(host_.hwnd, L"open", exe->c_str(), params.c_str(), nullptr, SW_SHOWNORMAL));
    if (rc <= 32) settings_error(std::format("could not start the editor \"{}\"", argv.front()));
}

// ---- settings: servers ----------------------------------------------------------------------

void App::settings_task(std::function<void(std::stop_token)> task) {
    if (settings_busy_.exchange(true)) {
        return settings_error("Another server change is still running; wait for it to finish.");
    }
    if (settings_thread_.joinable()) settings_thread_.join(); // finished: busy was false
    auto busy = [this](bool on) {
        Value v = Value::make_object();
        v.set("type", str("settingsBusy"));
        v.set("busy", Value::make_bool(on));
        post(v);
    };
    busy(true);
    settings_thread_ = std::jthread([this, task = std::move(task), busy](std::stop_token stop) {
        task(stop);
        settings_busy_ = false;
        busy(false);
    });
}

void App::settings_error(const std::string& message) const { settings_error(ssh::Problem{.what = message}); }

void App::add_trouble(Value& v, const std::string& server, std::string_view error) {
    const auto pool = pools_.current(server);
    const auto why = pool ? pool->trouble(error) : std::nullopt;
    if (!why) return;
    if (!why->hint.empty()) v.set("hint", str(why->hint));
    if (!why->detail.empty()) v.set("detail", str(why->detail));
}

void App::settings_error(const ssh::Problem& why) const {
    Value v = Value::make_object();
    v.set("type", str("serverError"));
    v.set("message", str(why.what));
    // A server that can't be reached: what to check, and the library's own text (the Details line).
    if (!why.hint.empty()) v.set("hint", str(why.hint));
    if (!why.detail.empty()) v.set("detail", str(why.detail));
    post(v);
}

std::expected<server_ops::Env, std::string> App::load_env() const {
    auto env = server_ops::load_env(config_path_);
    // grab's own old rclone.conf and 'secrets', deleted by this load once nothing in them was
    // left to move (an Edit that saved the last password, say): said once, where the import's
    // notice goes, with the configuration's other notices not shown yet when it is recorded as one.
    // The start's import says it in its own notice.
    if (env && !env->old_files.empty()) {
        std::string text = env->old_files_recorded ? std::string() : env->old_files;
        if (env->old_files_recorded) {
            for (const auto& n : notices::take_fresh(config_path_)) text += (text.empty() ? "" : "\n") + n.text;
        }
        if (!text.empty()) {
            Value v = Value::make_object();
            v.set("type", str("importBanner"));
            v.set("text", str(text));
            post(v);
        }
    }
    return env;
}

void App::post_servers(const server_ops::Env& env) const {
    apply_log(env.cfg.defaults); // a hand edit of grab.conf's log keys reaches the window here
    // Read once for every server's Edit offer below, not once per server.
    const auto store = passwords::load(env.passwords);
    Value items = Value::make_array();
    for (const auto& s : server_ops::list_servers(env)) {
        Value v = Value::make_object();
        v.set("name", str(s.name));
        v.set("isDefault", Value::make_bool(s.is_default));
        Value roots = Value::make_array();
        for (const auto& r : s.search_roots) roots.push(str(r));
        v.set("roots", std::move(roots));
        v.set("depth", num(s.max_depth));
        v.set("maxConnections", s.max_connections ? num(*s.max_connections) : Value{});
        // Automatic's own number (14 on a Storage Box, else 12); what grab goes by now, and what it
        // learned from refusals while that applies (LIMITS.md 3.9): limits.json's {limit, since}
        // (since 0: by an older grab), the window's own kept beside it ("live": "shared" while
        // another grab is connected there, "unsaved" when it couldn't be saved), or a try at one
        // more from `limit` ("trying"); null when none.
        v.set("autoConnections", num(s.default_connections));
        {
            Value learned;
            int connections = budget::ceiling(s.max_connections, s.default_connections);
            if (s.error.empty()) {
                const auto shown = limits_.shown(s.name, server_ops::limit_under(s));
                connections = shown.connections;
                if (shown.live) {
                    learned = Value::make_object();
                    learned.set("limit", num(*shown.live));
                    learned.set("since", num(0));
                    learned.set("live", str(shown.live_shared ? "shared" : "unsaved"));
                    learned.set("trying", Value::make_bool(false));
                } else if (shown.learned) {
                    learned = Value::make_object();
                    learned.set("limit", num(shown.learned->limit));
                    learned.set("since", num(static_cast<double>(shown.learned->since)));
                    learned.set("live", str(""));
                    learned.set("trying", Value::make_bool(shown.trying.has_value()));
                }
            }
            v.set("connections", num(connections));
            v.set("learned", std::move(learned));
        }
        v.set("error", str(s.error));
        v.set("host", str(s.host));
        v.set("user", str(s.user));
        v.set("port", num(s.port));
        // "password", "key", "agent", or "stored_key" (an imported key_pem, kept as it is on Edit).
        v.set("auth", str(std::string(server_conf::auth_name(s.auth))));
        v.set("keyFile", str(s.key_file));
        v.set("search", str(s.search)); // search_method(): find, walk, probe
        v.set("pinned", Value::make_bool(s.host_key_pinned));
        // Pinned, but another key was seen there in this run ("keyChanged" says so meanwhile).
        v.set("keyChanged", Value::make_bool(s.host_key_changed));
        // Why grab doesn't connect to it at all (Trust included), when it doesn't: the guard's
        // reason, or a bind left in an old key.
        v.set("guard", str(s.unusable));
        v.set("connectionKeys", str(s.connection_keys)); // grab.conf's bind and times, when set
        // Each of them for the form's Connection group: the times in seconds; null when not set.
        v.set("bind", str(s.bind.value_or("")));
        v.set("connectTimeout", seconds_json(s.connect_timeout));
        v.set("ioTimeout", seconds_json(s.io_timeout));
        // Whether its password (passphrase, stored key) is saved for this login; null for ssh-agent
        // or a store that can't be read. Never the value.
        v.set("secretSaved", s.secret_saved ? Value::make_bool(*s.secret_saved) : Value{});
        // The proxy its connections go through (guard::route), never its password: "the SOCKS5
        // proxy alice@127.0.0.1:9050", "" directly; and where it comes from ("line", "kept").
        v.set("route", str(proxy::said(s.proxy)));
        v.set("routeFrom", str(proxy_from_name(s.proxy_from)));
        // What Edit starts from (server_ops::edit_proxy, as `grab server edit` offers it): the
        // proxy a save that keeps it leaves, and only whether a password is saved for it; null
        // with "proxyWhy" when the Edit has to choose.
        const auto offer = server_ops::edit_proxy(env, s.name, store);
        Value o;
        if (offer.proxy) {
            o = Value::make_object();
            o.set("kind", str(proxy_kind_name(offer.proxy->kind)));
            o.set("host", str(offer.proxy->host));
            o.set("port", num(offer.proxy->port));
            o.set("user", str(offer.proxy->user));
            o.set("said", str(proxy::said(*offer.proxy)));
            o.set("from", str(proxy_from_name(offer.from)));
            o.set("passwordSaved", Value::make_bool(offer.password_saved));
        }
        v.set("proxyOffer", std::move(o));
        v.set("proxyWhy", str(offer.why));
        // Its jump host (JUMPHOSTS.md 3.11): the `jump` line as written ("" none; one grab can't
        // follow is said in "guard"), the servers whose line names this one, and whether it is used
        // only as a jump host. What Edit starts from (server_ops::edit_jump): the line in the jump
        // host's own spelling, or "jumpLost" when grab's copy of a jump host is kept with no line
        // (the Edit has to choose); and what Remove says first when servers go through it.
        v.set("jump", str(s.jump));
        Value through = Value::make_array();
        for (const auto& other : s.jump_for) through.push(str(other));
        v.set("jumpFor", std::move(through));
        v.set("jumpOnly", Value::make_bool(s.jump_only));
        const auto jump = server_ops::edit_jump(env, s.name, store);
        v.set("jumpOffer", str(jump.jump));
        v.set("jumpLost", Value::make_bool(!jump.lost.empty()));
        v.set("removeWarning", str(server_ops::remove_warning(env, s.name)));
        items.push(std::move(v));
    }
    Value msg = Value::make_object();
    msg.set("type", str("servers"));
    msg.set("configPath", str(util::path_to_utf8(env.grab_conf)));
    msg.set("items", std::move(items));
    // [grab]'s defaults as grab.conf has them now: a hand edit shows when Settings opens.
    msg.set("connection", connection_json(env.cfg.defaults));
    post(msg);
}

void App::post_host_keys(const Pending& p) const {
    Value msg = Value::make_object();
    msg.set("type", str("hostKeys"));
    msg.set("kind", str(p.kind == Pending::Kind::add ? "add" : p.kind == Pending::Kind::edit ? "edit" : "trust"));
    msg.set("name", str(p.server.name));
    msg.set("host", str(p.server.host));
    msg.set("port", num(p.server.port));
    // "changed": another key than the one trusted at that address, its rows one under the other (a "hash" of
    // "" where no key of that type is there) and the saved servers there, whose key trusting it replaces.
    const bool changed = p.check.is == key_check::Case::changed;
    msg.set("case", str(changed ? "changed" : "new"));
    if (changed) {
        Value rows = Value::make_array();
        for (const auto& r : key_check::rows(p.check)) {
            Value v = Value::make_object();
            v.set("trusted", Value::make_bool(r.trusted));
            v.set("type", str(r.type));
            v.set("hash", str(r.hash));
            v.set("same", Value::make_bool(r.same));
            rows.push(std::move(v));
        }
        msg.set("rows", std::move(rows));
        Value servers = Value::make_array();
        for (const auto& s : p.sharing) servers.push(str(s));
        msg.set("servers", std::move(servers));
    }
    Value prints = Value::make_array();
    for (const auto& f : p.keys.fingerprints) {
        Value v = Value::make_object();
        v.set("type", str(f.type));
        v.set("hash", str(f.hash));
        prints.push(std::move(v));
    }
    msg.set("fingerprints", std::move(prints));
    Value lines = Value::make_array();
    if (p.keys.fingerprints.empty()) {
        for (const auto& l : p.keys.lines) lines.push(str(l));
    }
    msg.set("lines", std::move(lines));
    // Read through a proxy, and one of them isn't pinned yet: compare them with the owner's.
    msg.set("note", str(p.note));
    post(msg);
}

void App::post_known_keys(const Pending& p, const std::string& text) const {
    Value msg = Value::make_object();
    msg.set("type", str("hostKeys"));
    msg.set("kind", str(p.kind == Pending::Kind::add ? "add" : p.kind == Pending::Kind::edit ? "edit" : "trust"));
    msg.set("name", str(p.server.name));
    msg.set("known", Value::make_bool(true));
    msg.set("said", str(text));
    msg.set("detail", str(key_check::beside_text(p.check)));
    post(msg);
}

void App::read_host_key(const std::string& name, const std::stop_token& stop) {
    auto env = load_env();
    if (!env) return settings_error(env.error());
    const auto list = server_ops::list_servers(*env);
    const auto it = std::ranges::find(list, name, &server_ops::ServerInfo::name);
    if (it == list.end()) return settings_error("no server called " + name);
    if (!it->error.empty()) return settings_error(it->error);
    // Refused for a server grab doesn't connect to, before anything dials; through its
    // proxy, if it has one.
    auto reach = server_ops::reach_for(*env, name);
    if (!reach) return settings_error(reach.error());
    auto stopped = pools_.stopped_by_key(it->host, it->port);
    auto read = server_ops::read_host_keys(*env, it->host, it->port, watch_reach(stop, it->host, it->port, *reach), *reach);
    SecureZeroMemory(reach->proxy.password.data(), reach->proxy.password.size());
    if (stop.stop_requested()) return post_cancelled();
    if (!read) return settings_error(read.error());
    Pending p;
    p.kind = Pending::Kind::trust;
    p.server.name = name;
    p.server.host = it->host;
    p.server.port = it->port;
    p.keys = std::move(read->keys);
    p.check = std::move(read->check);
    p.sharing = std::move(read->servers);
    if (p.check.is == key_check::Case::same) {
        // Written anew where a login couldn't use it as known_hosts had it; else nothing changes.
        const auto written = server_ops::trust_server(*env, name, p.keys);
        if (!written) return settings_error(written.error());
        if (*written) forget_server_previews(name);
        post_known_keys(p, key_check::checked_text(p.check));
        // The page may still show the card without its pin, which another grab made since: only it knows.
        post_servers(*env);
        for (const auto& other : let_again(it->host, it->port, std::move(stopped))) browse_again(other, false);
        return;
    }
    p.stopped = std::move(stopped);
    p.note = server_ops::fetch_note(env->known_hosts, it->host, it->port, p.keys, *reach);
    ask_trust(std::move(p), stop);
}

std::vector<std::string> App::let_again(const std::string& host, int port, std::vector<std::string> stopped) {
    for (auto& name : pools_.key_settled(host, port)) {
        if (!std::ranges::contains(stopped, name)) stopped.push_back(std::move(name));
    }
    for (const auto& name : stopped) preview_jobs_.forget_server(name);
    return stopped;
}

void App::servers_changed() {
    prune_lists();
    {
        // Asked again when Browse opens each (the page forgets them with the init below).
        std::scoped_lock lock(files_mutex_);
        accounts_.clear();
    }
    {
        // A Remove dropped the server's pins, an Add those an older grab's Remove left under its
        // name (server_ops): the list as the file has it now.
        std::scoped_lock lock(pins_mutex_);
        if (auto said = reload_pins(); !said.empty()) tell(std::move(said));
        post_pins(pins_, {});
    }
    {
        // The same for the save-to rules, and an Edit to another login dropped their login folder.
        std::scoped_lock lock(saveto_mutex_);
        saveto_left_.clear(); // a login folder kept for an Undo may be another account's now
        if (auto said = reload_saveto(); !said.empty()) tell(std::move(said));
        post_saveto({});
    }
    if (auto env = load_env()) post_servers(*env);
    host_.defer([this] { send_init(); }); // the search view's server list; state_ is UI-thread only
}

void App::save_server(const Value& msg) {
    const bool editing = bool_of(msg, "editing");
    servers::NewServer s;
    // Typed or pasted: one trim for the window and `grab server` (never for a password). A saved server's
    // name, an Edit's or the jump host's, comes as grab.conf has it, whatever it begins or ends with.
    s.name = server_ops::form_name(msg.string_of("name").value_or(""), editing);
    s.host = std::string(util::trim_typed(msg.string_of("host").value_or("")));
    s.user = std::string(util::trim_typed(msg.string_of("user").value_or("")));
    s.port = int_of(msg, "port");
    s.max_depth = int_of(msg, "depth");
    const std::string auth = msg.string_of("auth").value_or("password");
    s.auth = server_conf::parse_auth(auth).value_or(servers::Auth::password);
    if (s.auth == servers::Auth::key) s.key_file = std::string(util::trim_typed(msg.string_of("keyFile").value_or("")));
    if (const Value* roots = msg.find("roots"); roots != nullptr && roots->kind == Value::Kind::array) {
        for (const auto& r : roots->items) {
            if (r.kind == Value::Kind::string && !util::trim(r.str).empty()) {
                s.search_roots.push_back(normalize_root(r.str));
            }
        }
    }
    // Shared so the task below stays copyable; wiped whichever way this ends.
    auto secret = std::make_shared<Secret>(msg.string_of("secret").value_or(""));
    // The route, always given (PROXIES.md decision 5, as `grab server` asks it): directly, a proxy, or
    // "jump", another saved server as the jump host (JUMPHOSTS.md decision 4; "" none). The proxy's
    // password apart from `s`, which is copied around.
    const bool through = msg.string_of("proxyKind") == "jump";
    const std::string jump = through ? server_ops::form_name(msg.string_of("jump").value_or(""), true) : std::string();
    s.proxy = through ? std::optional(proxy::Proxy{}) : proxy_of(msg);
    s.jump = jump;
    // Used only as a jump host (decision 5), always given by the form.
    s.jump_only = bool_of(msg, "jumpOnly");
    auto proxy_secret = std::make_shared<Secret>(msg.string_of("proxySecret").value_or(""));
    if (!s.proxy || s.proxy->kind == proxy::Kind::none || s.proxy->user.empty()) proxy_secret->wipe(); // sent only with a user

    // Under its field: what is wrong there, a hint of what to do and the library's own text, if any.
    auto wrong = [this](const ssh::Problem& why) {
        Value v = Value::make_object();
        v.set("type", str("serverError"));
        v.set("field", str(why.field));
        v.set("message", str(why.what));
        if (!why.hint.empty()) v.set("hint", str(why.hint));
        if (!why.detail.empty()) v.set("detail", str(why.detail));
        post(v);
    };
    auto invalid = [wrong](const char* field, const std::string& message) { wrong({.what = message, .field = field}); };
    if (!editing) {
        if (auto why = servers::validate_name(s.name)) {
            const bool hidden = !local::hidden_character(s.name).empty();
            return wrong({.what = *why, .hint = hidden ? std::string(ssh::retype_hint) : std::string(), .field = "name"});
        }
    }
    if (!s.proxy) {
        return invalid("connect", "choose how grab connects to it: Directly, SOCKS5 proxy, HTTP proxy or Another server");
    }
    if (through && jump.empty()) return invalid("jump", "choose the server to go through");
    if (s.max_depth < 1 || s.max_depth > 64) return invalid("depth", "a number from 1 to 64");
    if (const int conns = int_of(msg, "connections"); conns != 0) { // 0 or missing: automatic
        if (conns < 1 || conns > 64) return invalid("connections", "a number from 1 to 64, or blank for automatic");
        s.max_connections = conns;
    }
    // The Connection group (SETTINGS.md 3.3), always given by the form: blank (null) leaves the
    // line out, so [grab]'s value applies, else grab's own. Seconds, whole.
    if (msg.find("bind") != nullptr) {
        servers::NewServer::ConnectKeys keys;
        if (const auto bind = msg.string_of("bind"); bind && !util::trim(*bind).empty()) keys.bind = std::string(util::trim(*bind));
        // The field's seconds (whole or to the millisecond, as grab.conf may hold them), null for
        // blank; nullopt when the form's field has none of those (said under it).
        auto seconds = [&](const char* field) -> std::optional<std::optional<std::chrono::milliseconds>> {
            const int least = std::string_view(field) == "ioTimeout" ? 1 : 0;
            const Value* v = msg.find(field);
            if (v == nullptr || v->kind == Value::Kind::null) return std::optional<std::chrono::milliseconds>{};
            if (v->kind != Value::Kind::number || !(v->number >= least && v->number <= 86400)) {
                invalid(field, least == 0 ? "a number of seconds from 0 (no limit) to 86400 (24 hours), or blank"
                                          : "a number of seconds from 1 to 86400 (24 hours), or blank");
                return std::nullopt;
            }
            return std::optional(std::chrono::milliseconds(std::llround(v->number * 1000)));
        };
        const auto connect = seconds("connectTimeout");
        if (!connect) return;
        const auto io = seconds("ioTimeout");
        if (!io) return;
        keys.connect_timeout = *connect;
        keys.io_timeout = *io;
        s.connect = keys;
        // A time the section holds in another form that means the same ("1m30s") stays as written.
    }
    // The checks grab.conf's details get everywhere (G5, G28), the proxy's password's length and
    // the Connection group's address included: after it is read, so a bad one is said under its field.
    // An Edit's user is compared with the saved one below: one left as it was isn't refused for a character
    // that doesn't show.
    if (auto problem = server_ops::check_server(WithProxyPassword(s, proxy_secret->value()).get(),
                                                editing ? std::string_view(s.user) : std::string_view())) {
        return wrong({.what = problem->why, .hint = problem->hint, .field = problem->field});
    }

    settings_task([this, editing, s, secret, proxy_secret, wrong, invalid](std::stop_token stop) {
        auto env = load_env();
        if (!env) return settings_error(env.error());
        Pending p;
        p.server = s;
        p.secret = std::move(*secret);
        p.proxy_secret = std::move(*proxy_secret);
        bool need_keys = true;
        if (editing) {
            p.kind = Pending::Kind::edit;
            const auto list = server_ops::list_servers(*env);
            auto it = std::ranges::find(list, s.name, &server_ops::ServerInfo::name);
            if (it == list.end()) return settings_error("no server called " + s.name);
            if (auto problem = server_ops::check_server(s, it->user)) {
                return wrong({.what = problem->why, .hint = problem->hint, .field = problem->field});
            }
            if (p.secret.empty() && server_ops::edit_needs_password(*it, s)) {
                const bool saved = it->error.empty() && it->auth == servers::Auth::password && it->secret_saved == true;
                return invalid("secret", saved ? "enter the password again for the new user, host or port"
                                               : "enter the password");
            }
            need_keys = server_ops::edit_needs_host_key(*it, s);
            p.moved = it->host != s.host || it->port != s.port || it->user != s.user;
        } else {
            p.kind = Pending::Kind::add;
            if (auto why = server_ops::name_taken(*env, s.name)) return invalid("name", *why);
            if (s.auth == servers::Auth::password && p.secret.empty()) return invalid("secret", "enter the password");
        }
        // Its key file, opened here with its passphrase: one that can't log in is said before the server is
        // asked anything (ADD-SERVER.md 5.2).
        if (auto why = server_ops::check_key(*env, s, p.secret.value())) return wrong(*why);
        // The jump host chosen, as the fetch through it and the save take it (JUMPHOSTS.md 3.11): a
        // saved server grab connects to, with no jump host of its own, its key trusted first.
        if (s.jump && !s.jump->empty()) {
            if (auto problem = server_ops::check_jump_field(*env, s.name, *s.jump)) {
                return invalid(problem->field.c_str(), problem->why);
            }
        }
        if (!need_keys) return apply_pending(std::move(p), stop);

        // The server's bind and connect time, through the jump host the form gives, or through the
        // proxy it gives with the password typed (else, for an Edit, the one saved for that very
        // proxy and user); refused for a server grab doesn't connect to (an inherited
        // RCLONE_SFTP_SOCKS_PROXY covers a new one too), before anything dials. An Edit sets an
        // unreadable store aside, so that doesn't stop its fetch.
        auto reach = server_ops::reach_for_save(*env, WithProxyPassword(p.server, p.proxy_secret.value()).get());
        if (!reach) return settings_error(reach.error());
        p.stopped = pools_.stopped_by_key(s.host, s.port);
        auto read = server_ops::read_host_keys(*env, s.host, s.port, watch_reach(stop, s.host, s.port, *reach), *reach);
        SecureZeroMemory(reach->proxy.password.data(), reach->proxy.password.size());
        if (stop.stop_requested()) return post_cancelled();
        if (!read) return settings_error(read.error());
        p.keys = std::move(read->keys);
        p.check = std::move(read->check);
        p.sharing = std::move(read->servers);
        // The key trusted there already: no question. (It is still read: this form saves first and tests after.)
        if (p.check.is == key_check::Case::same) {
            post_known_keys(p, key_check::same_text(p.sharing, s.host, s.port));
            return apply_pending(std::move(p), stop);
        }
        p.note = server_ops::fetch_note(env->known_hosts, s.host, s.port, p.keys, *reach);
        ask_trust(std::move(p), stop);
    });
}

ssh::Watch App::watch_reach(std::stop_token stop, const std::string& host, int port, const ssh::Reach& reach) const {
    std::string through;
    if (reach.jump) through = reach.jump->name;
    else if (reach.proxy.kind != proxy::Kind::none) through = std::format("the {} proxy", proxy::kind_name(reach.proxy.kind));
    // `address`: the one tried now, when the server's name has several.
    auto reaching = [this, host = std::string(host), port, through = std::move(through)](const std::string& address) {
        Value v = Value::make_object();
        v.set("type", str("serverReaching"));
        v.set("host", str(host));
        v.set("port", num(port));
        v.set("through", str(through));
        v.set("address", str(address));
        post(v);
    };
    reaching("");
    return ssh::Watch{.stop = std::move(stop), .trying = std::move(reaching)};
}

void App::post_cancelled(bool test) const {
    Value v = Value::make_object();
    v.set("type", str("serverCancelled"));
    v.set("test", Value::make_bool(test));
    post(v);
}

void App::ask_trust(Pending pending, const std::stop_token& stop) {
    // Under the lock cancel_pending takes after its stop: either it is seen here, or that one drops
    // what is kept here (the page then answers no to the keys it was sent).
    std::scoped_lock lock(settings_mutex_);
    if (stop.stop_requested()) return post_cancelled();
    post_host_keys(pending);
    pending_ = std::move(pending);
}

void App::apply_pending(Pending p, std::stop_token stop) {
    auto env = load_env();
    if (!env) return settings_error(env.error());
    // Plain into grab's store (encrypted there), and wiped here once handed over.
    std::optional<std::string> secret;
    if (!p.secret.empty()) secret = p.secret.value();
    p.secret.wipe();
    // The server's ceiling and route before this Save, for what grab learned of it (decision 1).
    std::optional<budget::Under> under_before;
    if (p.kind == Pending::Kind::edit) {
        const auto list = server_ops::list_servers(*env);
        if (const auto it = std::ranges::find(list, p.server.name, &server_ops::ServerInfo::name);
            it != list.end() && it->error.empty()) {
            under_before = server_ops::limit_under(*it);
        }
    }
    // The servers a changed key at that address had stopped: they go on once it is settled.
    std::vector<std::string> stopped = std::move(p.stopped);
    if (!p.keys.lines.empty()) {
        for (auto& name : pools_.stopped_by_key(p.server.host, p.server.port)) { // some while the dialog was open
            if (!std::ranges::contains(stopped, name)) stopped.push_back(std::move(name));
        }
    }
    std::expected<std::string, std::string> done; // a note to show, when it worked
    {
        // The proxy's password too, typed or not: empty keeps the one saved for the same proxy
        // and user.
        const WithProxyPassword wanted(p.server, p.proxy_secret.value());
        p.proxy_secret.wipe();
        switch (p.kind) {
        case Pending::Kind::add:
            done = server_ops::add_server(*env, wanted.get(), secret, p.keys);
            break;
        case Pending::Kind::edit:
            done = server_ops::update_server(*env, wanted.get(), secret,
                                             p.keys.lines.empty() ? std::nullopt : std::optional(p.keys));
            break;
        case Pending::Kind::trust:
            done = server_ops::trust_server(*env, p.server.name, p.keys).transform([](bool) { return std::string{}; });
            break;
        }
    }
    if (secret) std::fill(secret->begin(), secret->end(), '\0');
    if (!done) return settings_error(done.error());
    if (!done->empty()) settings_error(*done);
    // A new server starts with no Save to (server_ops dropped one left in gui.json under its name):
    // the window's copy goes too, or its next save would write it back, and the page's (SAVETO.md
    // 3.10; also after a `grab server remove` while the window ran, when no init said it).
    if (p.kind == Pending::Kind::add) {
        host_.defer([this, name = p.server.name] { drop_destination(name); });
    }
    // Its previews kept may be another server's files now, and a login that failed may work; a
    // server at another login also loses what grab learned for the old one (G122).
    if (p.moved) forget_server(p.server.name);
    else forget_server_previews(p.server.name);
    if (!p.keys.lines.empty()) stopped = let_again(p.server.host, p.server.port, std::move(stopped));
    // What grab learned of its connections stays through a Save that keeps its number and route;
    // another number (or route) drops it, so grab tries that one (decision 1).
    if (p.kind != Pending::Kind::trust) {
        if (auto now = load_env()) {
            const auto list = server_ops::list_servers(*now);
            if (const auto it = std::ranges::find(list, p.server.name, &server_ops::ServerInfo::name);
                it != list.end() && it->error.empty()) {
                limits_.saved(p.server.name, under_before, server_ops::limit_under(*it));
                report_limits();
            }
        }
    }

    Value v = Value::make_object();
    v.set("type", str("serverSaved"));
    v.set("name", str(p.server.name));
    post(v);
    servers_changed();
    // An Edit may have put right what Browse shows, also where its Test then failed or was stopped; and so may
    // a changed key's trust, for every server it had stopped. (A Test that worked asked for this one's.)
    const bool worked = test_server(p.server.name, stop);
    if (!worked && (p.kind == Pending::Kind::edit || std::ranges::contains(stopped, p.server.name))) {
        browse_again(p.server.name, false);
    }
    for (const auto& name : stopped) {
        if (name != p.server.name) browse_again(name, false);
    }
}

bool App::test_server(const std::string& name, std::stop_token stop) {
    auto env = load_env();
    if (!env) {
        settings_error(env.error());
        return false;
    }
    Value v = Value::make_object();
    v.set("type", str("serverTested"));
    v.set("name", str(name));
    // On a seat of the server's own connections, its login left there for Browse or the account
    // check (LIMITS.md decision 4).
    auto result = server_ops::test_connection(*env, name, stop, test_seat(name));
    if (stop.stop_requested()) {
        post_cancelled(true);
        return false;
    }
    // The test asked the find check again and saved its answer: the window's searches go by that
    // one now, not the one their pool kept. A login that works now also ends a failed login the
    // pool's hash check kept (a host key trusted since, an agent started since).
    if (result && result->grab_ok.value_or(false)) {
        pools_.forget_find_check(name);
        pools_.forget_hash_check(name);
        pools_.forget_login_failure(name);
    }
    if (!result) {
        v.set("ok", Value::make_bool(false));
        v.set("error", str(result.error()));
    } else {
        v.set("ok", Value::make_bool(result->ok()));
        // grab's login, how searches go ("with find (GNU find)"), and whether downloads can be
        // verified ("checksums: md5sum"); or why grab doesn't connect to it at all.
        v.set("grabOk", result->grab_ok ? Value::make_bool(*result->grab_ok) : Value{});
        v.set("grabError", str(result->grab_error));
        // What to check then, and the library's own text (the card's Details line).
        v.set("grabHint", str(result->grab_hint));
        // Its host key, or its jump host's, is what failed: the line goes once that key is settled.
        v.set("keyFailed", Value::make_bool(result->grab_kind == ssh::Kind::host_key_changed));
        v.set("grabDetail", str(result->grab_detail));
        v.set("unusable", str(result->unusable));
        v.set("grabSearch", str(result->grab_search));
        v.set("checksums", str(result->checksums));
        // The route the login went through (never a proxy's password): "the SOCKS5 proxy
        // 127.0.0.1:9050", or the jump host's name (JUMPHOSTS.md 3.11), also when it refused first.
        v.set("through", str(!result->jump.empty() ? result->jump : proxy::said(result->proxy)));
        // A server used only as a jump host (decision 5): its Test only logged in.
        v.set("loginOnly", Value::make_bool(result->login_only));
        // It logged in with nothing sent, as the server asks for none; and the search folder listed in place
        // of a home folder that can't be.
        if (result->without_password) v.set("withoutPassword", Value::make_bool(true));
        if (!result->listed.empty()) v.set("listed", str(result->listed));
        // What the server agreed to (decision 3): its key exchange, host key, cipher and MAC
        // ("" where the cipher carries its own integrity).
        if (!result->agreed.kex.empty()) {
            Value agreed = Value::make_object();
            agreed.set("kex", str(result->agreed.kex));
            agreed.set("hostKey", str(result->agreed.host_key));
            agreed.set("cipher", str(result->agreed.cipher));
            agreed.set("mac", str(result->agreed.mac));
            v.set("agreed", std::move(agreed));
        }
    }
    post(v);
    const bool worked = result && result->ok();
    if (worked) browse_again(name, true);
    return worked;
}

void App::cancel_pending() {
    if (settings_busy_) settings_thread_.request_stop(); // a host key scan, a Test: they end at once
    std::lock_guard lock(settings_mutex_);
    pending_.reset(); // wipes its secret
}

// ---- download queue -------------------------------------------------------------------------

void App::enqueue(const Value& msg) {
    const std::string dest = std::string(util::trim(msg.string_of("dest").value_or("")));
    const Value* groups = msg.find("groups");
    if (groups == nullptr || groups->kind != Value::Kind::array) return;
    // One spelling of Save to's or Download to…'s folder ("D:/x/" is D:\x\), for telling two
    // downloads into one place (G44).
    const auto dest_path = util::path_from_utf8(dest).lexically_normal();
    const auto answer = existing::parse(msg.string_of("existing").value_or(""));
    // Download to… (or "This time"): every pick into `dest` this once, whatever the rules.
    const bool once = bool_of(msg, "once");
    const auto banner = [&](std::string text) {
        Value v = Value::make_object();
        v.set("type", str("error"));
        v.set("message", str(std::move(text)));
        post(v);
    };
    // Each pick's folder, by the save-to rules as they are now (SAVETO.md 3.7): its rule's, else
    // `dest`. Picks that are part of a folder downloaded with them, or of one in the list, are left
    // out (`part_of`).
    const auto picks = picks_of(*groups);
    const auto plan = plan_for(picks, dest_path, once);
    // A GUI's working directory is arbitrary, so a relative folder would land somewhere
    // unexpected; insist on a full path where one is used.
    if ((once || plan.used_save_to) && !dest_path.is_absolute()) {
        return banner(std::format("\"{}\" is not a full folder path. Use something like "
                                  "C:\\Users\\you\\Downloads, or pick one with Browse.",
                                  dest));
    }
    // A folder on a drive that isn't there, or one that is a file: nothing is queued, never a
    // quiet fall back to Save to (the rows would fail with "cannot create" otherwise).
    {
        std::vector<saveto::Going> going;
        for (const auto& d : plan.picks) {
            if (d.part_of.empty()) going.push_back(saveto::Going{.folder = d.dest, .rule = d.rule, .rule_to = d.rule_to, .once = once});
        }
        if (auto why = saveto::unusable(going)) return banner(std::move(*why));
    }
    // The names these downloads take on this PC, as [grab] name_replace says now (each keeps them
    // while it is in the list, Item::mapping), or a row's in the list they join; numbered when
    // another row lands on the name. The question, the space count and the rows go by these.
    const auto placed = placements_for(picks, plan);
    // A different file already there for some of it: nothing is queued until the user chose.
    if (!answer) {
        std::size_t count = 0;
        const auto found = conflicts_for(*groups, placed, 5, count);
        if (count > 0) {
            Value v = Value::make_object();
            v.set("type", str("existing"));
            v.set("ask", asked_json(found, count));
            post(v);
            return;
        }
    }
    const bool force = bool_of(msg, "force");

    // Free space, per drive: what this selection still needs there, with what the downloads
    // already queued there still need (partial files fill in as data arrives).
    if (!force) {
        const auto needs = needed_for(*groups, placed);
        std::vector<space::Need> pending;
        {
            std::lock_guard lock(mutex_);
            for (const auto& i : items_) {
                if (is_up(*i)) continue; // nothing of it lands here
                if (i->status == Status::queued || i->status == Status::running || i->status == Status::paused) {
                    pending.push_back(space::Need{.folder = i->dest, .bytes = i->total > i->bytes ? i->total - i->bytes : 0, .partial = false});
                }
            }
        }
        if (const auto shorts = space::short_drives(space::Needs{.picks = needs, .queued = pending}, space::real_disk()); !shorts.empty()) {
            // The first short drive as the dialog showed one before rules, and every short one.
            const space::Short& first = shorts.front();
            Value v = Value::make_object();
            v.set("type", str("spaceShort"));
            v.set("drive", str(first.drive));
            v.set("need", num(static_cast<double>(first.need)));
            v.set("queued", num(static_cast<double>(first.queued)));
            v.set("free", num(static_cast<double>(first.free)));
            if (first.partial) v.set("partial", Value::make_bool(true));
            Value drives = Value::make_array();
            for (const auto& s : shorts) {
                Value d = Value::make_object();
                d.set("drive", str(s.drive));
                d.set("need", num(static_cast<double>(s.need)));
                d.set("queued", num(static_cast<double>(s.queued)));
                d.set("free", num(static_cast<double>(s.free)));
                if (s.partial) d.set("partial", Value::make_bool(true));
                drives.push(std::move(d));
            }
            v.set("drives", std::move(drives));
            post(v);
            return;
        }
    }

    // The answer goes for the items whose differing files the question showed in full; any other
    // asks once it finds some, after its folder is listed (review G26).
    std::set<std::pair<std::string, std::string>> covered;
    if (answer) {
        std::size_t count = 0;
        [[maybe_unused]] const auto none_shown = conflicts_for(*groups, placed, 0, count, &covered);
    }
    // Save to is remembered for the picker's choice (a server, or '*' All servers: never each
    // pick's server, 3.10) when a pick went there; a rule's folder or Download to… never changes it.
    const std::string remember_as = msg.string_of("rememberAs").value_or("");
    bool remember = !once && plan.used_save_to && !remember_as.empty();
    if (remember && remember_as != "*") {
        const auto cfg = load_grab_config(config_path_);
        remember = cfg && std::ranges::any_of(cfg->listed(), [&](const RemoteSettings* r) { return r->name == remember_as; });
    }
    std::vector<std::pair<std::string, std::string>> left_out; // (name, the folder it is part of)
    {
        std::lock_guard lock(mutex_);
        if (remember) state_.destinations[remember_as] = dest;
        std::size_t k = 0; // the pick's index, as picks_of counts them
        for (const auto& group : groups->items) {
            const std::string remote = group.string_of("remote").value_or("");
            const Value* items = group.find("items");
            if (remote.empty() || items == nullptr || items->kind != Value::Kind::array) continue;
            state_.last_remote = remote;
            for (const auto& it : items->items) {
                auto path = it.string_of("path");
                if (!path || !has_name(*path)) continue; // "/": it would land in the Save-to folder itself (G15)
                const auto& planned = plan.picks[k++];
                if (!planned.part_of.empty()) {
                    left_out.emplace_back(it.string_of("name").value_or(remote_basename(*path)), planned.part_of);
                    continue;
                }
                const auto at = placed.find({remote, *path, mode_of(group) == Mode::folder});
                if (at == placed.end()) continue;
                auto item = std::make_shared<Item>();
                item->id = next_id_++;
                item->remote = remote;
                item->mode = mode_of(group);
                item->path = *path;
                item->name = it.string_of("name").value_or(*path);
                item->dest = at->second.dest;
                item->dir_is_dest = item->mode == Mode::folder && at->second.dir_is_dest;
                item->rule = at->second.rule;
                item->space_ok = force;
                item->existing = answer && covered.contains({remote, *path}) ? *answer : existing::Choice::ask;
                if (const Value* size = it.find("size"); size && size->kind == Value::Kind::number) {
                    item->total = static_cast<std::uint64_t>(size->number);
                }
                item->mapping = at->second.placed.mapping;
                item->local_name = at->second.placed.local_name;
                // Already in the queue for the same place (the page lets a failed row's file through,
                // and spells a folder its own way): no second row sharing its partial download; a
                // failed one starts again from it, with this answer (review G134).
                if (const auto twin = twin_of(*item)) {
                    if (twin->status == Status::failed) {
                        twin->existing = item->existing;
                        twin->space_ok = force;
                        requeue(*twin);
                    }
                    continue;
                }
                items_.push_back(std::move(item));
            }
        }
    }
    save_state();
    wake_.notify_all();
    request_save();
    queue_changed_ = true;
    flush();
    // "Not queued twice: ep08.mkv is part of Lioness S03." (the rest was queued).
    if (!left_out.empty()) banner(saveto::part_of_text(left_out));
}

std::vector<saveto::Pick> App::picks_of(const Value& groups) {
    std::vector<saveto::Pick> picks;
    for (const auto& group : groups.items) {
        const std::string remote = group.string_of("remote").value_or("");
        const Value* items = group.find("items");
        if (remote.empty() || items == nullptr || items->kind != Value::Kind::array) continue;
        const bool folder = mode_of(group) == Mode::folder;
        for (const auto& it : items->items) {
            auto path = it.string_of("path");
            if (!path || !has_name(*path)) continue;
            picks.push_back(saveto::Pick{.server = remote, .path = std::move(*path), .folder = folder});
        }
    }
    return picks;
}

saveto::Plan App::plan_for(const std::vector<saveto::Pick>& picks, const std::filesystem::path& dest, bool once) {
    saveto::Rules rules;
    if (!once) {
        std::scoped_lock lock(saveto_mutex_);
        rules = saveto_;
    }
    saveto::Request r{.dest = dest, .once = once, .rules = &rules, .homes = {}, .mapping = current_mapping(), .live = {}, .holders = {}};
    {
        // The login folders Browse learned this session, which the rules match by before the kept ones.
        std::scoped_lock lock(files_mutex_);
        for (const auto& p : picks) {
            if (const auto it = accounts_.find(p.server); it != accounts_.end() && !it->second.home.empty()) {
                r.homes.emplace(p.server, it->second.home);
            }
        }
    }
    {
        std::scoped_lock lock(mutex_);
        for (const auto& o : items_) {
            if (is_up(*o) || o->status == Status::done || o->status == Status::cancelled) continue;
            r.live.push_back(row_of(*o));
            // A folder download that will still fetch: a pick inside it isn't queued twice. Not one that
            // failed (it fetches nothing until Retry), and not its files it won't fetch.
            const bool fetching = o->status == Status::queued || o->status == Status::running || o->status == Status::paused;
            if (o->mode != Mode::folder || !fetching) continue;
            saveto::Holder h{.row = r.live.back(), .not_fetched = {}};
            for (const auto& f : o->tree.files) {
                if (f.status == folder::State::skipped || f.status == folder::State::failed) h.not_fetched.push_back(f.path);
            }
            r.holders.push_back(std::move(h));
        }
    }
    return saveto::plan(picks, r);
}

App::Placements App::placements_for(const std::vector<saveto::Pick>& picks, const saveto::Plan& plan) {
    Placements placed;
    std::scoped_lock lock(mutex_);
    std::vector<queue_row::Row> live;
    for (const auto& o : items_) {
        if (!is_up(*o) && o->status != Status::done && o->status != Status::cancelled) live.push_back(row_of(*o));
    }
    for (std::size_t k = 0; k < picks.size(); ++k) {
        const auto& p = picks[k];
        const auto& d = plan.picks[k];
        if (!d.part_of.empty() || placed.contains({p.server, p.path, p.folder})) continue;
        auto row = queue_row::Row{.direction = queue_row::Direction::down,
                                  .folder = p.folder,
                                  .server = p.server,
                                  .path = p.path,
                                  .dest = d.dest,
                                  .local_name = {},
                                  .source = {},
                                  .mapping = d.mapping,
                                  .dir_is_dest = p.folder && d.dir_is_dest};
        const auto at = queue_row::place(row, live);
        row.mapping = at.mapping;
        row.local_name = at.local_name;
        if (!at.twin) live.push_back(std::move(row)); // the next picks see its name taken
        placed.emplace(std::tuple{p.server, p.path, p.folder},
                       Placement{.placed = at, .dest = d.dest, .dir_is_dest = p.folder && d.dir_is_dest, .rule = d.rule});
    }
    return placed;
}

std::optional<queue_row::Row> App::placed_row(const Placements& placed, const std::string& remote, const std::string& path,
                                              bool folder) {
    const auto at = placed.find({remote, path, folder});
    if (at == placed.end()) return std::nullopt;
    return queue_row::Row{.direction = queue_row::Direction::down,
                          .folder = folder,
                          .server = remote,
                          .path = path,
                          .dest = at->second.dest,
                          .local_name = at->second.placed.local_name,
                          .source = {},
                          .mapping = at->second.placed.mapping,
                          .dir_is_dest = at->second.dir_is_dest};
}

std::vector<space::Need> App::needed_for(const Value& groups, const Placements& placed) {
    std::vector<space::Need> needs;
    for (const auto& group : groups.items) {
        const std::string remote = group.string_of("remote").value_or("");
        const Value* items = group.find("items");
        if (items == nullptr || items->kind != Value::Kind::array) continue;
        const bool folders = mode_of(group) == Mode::folder;
        std::optional<ListView> view; // the server's list, for folders' sizes
        for (const auto& it : items->items) {
            const auto path = it.string_of("path");
            if (!path) continue;
            const auto row = placed_row(placed, remote, *path, folders);
            if (!row) continue; // not queued
            space::Need need{.folder = row->dest, .bytes = 0, .partial = false};
            if (!folders) {
                const Value* size = it.find("size");
                if (size == nullptr || size->kind != Value::Kind::number) {
                    need.partial = true;
                } else {
                    need.bytes = space::still_needed(queue_row::local_of(*row), *path, static_cast<std::uint64_t>(size->number));
                }
                needs.push_back(std::move(need));
                continue;
            }
            if (!view) {
                auto ctx = engine::load_context(config_path_, remote, false);
                view = ctx ? list_view(remote, *ctx) : ListView{};
            }
            if (!view->index) {
                need.partial = true; // no list: the folder checks once it is listed
                needs.push_back(std::move(need));
                continue;
            }
            const auto below = view->index->below(*path);
            if (!below.complete) need.partial = true;
            // Files already there count only when the folder was downloaded before.
            const auto folder_dir = queue_row::local_of(*row);
            std::error_code ec;
            const bool started = std::filesystem::exists(folder_dir, ec);
            for (const auto* e : below.files) {
                const auto size = e->size.value_or(0);
                if (!started) {
                    need.bytes += size;
                    continue;
                }
                std::string_view rel = e->path;
                rel.remove_prefix(std::min(rel.size(), path->size()));
                while (rel.starts_with('/')) rel.remove_prefix(1);
                need.bytes += space::still_needed(folder_dir / local::relative(rel, row->mapping), e->path, size);
            }
            needs.push_back(std::move(need));
        }
    }
    return needs;
}

void App::pause_items(int id) {
    stopped_by_user_ = true; // the queue's end this leads to is the user's, not one by itself (3.12)
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (id != 0 && item->id != id) continue;
            stop_after(*item, StopReason::pause);
            if (item->status == Status::queued) {
                item->status = Status::paused;
            } else if (item->status == Status::running && item->stop_reason == StopReason::none) {
                item->stop_reason = StopReason::pause; // run_item marks it paused once stopped
                item->resume_mark = false;
                item->stop.request_stop();
            }
        }
    }
    request_save();
    dirty_ = true;
    flush();
}

std::vector<App::Asked> App::conflicts_for(const Value& groups, const Placements& placed, std::size_t shown, std::size_t& count,
                                           std::set<std::pair<std::string, std::string>>* covered) {
    std::vector<Asked> found;
    count = 0;
    // The picks go to more than one folder (save-to rules): each file says which.
    std::vector<std::filesystem::path> dests;
    dests.reserve(placed.size());
    for (const auto& [at, p] : placed) dests.push_back(p.dest);
    const bool several = saveto::several_folders(dests);
    auto add = [&](const std::filesystem::path& local, std::string name, std::uint64_t size,
                   std::optional<std::int64_t> modified, const std::filesystem::path& folder) {
        if (!existing::differs(local, size, seconds_to_ns(modified))) return;
        if (++count > shown) return;
        if (const auto mine = existing::local_file(local)) {
            found.push_back(Asked{.name = std::move(name),
                                  .size = size,
                                  .modified = modified,
                                  .mine = *mine,
                                  .kind = {},
                                  .index = 0,
                                  .folder = several ? util::path_to_utf8(folder) : std::string()});
        }
    };
    for (const auto& group : groups.items) {
        const std::string remote = group.string_of("remote").value_or("");
        const Value* items = group.find("items");
        if (items == nullptr || items->kind != Value::Kind::array) continue;
        const bool folders = mode_of(group) == Mode::folder;
        std::optional<ListView> view; // the server's list, for folders' files
        for (const auto& it : items->items) {
            const auto path = it.string_of("path");
            if (!path) continue;
            const auto row = placed_row(placed, remote, *path, folders);
            if (!row) continue; // not queued
            if (!folders) {
                const Value* size = it.find("size");
                if (size == nullptr || size->kind != Value::Kind::number) continue;
                const Value* modified = it.find("modified");
                const auto target = queue_row::local_of(*row);
                const auto before = count;
                add(target, util::path_to_utf8(target.filename()), static_cast<std::uint64_t>(size->number),
                    modified != nullptr && modified->kind == Value::Kind::number
                        ? std::optional(static_cast<std::int64_t>(modified->number))
                        : std::nullopt,
                    row->dest);
                if (covered != nullptr && count > before) covered->emplace(remote, *path);
                continue;
            }
            // A folder's files, when it was downloaded here before and the list holds them; a
            // deeper one asks once it is listed.
            const auto folder_dir = queue_row::local_of(*row);
            std::error_code ec;
            if (!std::filesystem::is_directory(folder_dir, ec)) continue;
            if (!view) {
                auto ctx = engine::load_context(config_path_, remote, false);
                view = ctx ? list_view(remote, *ctx) : ListView{};
            }
            if (!view->index) continue;
            // A drive's root (a save-to rule's own folder into E:\) has no name: the server folder's.
            std::string folder_name = util::path_to_utf8(folder_dir.filename());
            if (folder_name.empty()) folder_name = remote_basename(*path);
            const auto below = view->index->below(*path);
            const auto before = count;
            for (const auto* e : below.files) {
                std::string_view rel = e->path;
                rel.remove_prefix(std::min(rel.size(), path->size()));
                while (rel.starts_with('/')) rel.remove_prefix(1);
                add(folder_dir / local::relative(rel, row->mapping), folder_name + "/" + std::string(rel), e->size.value_or(0),
                    e->modified, row->dest);
            }
            // Only a folder the list holds completely had all of its differing files counted.
            if (covered != nullptr && count > before && below.complete) covered->emplace(remote, *path);
        }
    }
    return found;
}

void App::resolve_existing(int id, const Value& msg) {
    const std::string said = msg.string_of("choice").value_or("");
    // An upload's answer: its own choices (upload_existing.hpp), for all and per file.
    const auto up_choice = upload::parse_existing(said);
    const auto own = own_choices(msg);
    const bool always = bool_of(msg, "always");
    const auto down_choice = existing::parse(said);
    bool saved_setting = false;
    if (bool_of(msg, "move")) {
        // When done's Move found its name taken in the target (section 9): the answer is for that Move
        // only, and it goes to its turn with it.
        if (!down_choice || *down_choice == existing::Choice::ask) return;
        {
            std::lock_guard lock(mutex_);
            for (auto& item : items_) {
                if (item->id != id) continue;
                AfterRun& r = item->after_run;
                if (r.stage != after_done::Stage::paused || r.ask.empty()) continue;
                r.existing = *down_choice;
                r.ask.clear();
                r.error.clear();
                r.restart = false;
                r.back = false;
                r.stage = after_done::Stage::turn;
                r.turn = next_move_turn_++;
            }
        }
        move_wake_.notify_all();
        request_save();
        dirty_ = true;
        flush();
        return;
    }
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (item->id != id || item->status != Status::paused) continue;
            if (is_up(*item)) {
                if (!queue_row::allows(item->direction, queue_row::Act::resolve_server_existing)) continue;
                if (!up_choice || *up_choice == upload::Existing::ask || item->asked.empty()) continue;
                resolve_upload(*item, *up_choice, own, always);
                saved_setting = always;
                continue;
            }
            if (!down_choice || !queue_row::allows(item->direction, queue_row::Act::resolve_existing)) continue;
            item->existing = *down_choice;
            item->asked.clear();
            item->asked_count = 0;
            item->note.clear();
            item->waiting.clear();
            item->status = Status::queued;
        }
    }
    if (saved_setting) set_upload_existing(*up_choice);
    wake_.notify_all();
    request_save();
    dirty_ = true;
    flush();
}

void App::resolve_upload(Item& item, upload::Existing all, const std::map<std::size_t, upload::Existing>& own, bool always) {
    if (item.mode == Mode::folder) {
        // By the files' places in the question's list, as the page names them.
        std::map<std::size_t, upload::Existing> by_index;
        for (const auto& [at, choice] : own) {
            if (at < item.asked.size()) by_index[item.asked[at].index] = choice;
        }
        // "Always do this": the upload's own for files that turn up there later too.
        if (always) item.up_existing = all;
        upload::answer(upload_job(item), item.tree, all, by_index);
        refresh_folder(item);
        // Keep both gave some a numbered name: the page's rows show it.
        item.names = std::make_shared<const queue_view::Names>(queue_view::names_of(item.tree.files));
        item.gen = next_gen_++;
        item.touched = true;
    } else {
        const auto it = own.find(0);
        item.up_existing = it != own.end() ? it->second : all;
    }
    item.asked.clear();
    item.asked_count = 0;
    item.asked_taken = {};
    item.note.clear();
    item.waiting.clear();
    item.status = Status::queued;
}

void App::ask_upload(Item& item, std::vector<Asked> asked, std::size_t count, const upload::Taken& taken) {
    item.asked = std::move(asked);
    item.asked_count = count;
    item.asked_taken = taken;
    item.status = Status::paused;
    item.error.clear();
    item.speed = 0;
    item.eta.reset();
    item.connections = 0;
    item.waiting = count == 1 ? std::format("A file of that name is already on {}. Resume to choose: replace it, skip it or keep both.",
                                            item.remote)
                              : std::format("{} files of those names are already on {}. Resume to choose: replace, skip or keep both.",
                                            count, item.remote);
}

Value App::asked_json(const std::vector<Asked>& asked, std::size_t count, const upload::Taken* taken) {
    auto time = [](std::optional<std::int64_t> t) { return t ? num(static_cast<double>(*t)) : Value{}; };
    Value files = Value::make_array();
    for (const auto& a : asked) {
        Value f = Value::make_object();
        f.set("name", str(a.name));
        f.set("size", num(static_cast<double>(a.size)));
        f.set("modified", time(a.modified));
        f.set("mineSize", num(static_cast<double>(a.mine.size)));
        f.set("mineModified", time(a.mine.modified));
        if (!a.kind.empty()) f.set("kind", str(a.kind));
        if (!a.folder.empty()) f.set("folder", str(a.folder));
        files.push(std::move(f));
    }
    Value v = Value::make_object();
    v.set("count", num(static_cast<double>(count)));
    v.set("files", std::move(files));
    if (taken != nullptr) {
        v.set("same", num(static_cast<double>(taken->same)));
        v.set("newer", num(static_cast<double>(taken->newer)));
        v.set("older", num(static_cast<double>(taken->older)));
        v.set("differs", num(static_cast<double>(taken->differs)));
        v.set("folders", num(static_cast<double>(taken->folders)));
    }
    return v;
}

std::filesystem::path App::item_target(const Item& item) { return queue_row::local_of(row_of(item)); }

// A folder download's directory: DEST\<its name by its mapping>, or its numbered name; a save-to
// rule's own folder DEST itself.
std::filesystem::path App::item_dir(const Item& item) {
    if (item.dir_is_dest) return item.dest;
    return item.local_name.empty() ? folder::local_dir(item.dest, item.path, item.mapping) : item.dest / item.local_name;
}

queue_row::Row App::row_of(const Item& item) {
    return queue_row::Row{.direction = item.direction,
                          .folder = item.mode == Mode::folder,
                          .server = item.remote,
                          .path = item.path,
                          .dest = item.dest,
                          .local_name = item.local_name,
                          .source = item.source,
                          .mapping = item.mapping,
                          .dir_is_dest = item.dir_is_dest};
}

void App::resume_items(int id) {
    bool moves = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            // When done's Move paused (section 9), and what of it waited since a restart.
            if ((id == 0 || item->id == id) && !is_up(*item) && resume_after(*item)) moves = true;
            if ((id == 0 || item->id == id) && item->status == Status::paused && (id != 0 || item->asked.empty())) {
                item->status = Status::queued;
                item->note.clear();
                item->waiting.clear();
                folder::resume_paused(item->tree); // a folder's Resume covers its files paused one by one too
                item->touched = true;
            }
        }
    }
    if (moves) move_wake_.notify_all();
    wake_.notify_all();
    request_save();
    dirty_ = true;
    flush();
}

void App::cancel_items(int id) {
    struct Discard {
        std::filesystem::path target;
        std::string path;
        std::string server;
    };
    std::vector<Discard> discard; // partial downloads not running now
    std::vector<std::shared_ptr<Item>> uploads; // and uploads: what they left on the server
    std::vector<after_done::Notice> said; // the "Downloaded" notifications cancelled Moves kept
    stopped_by_user_ = true; // as pause_items
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (id != 0 && item->id != id) continue;
            stop_after(*item, StopReason::cancel);
            if (item->status == Status::queued || item->status == Status::paused || item->status == Status::failed) {
                item->status = Status::cancelled;
                item->speed = 0;
                item->eta.reset();
                // An upload's are on its server, never on this PC (queue_row::undo_of).
                if (queue_row::undo_of(row_of(*item)) == queue_row::Act::discard_server) {
                    uploads.push_back(item);
                    continue;
                }
                // Not while another row for the same file into the same place goes on from it (G134),
                // nor while a folder row holding the file does (save-to rules).
                if (twin_of(*item)) continue;
                if (item->mode == Mode::file) {
                    if (written_by_another(*item, item_target(*item))) continue;
                    discard.push_back({.target = item_target(*item), .path = item->path, .server = item->remote});
                } else {
                    discard_folder_partials(*item); // finished files stay
                }
            } else if (item->status == Status::running) {
                item->stop_reason = StopReason::cancel;
                item->stop.request_stop();
            }
        }
        said = std::exchange(after_said_, {});
    }
    send_notices(said);
    for (const auto& d : discard) fetch::discard(d.target, d.path, {}, rclone_remote_of(d.server));
    for (const auto& item : uploads) discard_upload(item);
    request_save();
    dirty_ = true;
    flush();
}

void App::retry_items(const std::vector<int>& ids) {
    const std::set<int> chosen(ids.begin(), ids.end());
    const auto retried = [&](const Item& item) {
        return chosen.contains(item.id) && (item.status == Status::failed || item.status == Status::cancelled);
    };
    // Before a row is queued: a worker takes it at once, and must find the refusal gone.
    std::set<std::string> servers;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& item : items_) {
            if (retried(*item)) servers.insert(item->remote);
        }
    }
    for (const auto& server : servers) pools_.try_again(server);
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (retried(*item)) requeue(*item);
        }
    }
    wake_.notify_all();
    request_save();
    dirty_ = true;
    flush();
}

void App::requeue(Item& item) {
    // A failed file download continues from its partial file; a cancelled one's was deleted, so
    // it starts over.
    const bool cancelled = item.status == Status::cancelled;
    item.status = Status::queued;
    item.error.clear();
    item.note.clear(); // the last run's, which a retried, then paused row showed again
    item.waiting.clear();
    if (is_up(item)) {
        if (item.mode == Mode::folder) {
            folder::retry_files(item.tree, cancelled);
            // After a cancel the server is looked at again: what the cancel removed is made again.
            if (cancelled) item.tree.looked = false;
            item.touched = true;
        } else if (!upload::saved_progress(records_dir_, item.remote, item.path)) {
            item.bytes = 0;
        }
        if (cancelled) adopt_leftovers(item);
    } else if (item.mode == Mode::folder) {
        folder::retry_files(item.tree, cancelled); // after a cancel, everything not finished
        item.touched = true;
    } else if (!fetch::saved_progress(item_target(item), item.path, {}, rclone_remote_of(item.remote))) {
        item.bytes = 0;
    }
    item.speed = 0;
    item.eta.reset();
}

void App::auto_retry_tick() {
    std::vector<int> due;
    bool waiting = false;
    {
        std::lock_guard lock(mutex_);
        if (!auto_retry_.any()) return;
        // The rows as they are now: one the user retried, paused, cancelled or removed is no
        // longer the schedule's. A try that ended (done, failed) is worker_loop's to count, which
        // it does under this lock once the run is over: left alone here.
        for (const int id : auto_retry_.ids()) {
            const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
            const bool waits = auto_retry_.waiting(id).has_value();
            if (it == items_.end() || (waits ? (*it)->status != Status::failed
                                             : (*it)->status == Status::paused || (*it)->status == Status::cancelled)) {
                auto_retry_.forget(id);
            }
        }
        due = auto_retry_.due(auto_retry::Clock::now());
        for (const int id : due) {
            const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
            if (it == items_.end()) continue;
            Item& item = **it;
            // A listed folder: only its files that failed by their connection; the others keep
            // their errors (a file gone, a permission refused) and wait for Retry.
            if (item.mode == Mode::folder && item.tree.listed) {
                folder::retry_connection_files(item.tree);
                item.status = Status::queued;
                item.error.clear();
                item.note.clear();
                item.waiting.clear();
                item.speed = 0;
                item.eta.reset();
                item.touched = true;
            } else {
                requeue(item);
            }
        }
        waiting = auto_retry_.any();
    }
    // Its row's "trying again in N min" follows the clock (flush sends only rows that changed).
    if (waiting || !due.empty()) dirty_ = true;
    if (due.empty()) return;
    wake_.notify_all();
    request_save();
}

void App::stop_auto_retry(int id) {
    stopped_by_user_ = true; // as pause_items: a wait the user ended
    {
        std::lock_guard lock(mutex_);
        if (!auto_retry_.waiting(id)) return;
        auto_retry_.forget(id);
    }
    dirty_ = true;
    flush();
}

// ---- the queue's end (AFTER-DOWNLOAD.md part B) -------------------------------------------------

bool App::busy() const { return keeps_running(tray_status()) || update_.state == "running"; }

App::WhenDone App::when_done() const {
    return WhenDone{.action = queue_end_.action,
                    .counting = queue_end_.countdown ? std::optional(queue_end_.countdown->action) : std::nullopt,
                    .seconds = queue_end::seconds_left(queue_end_, queue_end::Clock::now()).value_or(0),
                    .started = false,
                    .summary = summary_,
                    .error = {}};
}

power::Offers App::power_offers(bool look_again) {
    if (look_again) caps_.others = power::others_signed_in();
    return power::offers(caps_);
}

Value App::power_json() const {
    const auto offers = power::offers(caps_);
    Value v = Value::make_object();
    for (const auto a : {queue_end::Action::sleep, queue_end::Action::hibernate, queue_end::Action::shutdown}) {
        const auto o = power::offer(offers, a);
        Value e = Value::make_object();
        e.set("offered", Value::make_bool(o.offered));
        e.set("ready", Value::make_bool(o.ready));
        if (!o.why.empty()) e.set("why", str(o.why));
        v.set(std::string(queue_end::name(a)), std::move(e));
    }
    return v;
}

queue_end::Summary App::summary_now() {
    queue_end::Summary s{.downloaded = 0, .uploaded = 0, .failed = 0, .streaming = false, .waiting_answer = 0};
    {
        std::scoped_lock lock(mutex_);
        for (const auto& i : items_) {
            if (i->status == Status::done && is_up(*i)) ++s.uploaded;
            else if (i->status == Status::done) ++s.downloaded;
            else if (i->status == Status::failed) ++s.failed;
            else if (i->status == Status::paused && !i->asked.empty()) ++s.waiting_answer;
        }
    }
    // Play doesn't hold the end (a stream can sit paused for hours): the countdown says it streams.
    s.streaming = play_streaming();
    return s;
}

bool App::play_streaming() {
    if (play_server_.streaming()) return true;
    std::scoped_lock lock(play_mutex_);
    return play_next_.has_value() || play_job_.has_value(); // asked for, or preparing (no stream yet)
}

json::Value App::when_done_json(const std::string& error) const {
    const auto w = when_done();
    Value v = Value::make_object();
    v.set("action", str(std::string(queue_end::name(w.action))));
    v.set("power", power_json());
    if (w.counting && queue_end_.countdown) {
        Value c = Value::make_object();
        c.set("action", str(std::string(queue_end::name(*w.counting))));
        c.set("left", num(w.seconds));
        // Its own length: a change in Settings meanwhile is the next countdown's.
        c.set("of", num(static_cast<double>(queue_end_.countdown->length().count())));
        const auto ends = std::chrono::duration_cast<std::chrono::milliseconds>(queue_end_.countdown->ends.time_since_epoch());
        c.set("endsAt", num(static_cast<double>(ends.count())));
        c.set("downloaded", num(summary_.downloaded));
        c.set("uploaded", num(summary_.uploaded));
        c.set("failed", num(summary_.failed));
        Value notes = Value::make_array();
        for (const auto& n : queue_end::notes(summary_)) notes.push(str(n));
        c.set("notes", std::move(notes));
        v.set("countdown", std::move(c));
    }
    if (!error.empty()) v.set("error", str(error));
    return v;
}

void App::post_when_done(const std::string& error, bool tell) {
    Value v = when_done_json(error);
    v.set("type", str("whenDone"));
    post(v);
    if (tell && host_.when_done) {
        auto w = when_done();
        w.error = error;
        host_.when_done(w);
    }
}

void App::queue_end_tick() {
    // busy() followed: Local\grab-busy (3.12) now, the host's keep-awake (3.16) after the step, which
    // may start or stop a countdown with it: the host then sees both at once (awake_reason).
    const bool was = busy_;
    if (const bool now = busy(); now != busy_) {
        busy_ = now;
        busy_mark_.hold(busy_);
    }
    queue_end_step();
    if (busy_ != was && host_.busy_changed) host_.busy_changed(busy_);
}

std::wstring App::awake_reason() const {
    return power::awake_reason(state_.keep_awake, busy_,
                               queue_end_.countdown ? std::optional(queue_end_.countdown->action) : std::nullopt);
}

void App::queue_end_step() {
    // Another grab is asked only while one is armed and this one isn't busy (it holds no handle then).
    const bool armed = queue_end_.action != queue_end::Action::none;
    const queue_end::Inputs in{.busy = busy_,
                               .other_busy = armed && !busy_ && busy_mark_.other(),
                               .ended_by_itself = ended_by_itself_.exchange(false),
                               .by_user = stopped_by_user_.exchange(false)};
    const auto step = queue_end::step(queue_end_, in, queue_end::Clock::now());
    const std::string what(queue_end::name(step.action));
    switch (step.did) {
    case queue_end::Did::nothing:
        if (queue_end_.countdown) {
            summary_.streaming = play_streaming(); // a player closed or opened meanwhile: the note follows
            post_when_done({}, false);             // each second of it, for the page
        }
        return;
    case queue_end::Did::started: {
        // Shut down is looked at again as it would start (3.13): it would end someone else's session.
        if (step.action == queue_end::Action::shutdown && power::others_signed_in()) {
            queue_end::cancel(queue_end_);
            caps_.others = true;
            log::write("queue", {"ended", what, "not done: someone else is signed in"});
            post_when_done(std::string(power::someone_else_words));
            return;
        }
        summary_ = summary_now();
        log::write("queue", {"ended", what, std::format("counting down {} s", queue_end_.length.count())});
        post_when_done({}, false);
        if (host_.when_done) {
            auto w = when_done();
            w.started = true;
            host_.when_done(w);
        }
        return;
    }
    case queue_end::Did::stopped:
        log::write("queue", {"countdown stopped", what, "the queue is busy again"});
        post_when_done();
        return;
    case queue_end::Did::dropped:
        log::write("queue", {"dropped", what, "the steps were more than 10 s apart (the PC slept, or the clock moved): the choice is off"});
        post_when_done();
        return;
    case queue_end::Did::act: act_now(step.action); return;
    }
}

void App::act_now(queue_end::Action a) {
    // "queue ended; sleeping (chosen at 23:10)" (3.15).
    std::string chosen;
    const std::time_t t = queue_end::Clock::to_time_t(queue_end_.armed_at);
    if (std::tm tm{}; localtime_s(&tm, &t) == 0) chosen = std::format("chosen at {:02}:{:02}", tm.tm_hour, tm.tm_min);
    log::write("queue", {"ended", std::string(queue_end::name(a)), chosen});
    // What outlives the program first (3.13); the choice is back to Do nothing already, so nothing is
    // armed when the PC wakes. The host acts before it hears the choice changed: whether the countdown
    // brought the window out of the tray (grab then leaves after the act) is its to read first.
    save_state();
    save_queue();
    if (host_.power) host_.power(a);
    post_when_done();
}

void App::choose_when_done(queue_end::Action a) {
    const std::string what(queue_end::name(a));
    if (a != queue_end::Action::none && a != queue_end::Action::close) {
        caps_ = power::ask(); // asked again as it is chosen (3.13)
        if (const auto o = power::offer(power::offers(caps_), a); !o.offered || !o.ready) {
            log::write("queue", {"when it ends", what, "refused", o.why});
            post_when_done(o.why);
            return;
        }
    }
    // Armed from Do nothing: only ends after this count, not one the tick hasn't read yet (3.12).
    if (queue_end_.action == queue_end::Action::none && a != queue_end::Action::none) {
        ended_by_itself_ = false;
        stopped_by_user_ = false;
    }
    queue_end::choose(queue_end_, a, queue_end::Clock::now());
    log::write("queue", {"when it ends", what});
    post_when_done();
}

void App::cancel_when_done() {
    const auto was = queue_end_.countdown ? queue_end_.countdown->action : queue_end_.action;
    if (queue_end::cancel(queue_end_)) log::write("queue", {"countdown cancelled", std::string(queue_end::name(was))});
    post_when_done();
}

void App::when_done_now() {
    const auto a = queue_end::now(queue_end_);
    if (a == queue_end::Action::none) {
        post_when_done(); // no countdown runs (any more): the page is told how things stand
        return;
    }
    act_now(a);
}

void App::suspending() {
    const auto was = queue_end_.countdown ? queue_end_.countdown->action : queue_end_.action;
    if (!queue_end::suspended(queue_end_)) return;
    log::write("queue", {"dropped", std::string(queue_end::name(was)), "the PC slept: the choice is off"});
    post_when_done();
}

void App::session_ending() {
    const auto was = queue_end_.countdown ? queue_end_.countdown->action : queue_end_.action;
    if (was == queue_end::Action::none) return;
    queue_end::cancel(queue_end_);
    log::write("queue", {"dropped", std::string(queue_end::name(was)), "Windows is ending the session: the choice is off"});
    post_when_done();
}

void App::power_refused(queue_end::Action a, const std::string& why) {
    const std::string text = queue_end::refused_words(a, why);
    log::write("queue", {"refused", std::string(queue_end::name(a)), why});
    Value v = Value::make_object();
    v.set("type", str("error"));
    v.set("message", str(text));
    post(v);
    post_when_done(text);
}

json::Value App::connection_json(const GrabDefaults& defaults) const {
    Value v = Value::make_object();
    v.set("connectTimeout", seconds_json(defaults.connect_timeout));
    v.set("ioTimeout", seconds_json(defaults.io_timeout));
    v.set("retries", defaults.retries ? num(*defaults.retries) : Value{});
    // Transfers' replacement character, the other [grab] setting the page changes; null: the
    // look-alikes.
    v.set("nameReplace", defaults.name_replace.empty() ? Value{} : str(defaults.name_replace));
    // Logging's keys (log.hpp): the switch, the file (null: the default) and the older files kept
    // (null: not set, 1), with the log's standing now.
    v.set("log", Value::make_bool(defaults.log));
    v.set("logFile", defaults.log_file ? str(util::path_to_utf8(*defaults.log_file)) : Value{});
    v.set("logKeep", defaults.log_keep ? num(*defaults.log_keep) : Value{});
    v.set("logStatus", log_status_json());
    // grab's own, which a blank one means, and the proxy's least time to connect.
    Value builtin = Value::make_object();
    builtin.set("connectTimeout", num(static_cast<double>(ssh::Target{}.connect_timeout.count()) / 1000));
    builtin.set("ioTimeout", num(static_cast<double>(ssh::Target{}.timeout.count()) / 1000));
    builtin.set("retries", num(default_retries));
    builtin.set("maxRetries", num(max_retries));
    builtin.set("proxyConnect", num(static_cast<double>(engine::proxy_connect_timeout.count()) / 1000));
    v.set("builtin", std::move(builtin));
    Value retry = Value::make_object();
    auto_retry::Settings a;
    {
        std::lock_guard lock(mutex_); // post_servers' thread too
        a = auto_retry_.settings();
    }
    retry.set("on", Value::make_bool(a.on));
    retry.set("times", num(a.times));
    retry.set("minutes", num(a.minutes));
    v.set("autoRetry", std::move(retry));
    return v;
}

void App::apply_formats() const {
    util::set_size_style(size_style_of(state_.size_format));
    util::set_date_style(date_style_of(state_.date_format));
}

void App::locale_changed() {
    Value v = Value::make_object();
    v.set("type", str("locale"));
    v.set("locale", regional::to_json(regional::user_patterns()));
    post(v);
}

void App::set_setting(const Value& msg) {
    const std::string key = msg.string_of("key").value_or("");
    const int token = int_of(msg, "token");
    const Value* value = msg.find("value");
    const bool blank = value == nullptr || value->kind == Value::Kind::null;
    auto answer = [&](Value held, const std::string& error) {
        Value v = Value::make_object();
        v.set("type", str("setting"));
        v.set("key", str(key));
        v.set("value", std::move(held));
        v.set("token", num(token));
        if (!error.empty()) v.set("error", str(error));
        post(v);
    };
    if (key == "keepAwake") {
        // Keep the PC awake while grab is busy (AFTER-DOWNLOAD.md 3.16, decision 8; null: on, the
        // default): the host follows at once.
        if (!blank && value->kind != Value::Kind::boolean) return answer(Value::make_bool(state_.keep_awake), "on or off");
        state_.keep_awake = blank || value->boolean;
        const auto saved = save_state_said();
        if (host_.busy_changed) host_.busy_changed(busy_);
        return answer(Value::make_bool(state_.keep_awake), saved ? std::string() : saved.error());
    }
    if (key == "queueEndCountdown") {
        // Settings → Transfers → When the queue ends (gui.json, which the grab command's --then reads
        // too; null: 60 s, the default): the next countdown's length, at once; one going keeps its own.
        // A debug build's GRAB_TEST_COUNTDOWN stays over it.
        const auto length = blank ? std::optional(queue_end::countdown_default) : countdown_from_json(*value);
        if (!length) {
            const auto held = static_cast<double>(state_.queue_end_countdown.count());
            return answer(num(held), "a whole number of seconds from 10 to 300 (5 minutes)");
        }
        state_.queue_end_countdown = *length;
        queue_end_.length = test_countdown_.value_or(*length);
        const auto saved = save_state_said();
        return answer(num(static_cast<double>(length->count())), saved ? std::string() : saved.error());
    }
    if (key == "browseLive") {
        // Settings → Interface's folders (gui.json, the window's only): the page sends `fresh` with
        // each folder it opens while this is on.
        if (!blank && value->kind != Value::Kind::boolean) return answer(Value::make_bool(state_.browse_live), "on or off");
        state_.browse_live = !blank && value->boolean;
        const auto saved = save_state_said();
        return answer(Value::make_bool(state_.browse_live), saved ? std::string() : saved.error());
    }
    if (key == "dateFormat" || key == "sizeFormat") {
        // Settings → Interface's formats (gui.json): the page writes its own texts in them, and
        // the host's texts in the window follow from now on (apply_formats).
        const bool date = key == "dateFormat";
        std::string& held = date ? state_.date_format : state_.size_format;
        const std::string word = blank ? std::string(date ? "iso" : "iec")
                                       : value->kind == Value::Kind::string ? value->str : std::string();
        if (!(date ? is_date_format(word) : is_size_format(word))) return answer(str(held), "not a format grab knows");
        held = word;
        apply_formats();
        const auto saved = save_state_said();
        return answer(str(held), saved ? std::string() : saved.error());
    }
    if (key == "autoRetry") {
        // gui.json (the window's only), applied at once: off ends every wait.
        auto_retry::Settings a = state_.auto_retry;
        if (!blank && value->kind == Value::Kind::object) {
            if (const Value* on = value->find("on"); on != nullptr && on->kind == Value::Kind::boolean) a.on = on->boolean;
            a.times = int_of(*value, "times", a.times);
            a.minutes = int_of(*value, "minutes", a.minutes);
        } else if (blank) {
            a = auto_retry::Settings{};
        }
        state_.auto_retry = auto_retry::clamped(a);
        {
            std::lock_guard lock(mutex_);
            auto_retry_.set(state_.auto_retry);
        }
        dirty_ = true;
        const auto saved = save_state_said();
        Value held = Value::make_object();
        held.set("on", Value::make_bool(state_.auto_retry.on));
        held.set("times", num(state_.auto_retry.times));
        held.set("minutes", num(state_.auto_retry.minutes));
        return answer(std::move(held), saved ? std::string() : saved.error());
    }
    // grab.conf [grab]: whole seconds (0 is off for the time to connect), tries, the names'
    // replacement character and the log's keys, checked here and again by the load
    // (set_grab_default).
    const char* conf = key == "connectTimeout" ? "connect_timeout"
                       : key == "ioTimeout"    ? "io_timeout"
                       : key == "retries"      ? "retries"
                       : key == "nameReplace"  ? "name_replace"
                       : key == "log"          ? "log"
                       : key == "logFile"      ? "log_file"
                       : key == "logKeep"      ? "log_keep"
                                               : nullptr;
    if (conf == nullptr) return;
    const bool log_key = key.starts_with("log");
    std::optional<std::string> written;
    // What grab.conf holds, so the page shows it again after a refusal.
    auto held_now = [&] {
        auto cfg = load_grab_config(config_path_);
        const Value now = connection_json(cfg ? cfg->defaults : GrabDefaults{});
        const Value* held = now.find(key);
        return held != nullptr ? *held : Value{};
    };
    if (!blank && key == "nameReplace") {
        // One character (local::replace_problem); "" is Default, as null is. A space goes in quotes.
        if (value->kind != Value::Kind::string) return answer(held_now(), "one character only");
        if (const auto why = local::replace_problem(value->str); !why.empty()) return answer(held_now(), why);
        if (!value->str.empty()) written = name_replace_value(value->str);
    } else if (key == "log") {
        // On is the line; off (false or null) removes it, as blank means off.
        if (!blank && value->kind != Value::Kind::boolean) return answer(held_now(), "on or off");
        if (!blank && value->boolean) written = "on";
    } else if (!blank && key == "logFile") {
        // The full path of a file grab can write now (log::probe makes its folder and opens it for
        // appending); null is the default file.
        if (value->kind != Value::Kind::string) return answer(held_now(), "the full path of a file");
        const auto p = util::path_from_utf8(value->str);
        if (!p.is_absolute() || !p.has_filename()) {
            return answer(held_now(), R"(the full path of a file (such as C:\Users\alice\grab.log))");
        }
        if (auto writable = log::probe(p); !writable) return answer(held_now(), "grab can't write there: " + writable.error());
        written = value->str;
    } else if (!blank && key == "logKeep") {
        const double n = value->kind == Value::Kind::number ? value->number : -2;
        if (n != std::floor(n) || n < min_log_keep || n > max_log_keep) {
            return answer(Value{}, std::format("a whole number from {} (all of them) to {}", min_log_keep, max_log_keep));
        }
        written = std::to_string(static_cast<int>(n));
    } else if (!blank) {
        const double n = value->kind == Value::Kind::number ? value->number : -1;
        const bool whole = n == std::floor(n);
        if (key == "retries") {
            if (!whole || n < 0 || n > max_retries) return answer(Value{}, std::format("a whole number from 0 to {}", max_retries));
            written = std::to_string(static_cast<int>(n));
        } else {
            const int least = key == "ioTimeout" ? 1 : 0;
            if (!whole || n < least || n > 86400) {
                return answer(Value{}, std::format("a whole number of seconds from {} to 86400 (24 hours)", least));
            }
            written = n == 0 ? std::string("off") : std::format("{}s", static_cast<int>(n));
        }
    }
    auto set = server_ops::set_grab_default(config_path_, conf, written);
    if (!set) return answer(held_now(), set.error());
    if (log_key) {
        // Applied at once; a log just switched on gets the line about it (set_grab_default wrote
        // its line while the log was still off).
        apply_log(*set);
        if (key == "log" && set->log) log::write("setting", {"[grab] log", "on"});
    }
    const Value now = connection_json(*set);
    const Value* held = now.find(key);
    answer(held != nullptr ? *held : Value{}, {});
    if (log_key) post_log_status();
}

void App::file_action(const Value& msg) {
    const int id = int_of(msg, "id", -1);
    const int gen = int_of(msg, "gen", -1);
    const std::string act = msg.string_of("act").value_or("");
    if (act != "pause" && act != "resume" && act != "retry" && act != "skip") return;
    std::vector<folder::Discard> discard; // skipped big files' partial downloads, deleted after unlocking
    upload::Leftovers partials;           // and an upload's skipped big files' partial uploads
    std::shared_ptr<const queue_view::Names> names;
    std::filesystem::path dir;
    std::string server;
    bool wake = false;
    if (act == "retry") {
        // As a row's Retry: one more login where one was refused, however many files (retry_items).
        {
            std::scoped_lock lock(mutex_);
            const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
            if (it != items_.end() && (*it)->gen == gen) server = (*it)->remote;
        }
        if (!server.empty()) pools_.try_again(server);
    }
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
        if (it == items_.end()) return;
        Item& item = **it;
        // The rows of another generation: the page gets the new ones and asks again.
        if (item.gen != gen || !item.tree.listed || !item.names) return;
        // A skipped file's partial work: an upload's on its server, a download's here.
        const bool up = queue_row::undo_of(row_of(item)) == queue_row::Act::discard_server;
        const auto job = up ? upload_job(item) : upload::FolderJob{};
        if (!up) dir = item_dir(item);
        bool changed = false;
        for (const auto k : queue_view::indices_of(msg.find("ranges"), item.tree.files.size())) {
            if (act == "pause") {
                changed = folder::pause_file(item.tree, k) || changed;
            } else if (act == "resume") {
                changed = folder::resume_file(item.tree, k) || changed;
            } else if (act == "retry") {
                changed = folder::retry_file(item.tree, k) || changed;
            } else if (up) {
                bool skipped = false;
                if (auto target = upload::skip_file(job, item.tree, k, &skipped)) partials.partials.push_back(std::move(*target));
                changed = skipped || changed;
            } else {
                bool skipped = false;
                if (auto d = folder::skip_file(item.tree, dir, item.path, k, &skipped, item.mapping)) {
                    discard.push_back(std::move(*d));
                }
                changed = skipped || changed;
            }
        }
        // A skipped file another row writes too (save-to rules) keeps its partial download for it.
        if (!up) std::erase_if(discard, [&](const folder::Discard& d) { return written_by_another(item, d.target); });
        if (!changed) return;
        item.touched = true;
        // A folder's files paused or skipped by hand: the user's stop (3.12), tied to the row so its
        // end a moment later (the worker's, maybe in a later tick) is the user's too.
        if (act == "pause" || act == "skip") {
            item.stopped_files_at = std::chrono::steady_clock::now();
            stopped_by_user_ = true;
        }
        // A folder that stopped (paused, failed) runs again for the files resumed or retried.
        if ((act == "resume" || act == "retry") && item.status != Status::running && item.status != Status::queued) {
            item.status = Status::queued;
            item.error.clear();
            wake = true;
        }
        names = item.names;
        server = item.remote;
    }
    if (!discard.empty()) {
        {
            std::lock_guard lock(discard_mutex_);
            discard_jobs_.push_back({names, std::move(dir), rclone_remote_of(server), std::move(discard)});
        }
        discard_wake_.notify_all();
    }
    if (!partials.empty()) add_leftovers(server, partials);
    if (wake) wake_.notify_all();
    request_save();
    dirty_ = true;
    flush();
}

// Files of a folder by index ranges, their priority inside it (DOWNLOADS-UI.md 7): queued ones
// move in the start order, running ones get their new share at their next reads. One lock, one
// save and one flush for the batch; finished files keep theirs.
void App::set_file_priority(const Value& msg) {
    const int id = int_of(msg, "id", -1);
    const int gen = int_of(msg, "gen", -1);
    const int weight = weight_of(msg.string_of("priority").value_or("normal"));
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
        if (it == items_.end()) return;
        Item& item = **it;
        // The rows of another generation: the page gets the new ones and asks again.
        if (item.gen != gen || !item.tree.listed || !item.names) return;
        bool changed = false;
        for (const auto k : queue_view::indices_of(msg.find("ranges"), item.tree.files.size())) {
            changed = folder::set_priority(item.tree, k, weight) || changed;
        }
        if (!changed) return;
        item.touched = true;
    }
    request_save();
    dirty_ = true;
    flush();
}

void App::show_file(int id, int gen, std::size_t index) {
    std::filesystem::path target;
    {
        std::lock_guard lock(mutex_);
        for (const auto& item : items_) {
            if (item->id != id || item->gen != gen || !item->names || index >= item->names->path.size()) continue;
            // An upload's: the file of the local folder it sends.
            const auto both = item->names->local.find(index); // a download's Keep-both name
            target = queue_row::local_file(row_of(*item), item->names->path[index],
                                           both == item->names->local.end() ? std::filesystem::path() : both->second);
            // A folder When done moved (section 9): the same file in its new place.
            if (!item->moved.empty() && !is_up(*item)) target = item->moved / target.lexically_relative(item_dir(*item));
        }
    }
    if (!target.empty()) show_in_explorer(target);
}

void App::open_finished(int id, int gen, std::optional<std::size_t> index, bool run) {
    std::optional<open_file::Finished> done;
    std::string server;
    std::filesystem::path kept_own; // a file download done by Skip: the user's own file, kept
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
        if (it == items_.end()) return;
        const Item& item = **it;
        if (!queue_row::allows(item.direction, queue_row::Act::open)) return; // an upload's file isn't grab's
        server = item.remote;
        if (index) {
            // A file of a folder download, of the generation the page shows.
            if (item.mode == Mode::folder && item.gen == gen && item.names) {
                done = queue_view::finished_file(folder_now(item), *item.names, item.tree.files, *index);
            }
        } else if (item.mode == Mode::file && item.status == Status::done) {
            done = item.finished;
            if (!done) kept_own = item_target(item);
        }
    }
    if (!kept_own.empty()) {
        return post_downloads_note(std::format("{} wasn't downloaded: Skip kept your own file there.",
                                               util::path_to_utf8(kept_own.filename())));
    }
    if (!done) return; // not finished: the page offers Open on finished rows only
    const auto name = util::path_to_utf8(done->path.filename());
    switch (open_file::check(*done)) {
    case open_file::Found::ok:
        break;
    case open_file::Found::gone:
        return post_downloads_note(std::format("{} isn't there any more: it was moved or deleted.", name));
    case open_file::Found::changed:
        return post_downloads_note(std::format("{} changed since grab downloaded it: open it from its folder.", name));
    }
    // A program, script, installer or shortcut runs: the page asks first (Run / Cancel).
    if (!run && open_file::runs_program(done->path)) {
        Value v = Value::make_object();
        v.set("type", str("openAsk"));
        v.set("id", num(id));
        if (index) {
            v.set("gen", num(gen));
            v.set("index", num(static_cast<double>(*index)));
        }
        v.set("name", str(name));
        v.set("server", str(server));
        return post(v);
    }
    const std::wstring file = done->path.wstring();
    const std::wstring folder = done->path.parent_path().wstring();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.hwnd = host_.hwnd; // Windows' own dialogs (Open with, its errors) belong to the window
    info.lpVerb = L"open";
    info.lpFile = file.c_str();
    info.lpDirectory = folder.c_str(); // a program starts in its own folder, as from Explorer
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        const DWORD code = GetLastError();
        // Cancelled: the user closed Windows' Open with.
        if (code != ERROR_CANCELLED) post_downloads_note(std::format("Couldn't open {}: {}", name, util::error_message(code)));
    }
}

void App::open_dir(int id) {
    std::filesystem::path dir;
    {
        std::lock_guard lock(mutex_);
        for (const auto& item : items_) {
            if (item->id == id && item->mode == Mode::folder && item->status == Status::done &&
                queue_row::allows(item->direction, queue_row::Act::open_folder)) {
                dir = folder_now(*item); // where When done's Move put it, if it did
            }
        }
    }
    if (!dir.empty()) open_folder(dir);
}

void App::open_folder(const std::filesystem::path& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return post_downloads_note(
            std::format("{} isn't there any more: it was moved or deleted.", util::path_to_utf8(dir.filename())));
    }
    // Explorer on the folder; the Windows folder's, never an explorer.exe in the current folder
    // (G3), and never anything the folder's name could make Windows run.
    const auto explorer = proc::find_program("explorer");
    if (!explorer) return;
    const std::wstring args = L"\"" + dir.wstring() + L"\"";
    ShellExecuteW(host_.hwnd, L"open", explorer->c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
}

void App::post_downloads_note(const std::string& text) const {
    Value v = Value::make_object();
    v.set("type", str("downloadsNote"));
    v.set("text", str(text));
    post(v);
}

void App::set_limit(schedule::Dir dir, bool on, double mibps, int token) {
    // The direction's own setting and its change during the schedule (GuiState).
    const bool up = dir == schedule::Dir::up;
    bool& own_on = up ? state_.upload_limit_on : state_.limit_on;
    double& own_mibps = up ? state_.upload_limit_mibps : state_.limit_mibps;
    auto& change = up ? state_.upload_limit_change : state_.limit_change;
    if (!(mibps >= min_limit_mibps && mibps <= max_limit_mibps)) mibps = own_mibps; // also NaN
    const auto now = schedule::local_now();
    const auto scheduled = schedule::limit_at(state_.speed_schedule, now.minute, dir);
    const schedule::Limit wanted{.on = on, .mibps = mibps};
    if (!scheduled) {
        own_on = on;
        own_mibps = mibps;
        change.reset();
    } else if (wanted == schedule::Limit{.on = true, .mibps = *scheduled}) {
        change.reset(); // back to what the schedule says
    } else {
        // Without a next change (one limit all week) it holds for a year, i.e. until undone.
        const auto next = schedule::next_change(state_.speed_schedule, now.minute, dir);
        const std::int64_t until = next ? now.unix + std::int64_t{next->minutes} * 60 - now.second
                                        : now.unix + std::int64_t{365} * 24 * 3600;
        change = schedule::Override{.limit = wanted, .scheduled = *scheduled, .until = until};
    }
    save_state();
    update_limit(token, dir);
}

void App::set_schedule(const Value& rules) {
    state_.speed_schedule = schedule::from_json(rules);
    state_.limit_change.reset(); // the new rules apply at once, to both directions
    state_.upload_limit_change.reset();
    const auto saved = save_state_said();
    update_limit();
    // Settings' answer, after the limits the rules set: the rules as kept.
    post_setting({.type = "schedule", .key = "rules"}, schedule::to_json(state_.speed_schedule), saved);
}

void App::tick() {
    update_limit();
    release_viewer_seats();
    auto_retry_tick();
    update_tick();
    limits_tick();
    queue_end_tick();
}

schedule::Applied App::current_limit(schedule::Dir dir, const schedule::Now& now) const {
    const bool up = dir == schedule::Dir::up;
    const schedule::Limit own = up ? schedule::Limit{.on = state_.upload_limit_on, .mibps = state_.upload_limit_mibps}
                                   : schedule::Limit{.on = state_.limit_on, .mibps = state_.limit_mibps};
    return schedule::apply(own, schedule::limit_at(state_.speed_schedule, now.minute, dir),
                           up ? state_.upload_limit_change : state_.limit_change, now.unix);
}

void App::update_limit(int token, schedule::Dir dir) {
    const auto now = schedule::local_now();
    bool dropped = false;
    for (const auto d : {schedule::Dir::down, schedule::Dir::up}) {
        auto& change = d == schedule::Dir::up ? state_.upload_limit_change : state_.limit_change;
        if (change && !schedule::holds(*change, schedule::limit_at(state_.speed_schedule, now.minute, d), now.unix)) {
            change.reset();
            dropped = true;
        }
        const auto applied = current_limit(d, now);
        set_rate(d, applied.limit.on ? schedule::bytes_per_s(applied.limit.mibps) : 0);
    }
    if (dropped) save_state();
    Value message = limit_message(now);
    auto text = json::stringify(message);
    if (text == limit_posted_ && token == 0) return;
    limit_posted_ = std::move(text);
    // The answer to the page's set: sent even when nothing changed (the same value set again), so
    // the page confirms it only once it applies, and only with what applies; the direction says
    // which of the two boxes asked.
    if (token != 0) {
        message.set("token", num(token));
        message.set("dir", str(dir_key(dir)));
    }
    post(message);
}

void App::set_rate(schedule::Dir dir, std::uint64_t bytes_per_s) {
    const bool up = dir == schedule::Dir::up;
    auto& limiter = up ? up_limiter_ : down_limiter_;
    if (bytes_per_s == limiter.rate()) return;
    limiter.set_rate(bytes_per_s); // the streams follow the new rate at once
    // The speeds shown start again from the change, so the new limit shows within about a second
    // rather than fading in over five (speed::Meter::restart); the times left go on, and their
    // pace starts again from the new speed (speed::Pace::restart, meter): at once from the limit
    // when it is below the speed then (speed::Meter::foreseen), for a transfer moving alone in
    // its direction (side by side they share the limit in a way their speeds before don't tell).
    // The other direction has its own limit: its speeds and times left go on.
    const auto now = speed::Clock::now();
    const auto limit = static_cast<double>(bytes_per_s);
    if (up) total_up_meter_.restart(now, sent_.load(), limit);
    else total_meter_.restart(now, received_.load(), limit);
    std::lock_guard lock(mutex_);
    const bool alone = std::ranges::count_if(items_, [up](const auto& i) { return i->metered && is_up(*i) == up; }) == 1;
    for (const auto& i : items_) {
        if (!i->metered || is_up(*i) != up) continue;
        i->speed_meter.restart(now, i->received.load(), alone ? limit : 0);
        i->pace.restart();
        i->countdown.restart();
    }
}

// What the status bar and Settings show: for each direction, the limit that applies and why,
// when the schedule next changes there ("until") and to what; and the rules.
Value App::limit_message(const schedule::Now& now) const {
    Value m = Value::make_object();
    m.set("type", str("limit"));
    for (const auto dir : {schedule::Dir::down, schedule::Dir::up}) {
        const auto applied = current_limit(dir, now);
        Value d = Value::make_object();
        d.set("on", Value::make_bool(applied.limit.on));
        d.set("mibps", num(applied.limit.mibps));
        d.set("source", str(applied.source == schedule::Source::schedule ? "schedule"
                            : applied.source == schedule::Source::change ? "change"
                                                                         : "own"));
        if (const auto next = schedule::next_change(state_.speed_schedule, now.minute, dir)) {
            d.set("until", str(schedule::when_text(now.minute, next->minutes)));
            if (next->limit) d.set("nextMiBps", num(*next->limit));
        }
        m.set(dir_key(dir), std::move(d));
    }
    m.set("rules", schedule::to_json(state_.speed_schedule));
    return m;
}

void App::move_item(int id, int before) {
    {
        std::lock_guard lock(mutex_);
        std::vector<int> ids;
        ids.reserve(items_.size());
        for (const auto& i : items_) ids.push_back(i->id);
        if (!move_before(ids, id, before)) return;
        // The list order is the queue order: workers take the first waiting item.
        std::vector<std::shared_ptr<Item>> reordered;
        reordered.reserve(items_.size());
        for (const int k : ids) {
            reordered.push_back(*std::ranges::find(items_, k, [](const auto& i) { return i->id; }));
        }
        items_ = std::move(reordered);
    }
    request_save();
    queue_changed_ = true;
    flush();
}

void App::set_priority(int id, int weight) {
    std::string server;
    bool running = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            if (item->id != id || item->weight.load() == weight) continue;
            item->weight = weight; // the limiter reads it at every request
            server = item->remote;
            running = item->status == Status::running;
        }
    }
    if (running) connections_.set_weight(server, id, weight); // shares rebalance at the next reads
    request_save();
    dirty_ = true;
    flush();
}

void App::set_parallel(int n) {
    n = std::clamp(n, min_parallel, max_parallel);
    state_.parallel = n;
    const auto saved = save_state_said();
    {
        std::lock_guard lock(mutex_);
        parallel_ = n; // more: waiting workers start now; fewer: running ones finish first
    }
    wake_.notify_all();
    dirty_ = true;
    // Downloads' At once learns it from the queue's next message; Settings' Files at once from this.
    post_setting({.type = "parallel", .key = "value"}, num(n), saved);
}

void App::clear_finished() {
    stopped_by_user_ = true; // failed rows waiting for a retry go with it (3.12)
    {
        std::lock_guard lock(mutex_);
        std::erase_if(items_, [](const auto& i) {
            // Kept while its When done (section 9) still has work to do.
            return (i->status == Status::done || i->status == Status::failed || i->status == Status::cancelled) &&
                   !after_done::pending(i->after_run.stage);
        });
        std::erase_if(watches_, [&](const auto& w) {
            return std::ranges::none_of(items_, [&](const auto& i) { return i->id == w.first; });
        });
    }
    request_save(); // failed ones were kept in queue.json
    queue_changed_ = true;
    flush();
}

void App::open_item_folder(int id) {
    std::filesystem::path target;
    {
        std::lock_guard lock(mutex_);
        for (const auto& item : items_) {
            if (item->id != id) continue;
            // Where When done's Move put it (section 9), else where it landed.
            if (item->mode == Mode::folder && !is_up(*item)) target = folder_now(*item);
            else target = item->moved.empty() ? item_target(*item) : item->moved;
        }
    }
    if (!target.empty()) show_in_explorer(target);
}

void App::show_in_explorer(const std::filesystem::path& target) const {
    std::error_code ec;
    if (std::filesystem::exists(target, ec)) {
        // Open Explorer with the downloaded file or folder selected; the Windows folder's, never
        // an explorer.exe in the current folder (G3).
        const std::wstring args = L"/select,\"" + target.wstring() + L"\"";
        const auto explorer = proc::find_program("explorer");
        if (!explorer) return;
        ShellExecuteW(host_.hwnd, L"open", explorer->c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(host_.hwnd, L"open", target.parent_path().c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
    }
}

bool App::copy_text(const std::string& text) const {
    std::wstring w;
    for (const wchar_t c : util::to_wide(text)) {
        if (c == L'\n') w += L'\r';
        w += c;
    }
    if (!OpenClipboard(host_.hwnd)) return false;
    EmptyClipboard();
    bool copied = false;
    const std::size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(mem)) {
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(mem);
            copied = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
            if (!copied) GlobalFree(mem); // else the clipboard owns it
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    return copied;
}

void App::worker_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::shared_ptr<Item> item;
        {
            std::unique_lock lock(mutex_);
            auto next_queued = [&]() -> std::shared_ptr<Item> {
                // "At once" counts files: a folder's take places too.
                if (files_in_use() >= parallel_) return nullptr;
                // Never two downloads writing in one place at once (queue_row::overlaps): the same
                // file or folder would share one partial file, and with save-to rules a file can
                // land inside a folder another row downloads (SAVETO.md 3.7): it waits, then finds
                // what that row wrote. "D:\x\" and "d:\X" are one folder (G44); an upload's place is
                // the file or folder it makes on its server.
                std::vector<queue_row::Row> running;
                std::vector<const std::shared_ptr<Item>*> queued;
                for (const auto& i : items_) {
                    if (i->status == Status::running) running.push_back(row_of(*i));
                    else if (i->status == Status::queued) queued.push_back(&i);
                }
                // Nor more downloads on one server than its connections: past that the extra ones
                // would only wait for one (review G194); a queued one for another server goes first.
                auto server_free = [&](std::size_t k) {
                    const Item& i = **queued[k];
                    const auto running_there = std::ranges::count_if(items_, [&](const auto& r) {
                        return r->status == Status::running && r->remote == i.remote;
                    });
                    return running_there < connections_.budget(i.remote);
                };
                const auto at = queue_row::next_free(queued.size(), server_free, [&](std::size_t k) { return row_of(**queued[k]); }, running);
                return at ? *queued[*at] : nullptr;
            };
            wake_.wait(lock, stop, [&] { return next_queued() != nullptr; });
            if (stop.stop_requested()) return;
            item = next_queued();
            item->status = Status::running;
            item->ending = !is_up(*item); // until after_end has planned its When done
            item->stop = std::stop_source{};
            item->stop_reason = StopReason::none;
            item->error.clear();
            item->connection_failed = false;
            item->reached = false;
            item->login_refused.reset();
            item->check = verify::Mark::none;
            item->after_run = AfterRun{}; // what its When done did at its last end (a folder retried)
            item->moved.clear();          // and where its Move put it: it downloads to its own place again
            // A folder is listed first (once), then checked again on every run before its files.
            if (item->mode == Mode::folder) item->phase = item->tree.listed ? Phase::checking : Phase::listing;
        }
        request_save();
        dirty_ = true;
        // The log (log.hpp): the transfer's start, by its server and what goes where, and its end.
        std::string kind;
        std::string server;
        std::string what;
        std::string where;
        std::string rule; // the save-to rule that chose its folder
        const std::uint64_t moved_before = item->received; // whether this run moves anything of it
        {
            std::lock_guard lock(mutex_);
            kind = is_up(*item) ? "upload" : "download";
            server = item->remote;
            what = is_up(*item) ? util::path_to_utf8(item->source) : item->path;
            where = is_up(*item) ? item->into : util::path_to_utf8(item->dest);
            if (!is_up(*item) && !item->rule.empty()) rule = "rule=" + item->rule;
        }
        const std::string named = local::shown(server);
        if (rule.empty()) log::write(kind, {"start", named, what, where});
        else log::write(kind, {"start", named, what, where, rule});
        run_item(item, stop);
        wake_.notify_all(); // a slot is free for the next queued download
        request_save(true); // soon: a download ended
        dirty_ = true;

        Status status{};
        std::string name;
        std::string error;
        std::string checked; // what verifying found, when it ran
        bool again = false; // waits to be tried again by itself
        bool waits = false; // its notification waits for its Move (AFTER-DOWNLOAD.md section 9)
        bool question = false; // paused by itself with a question for the user
        bool user_files = false; // some of its files paused or skipped by hand just before
        bool quiet = false; // no notification: another item told of the refused login that ended it
        {
            std::lock_guard lock(mutex_);
            status = item->status;
            if (status == Status::failed && item->login_refused) {
                // The server's refused login ended it: the first item keeps the error and is told, the
                // others weren't tried, and say so (ADD-SERVER.md 5.9).
                auto end = refusals_said_.ended(item->remote, *item->login_refused, item->received != moved_before);
                item->error = end.words ? std::move(*end.words)
                                        : refusal::in_row(std::move(item->error), item->remote, *item->login_refused);
                quiet = !end.notify;
                dirty_ = true;
            }
            question = status == Status::paused && !item->asked.empty();
            user_files = item->stopped_files_at && std::chrono::steady_clock::now() - *item->stopped_files_at < std::chrono::seconds(5);
            name = item->name;
            error = item->error;
            if (item->check != verify::Mark::none) checked = item->note;
            // Auto-retry (auto_retry.hpp): a failure by its connection waits for another try; the
            // end of a try decides for the others waiting on its server.
            using auto_retry::End;
            // A folder whose files that failed by their connection came, failing only by older ones
            // (a permission, a file gone), reached its server: as done for the others there. One the
            // server's refused login ended is never tried by itself, some of its files' connections
            // failing before that or not.
            const End end = status == Status::done     ? End::done
                            : status == Status::failed ? (item->login_refused       ? End::other
                                                          : item->connection_failed ? End::connection
                                                          : item->reached           ? End::reached
                                                                                    : End::other)
                                                       : End::stopped;
            again = auto_retry_.ended(item->id, item->remote, end, auto_retry::Clock::now());
        }
        // Ended by itself (done or failed, or paused with a question, not paused or cancelled by the
        // user): what counts for the queue's end (3.12; decision 5: a question at 3 am doesn't keep
        // the PC on). A failure to be tried again keeps the queue busy meanwhile anyway. An end just
        // after the user paused or skipped some of its files is the user's.
        if (status == Status::done || status == Status::failed || question) {
            if (user_files) stopped_by_user_ = true;
            else ended_by_itself_ = true;
        }
        // Its end: how, then only what there is to say (the error, Verify's result, another try).
        std::vector<std::string> ended{status_name(static_cast<int>(status)), server, what};
        if (!error.empty()) ended.push_back(error);
        if (!checked.empty()) ended.push_back(checked);
        if (again) ended.emplace_back("to be tried again by itself");
        log::write(kind, ended);
        if (again) dirty_ = true;
        // After Verify: its When done (section 9), run or queued.
        if (!is_up(*item)) {
            waits = after_end(*item);
            dirty_ = true;
        }
        // A failure that waits to be tried again by itself isn't the end of it: its row says so.
        if ((status == Status::done || (status == Status::failed && !again)) && host_.on_finished && !waits) {
            host_.on_finished(name, status == Status::done, error, is_up(*item), quiet);
        }
    }
}

void App::run_item(const std::shared_ptr<Item>& item, std::stop_token app_stop) {
    std::stop_token item_stop;
    {
        std::lock_guard lock(mutex_);
        item_stop = item->stop.get_token();
    }
    // Closing the app stops the running download too; it is resumed on the next start.
    std::stop_callback on_app_stop(app_stop, [item] { item->stop.request_stop(); });
    if (item->fake) return run_fake(*item, item_stop);
    if (is_up(*item)) {
        // An upload (UPLOADS.md 5.10): nothing lands on this PC. A question it waited with (files
        // that turned up on the server) is asked again should they still be in its way.
        {
            std::lock_guard lock(mutex_);
            item->asked.clear();
            item->asked_count = 0;
            item->asked_taken = {};
        }
        const auto refusals_before = connections_.refusals(item->remote);
        const auto full_before = connections_.full_uses(item->remote);
        const auto pool_before = pools_.usage(item->remote);
        if (item->mode == Mode::file) run_upload_file(item, item_stop);
        else run_upload_folder(item, item_stop);
        bool done = false;
        bool cancelled = false;
        {
            std::lock_guard lock(mutex_);
            done = item->status == Status::done;
            cancelled = item->status == Status::cancelled;
            item->speed = 0;
            item->eta.reset();
            item->connections = 0;
            item->current.clear();
            item->phase = Phase::none;
        }
        if (done) download_went_well(item->remote, refusals_before, full_before, pool_before);
        if (cancelled) discard_upload(item);
        upload_ended(*item);
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(item->dest, ec);
    if (ec) {
        std::lock_guard lock(mutex_);
        item->status = Status::failed;
        item->error = std::format("cannot create {}: {}", util::path_to_utf8(item->dest), ec.message());
        return;
    }
    const auto refusals_before = connections_.refusals(item->remote);
    const auto full_before = connections_.full_uses(item->remote);
    const auto pool_before = pools_.usage(item->remote);
    if (item->mode == Mode::file) run_file(item, item_stop);
    else run_folder(item, item_stop);
    bool done = false;
    {
        std::lock_guard lock(mutex_);
        done = item->status == Status::done;
    }
    if (done) download_went_well(item->remote, refusals_before, full_before, pool_before);

    // A stopped download ends paused or cancelled, as asked; closing the app leaves it paused.
    std::lock_guard lock(mutex_);
    item->speed = 0;
    item->eta.reset();
    item->connections = 0;
    item->current.clear();
    item->phase = Phase::none;
    if (item->status == Status::cancelled && item->mode == Mode::file && !twin_of(*item) &&
        !written_by_another(*item, item_target(*item)) && queue_row::allows(item->direction, queue_row::Act::discard_local)) {
        fetch::discard(item_target(*item), item->path, {}, rclone_remote_of(item->remote));
    }
}

int App::connection_budget(const std::string& remote, const engine::Context& ctx) {
    // The command may have learned since; one learned under another ceiling or route doesn't apply,
    // and the window's own limit (one it couldn't or shouldn't save) and its try at one more stay
    // across its uses of the server (LIMITS.md 3.2, 3.4).
    const int budget = limits_.budget(remote, learned::under(ctx), limit_mark::address(ctx.remote.host, ctx.remote.port));
    report_limits();
    return budget;
}

void App::on_budget_learned(const std::string& server, int budget) {
    // Merged with what the file holds then (LIMITS.md 3.5); kept as the window's own while another
    // grab is connected there, or when it couldn't be written (learned::Window::lowered).
    limits_.lowered(server, budget, learned::now());
    report_limits();
}

void App::report_limits() {
    if (const auto saved = limits_.take_saved()) report_save("the learned connection limits", *saved, limits_unsaved_);
}

void App::download_went_well(const std::string& server, std::uint64_t refusals_before, std::uint64_t full_before,
                             const ssh::Pool::Usage& pool_before) {
    // Its seats all taken with more wanted, and its pool with every connection of the limit logged
    // in, nothing turned away there meanwhile (not even another user's login).
    if (connections_.refusals(server) != refusals_before || connections_.full_uses(server) == full_before ||
        !pools_.usage(server).full_since(pool_before)) {
        return;
    }
    limits_.used_fully(server, learned::now());
    report_limits();
}

void App::limits_tick() {
    const auto now = std::chrono::steady_clock::now();
    // About a second between looks; a longer gap (the PC asleep) counts as one look's.
    const auto elapsed = limits_looked_ == std::chrono::steady_clock::time_point{}
                             ? std::chrono::seconds(1)
                             : std::min(std::chrono::duration_cast<std::chrono::seconds>(now - limits_looked_ +
                                                                                       std::chrono::milliseconds(500)),
                                        std::chrono::seconds(5));
    limits_looked_ = now;
    for (const auto& server : limits_.servers()) {
        const auto pool = pools_.current(server);
        // Full use (LIMITS.md 3.4): every seat taken with more wanted, and the pool with its whole
        // limit logged in.
        const learned::Window::Seen seen{.full = pool && connections_.full(server) && pool->logged_in() >= pool->limit(),
                                         .busy = connections_.busy(server),
                                         .probe = pool ? pool->probing() : budget::Probe::none};
        const auto retune = limits_.tick(server, seen, elapsed, learned::now());
        report_limits();
        if (!retune) continue;
        // A try starting (one more) or ending unused (back): the seats and the pool follow at once.
        if (retune->budget > 0) connections_.configure(server, retune->budget);
        if (!pool) continue;
        if (retune->budget > 0) pool->set_limit(retune->budget);
        if (retune->probe) pool->probe(*retune->probe);
        else pool->end_probe();
    }
}

server_ops::TestOn App::test_seat(const std::string& name) {
    return [this, named = std::make_shared<const std::string>(name)](
               const std::stop_token& stop) -> std::expected<server_ops::TestSeat, std::string> {
        const std::string& server = *named;
        auto ctx = engine::load_context(config_path_, server, true, true); // a jump-only one too: its Test logs in
        if (!ctx) return util::fail(ctx.error());
        auto target = engine::ssh_target(*ctx);
        if (!target) return util::fail(target.error());
        connections_.configure(server, connection_budget(server, *ctx));
        // A short user at High priority, as Browse's listing: a transfer above its share hands one
        // back; a Test while transfers hold every seat waits for one.
        auto seat = std::make_shared<fetch::Listing>(connections_, server, stop, 1);
        if (seat->connections() == 0) return server_ops::TestSeat{.pool = nullptr, .seat = nullptr}; // stopped
        return server_ops::TestSeat{.pool = pools_.get(server, *target, connections_.budget(server)), .seat = std::move(seat)};
    };
}

void App::forget_limit(const std::string& name) {
    auto env = load_env();
    if (!env) return settings_error(env.error());
    const auto list = server_ops::list_servers(*env);
    const auto it = std::ranges::find(list, name, &server_ops::ServerInfo::name);
    if (it == list.end()) return settings_error("no server called " + name);
    const auto had = limits_.forget(name);
    Value v = Value::make_object();
    v.set("type", str("limitForgotten"));
    v.set("name", str(name));
    v.set("ok", Value::make_bool(had.has_value()));
    v.set("text", str(had ? learned::forgot_text(name, server_ops::limit_under(*it).ceiling, *had)
                          : std::format("Couldn't forget what grab learned about {}'s connections: {}", name, had.error())));
    if (had) {
        // Its seats and pool at the ceiling again at once, not only at its next use.
        if (auto ctx = engine::load_context(config_path_, name)) {
            connections_.configure(name, connection_budget(name, *ctx));
            if (const auto pool = pools_.current(name)) {
                pool->set_limit(connections_.budget(name));
                pool->end_probe();
            }
        }
    }
    post(v);
    post_servers(*env);
}

void App::run_file(const std::shared_ptr<Item>& item, const std::stop_token& item_stop) {
    auto set = [&](Status status, std::string error = {}, std::string note = {}) {
        std::lock_guard lock(mutex_);
        item->status = status;
        item->error = std::move(error);
        if (!note.empty()) item->note = std::move(note);
    };
    auto ctx = engine::load_context(config_path_, item->remote);
    if (!ctx) return set(Status::failed, ctx.error());
    connections_.configure(item->remote,
                           connection_budget(item->remote, *ctx));

    fetch::Download d;
    d.source = fetch::Source{.rclone_remote = ctx->settings.rclone_remote, .path = item->path};
    d.server = item->remote;
    d.id = item->id;
    existing::Choice choice{};
    {
        std::lock_guard lock(mutex_);
        d.target = item_target(*item);
        choice = item->existing;
        item->finished.reset();
        item->servers = false;
    }
    // Done with the server's copy at `at` (`size` bytes): Open opens it. At the download's own name
    // it is the server's file there (Item::servers); a Keep-both copy under another name isn't.
    auto done_at = [&](const std::filesystem::path& at, std::uint64_t size) {
        std::lock_guard lock(mutex_);
        item->finished = open_file::Finished{.path = at, .size = size};
        item->servers = at == d.target;
    };
    d.replace = choice == existing::Choice::replace;
    d.limiter = &down_limiter_;
    d.weight = &item->weight;
    // Its speed and time left, and the status bar's total, count the bytes as they come (flush).
    d.on_received = [this, item](std::uint64_t n) {
        item->received += n;
        received_ += n;
    };
    // Through grab's own SSH client, its connections kept open between files.
    auto target = engine::ssh_target(*ctx);
    if (!target) return set(Status::failed, target.error());
    d.pool = pools_.get(item->remote, *target, connections_.budget(item->remote));
    d.retries = engine::retries(*ctx);
    auto fetch_once = [&] {
        return fetch::run(d, connections_, [&](const fetch::Progress& p) {
            {
                std::lock_guard lock(mutex_);
                item->bytes = p.bytes;
                if (p.total > 0) item->total = p.total;
                item->connections = p.connections;
            }
            dirty_ = true; // the next flush sends it, with its speed (meter)
        }, item_stop);
    };
    auto result = fetch_once();
    if (result.outcome == fetch::Outcome::exists && choice == existing::Choice::keep_both) {
        // A copy an earlier Keep both kept that already is the server's file (review G112).
        if (const auto kept = existing::kept_copy(d.target, result.size, util::parse_rfc3339(result.modtime))) {
            done_at(*kept, result.size);
            return set(Status::done, {}, std::format("already there as {}, nothing fetched", util::path_to_utf8(kept->filename())));
        }
        const auto second = existing::second_copy(d.target);
        if (!second) return set(Status::failed, "no free name for a second copy next to " + util::path_to_utf8(d.target));
        // What was fetched goes on under the new name, done already if it was complete (G74).
        fetch::move_partial(d.target, *second, item->path, d.source.rclone_remote);
        {
            std::lock_guard lock(mutex_);
            item->local_name = second->filename();
            d.target = *second;
        }
        save_queue();
        result = fetch_once();
    }
    if (result.outcome == fetch::Outcome::exists && choice == existing::Choice::skip) {
        fetch::discard(d.target, item->path, {}, d.source.rclone_remote); // what was fetched won't be used (G74)
        return set(Status::done, {}, "skipped: your file is kept");
    }
    if (result.outcome == fetch::Outcome::exists) { // not answered yet: wait for the answer
        Asked asked{.name = util::path_to_utf8(d.target.filename()),
                    .size = result.size,
                    .modified = std::nullopt,
                    .mine = existing::local_file(d.target).value_or(existing::Local{}),
                    .kind = {},
                    .index = 0};
        if (const auto t = util::parse_rfc3339_seconds(result.modtime)) asked.modified = *t;
        std::lock_guard lock(mutex_);
        item->asked = {std::move(asked)};
        item->asked_count = 1;
        item->status = Status::paused;
        item->speed = 0;
        item->eta.reset();
        item->connections = 0;
        item->waiting = "A different file of that name is already there. Resume to choose: replace it, keep both, or skip.";
        return;
    }
    if (result.outcome == fetch::Outcome::failed) {
        {
            std::lock_guard lock(mutex_);
            item->connection_failed = result.connection;
            item->login_refused = result.login_refused;
        }
        return set(Status::failed, result.error, result.note);
    }
    if (result.outcome == fetch::Outcome::done) {
        // Settings → Downloads: check the copy against the server's checksum.
        bool check = false;
        {
            std::lock_guard lock(mutex_);
            check = verify_downloads_ && (!result.present || item->verify_pending);
            if (check) {
                item->verify_pending = true;
                item->phase = Phase::verifying;
                item->speed = 0;
                item->eta.reset();
                item->connections = 0;
            }
        }
        if (!check) {
            done_at(d.target, result.size);
            return set(Status::done, {}, result.present ? "already there, nothing fetched" : result.note);
        }
        dirty_ = true;
        // Against the server's file as this download fetched it: its size and time.
        const auto checked = verify::file(verify_request(*ctx, item, d.pool),
                                          verify::File{.path = item->path, .local = d.target, .size = result.size,
                                                       .modtime = result.modtime},
                                          item_stop);
        {
            std::lock_guard lock(mutex_);
            item->phase = Phase::none;
            if (!item_stop.stop_requested()) item->verify_pending = false;
        }
        if (!item_stop.stop_requested()) {
            const auto verdict = checked.files.front().verdict;
            if (verdict == verify::Verdict::differs || verdict == verify::Verdict::missing) {
                std::error_code ec;
                if (verdict == verify::Verdict::differs) std::filesystem::remove(d.target, ec); // not the server's file
                {
                    std::lock_guard lock(mutex_);
                    item->bytes = 0; // starts over: the row offers Retry, not Resume
                }
                return set(Status::failed, verdict == verify::Verdict::differs
                                               ? std::format("The downloaded copy {}, so it was deleted. Retry downloads it again.",
                                                             verify::summary(checked))
                                               : "The downloaded copy is gone. Retry downloads it again.");
            }
            {
                std::lock_guard lock(mutex_);
                item->check = verify::mark(checked);
            }
            done_at(d.target, result.size);
            return set(Status::done, {}, verify::summary(checked));
        }
    }
    StopReason reason{};
    {
        std::lock_guard lock(mutex_);
        reason = item->stop_reason;
    }
    set(reason == StopReason::cancel ? Status::cancelled : Status::paused);
}

verify::Request App::verify_request(const engine::Context& ctx, const std::shared_ptr<Item>& item,
                                    const std::shared_ptr<ssh::Pool>& download_pool) {
    verify::Request r;
    r.ctx = &ctx;
    r.connections = &connections_;
    r.server = item->remote;
    r.id = item->id;
    // Through grab's own client (RCLONE-REPLACEMENT.md, phase 5): the download's pool, shared with
    // Browse and searches, logs in once.
    if (download_pool) {
        r.pool = download_pool;
    } else if (auto target = engine::ssh_target(ctx)) {
        r.pool = pools_.get(item->remote, *target, connections_.budget(item->remote));
    } else {
        r.no_pool = target.error();
    }
    // A folder's "12 of 40", and its verified files saved now and then, so a crash keeps them.
    auto saved = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());
    r.on_progress = [this, item, saved](std::size_t done, std::size_t total) {
        {
            std::lock_guard lock(mutex_);
            item->verify_done = done;
            item->verify_total = total;
        }
        item->touched = true; // its files' ✓
        dirty_ = true;
        if (const auto now = std::chrono::steady_clock::now(); item->mode == Mode::folder && now - *saved >= std::chrono::seconds(2)) {
            *saved = now;
            request_save();
        }
    };
    return r;
}

queue_view::Pass App::refresh_folder(Item& item, std::vector<queue_view::Shadow>* shadow) {
    auto p = queue_view::pass(item.tree.files, shadow, item.tree.small_claim > 0);
    item.bytes = p.totals.bytes;
    item.total = p.totals.total;
    item.connections = item.tree.connections;
    item.counts = p.counts;
    item.held = p.held;
    item.left_files = p.left_files;
    item.left_bytes = p.left_bytes;
    return p;
}

bool App::meter(Item& item, speed::Clock::time_point now) {
    if (item.status != Status::running || item.phase != Phase::none) {
        if (!item.metered) return false;
        // Stopped, or listing, checking or verifying: it starts over when it fetches again.
        item.metered = false;
        item.speed_meter = {};
        item.pace = {};
        item.countdown = {};
        item.speed = 0;
        item.eta.reset();
        return true;
    }
    item.metered = true;
    const std::uint64_t received = item.received.load();
    item.speed_meter.sample(now, received);
    item.speed = item.speed_meter.rate();
    const bool holding = item.speed_meter.holding();
    if (holding && !item.speed_meter.foreseen()) {
        // A new limit (set_rate) whose speed doesn't show yet: the time left counts down on its
        // own, then goes to the first estimate from the new speed at once (speed::Countdown::hold).
        // A lower one than the speed then is known at once: its time left from the limit (ahead).
        item.eta = item.countdown.hold(now);
        return true;
    }
    const double rate = item.speed_meter.ahead();
    std::optional<double> left;
    if (item.mode == Mode::folder) {
        // Its files fetched (done or failed) and bytes come; its time left by both (speed::Pace).
        const auto finished = item.counts[static_cast<std::size_t>(folder::State::done)] +
                              item.counts[static_cast<std::size_t>(folder::State::failed)];
        // From its first bytes, as its speed: the time spent connecting isn't its pace (nor, after
        // a new limit, the second before its speed shows).
        if (item.speed_meter.since() && !holding) item.pace.sample(now, finished, received);
        left = item.pace.time_left(item.left_files, item.left_bytes, rate);
    } else if (item.total > item.bytes) {
        // A file: its bytes at its speed, after 5 s of them.
        left = speed::file_left(item.speed_meter.since(), now, item.total - item.bytes, rate);
    }
    item.eta = item.countdown.next(now, left);
    return true;
}

void App::new_names(Item& item) {
    auto names = std::make_shared<const queue_view::Names>(queue_view::names_of(item.tree.files, item.mapping));
    std::lock_guard lock(mutex_);
    item.names = std::move(names);
    item.gen = next_gen_++;
    item.touched = true;
    dirty_ = true;
}

void App::discard_folder_partials(const Item& item) const {
    if (!queue_row::allows(item.direction, queue_row::Act::discard_local)) return; // an upload's are on its server
    // A file another row writes too (save-to rules: a file row, or a folder row holding it) keeps
    // its partial download for that row.
    folder::discard_partials(item.path, item_dir(item), item.tree, rclone_remote_of(item.remote), item.mapping,
                             [&](const std::filesystem::path& target) { return written_by_another(item, target); });
}

std::shared_ptr<App::Item> App::twin_of(const Item& item) const {
    const auto key = queue_row::key(row_of(item));
    const auto it = std::ranges::find_if(items_, [&](const auto& o) {
        return o.get() != &item && o->direction == item.direction && o->remote == item.remote && o->path == item.path &&
               o->mode == item.mode && o->status != Status::done && o->status != Status::cancelled &&
               queue_row::key(row_of(*o)) == key;
    });
    return it == items_.end() ? nullptr : *it;
}

bool App::written_by_another(const Item& item, const std::filesystem::path& file) const {
    return std::ranges::any_of(items_, [&](const auto& o) {
        return o.get() != &item && !is_up(*o) && o->status != Status::done && o->status != Status::cancelled &&
               queue_row::writes(row_of(*o), file);
    });
}

int App::files_in_use(const Item* except) const {
    int used = 0;
    for (const auto& i : items_) {
        if (i.get() == except || i->status != Status::running) continue;
        used += i->mode == Mode::folder ? std::max(1, i->tree.files_at_once) : 1;
    }
    return used;
}

local::Mapping App::current_mapping() const {
    auto cfg = load_grab_config(config_path_);
    return cfg ? local::Mapping{.replace = cfg->defaults.name_replace} : local::Mapping{};
}

std::string App::rclone_remote_of(const std::string& server) const {
    if (auto cfg = load_grab_config(config_path_)) {
        for (const auto& r : cfg->remotes) {
            if (r.name == server) return r.rclone_remote;
        }
    }
    return server;
}

// Without the lock: the next flush counts the folder's files, once for all the events since.
void App::folder_event(Item& item, folder::Event e) {
    item.touched = true;
    dirty_ = true;
    if (e == folder::Event::checkpoint) request_save();
    // A file of it ended: the place may go to another download.
    if (e == folder::Event::changed) wake_.notify_all();
}

// A folder is listed once, then its files are fetched by folder::run (shared with the grab
// command). The whole folder is one user of its server's connection budget.
void App::run_folder(const std::shared_ptr<Item>& item, const std::stop_token& item_stop) {
    auto fail = [&](std::string error) {
        std::lock_guard lock(mutex_);
        item->status = Status::failed;
        item->error = std::move(error);
    };
    auto ctx = engine::load_context(config_path_, item->remote);
    if (!ctx) return fail(ctx.error());
    connections_.configure(item->remote,
                           connection_budget(item->remote, *ctx));

    folder::Job job;
    job.ctx = &*ctx;
    job.connections = &connections_;
    job.limiter = &down_limiter_;
    job.server = item->remote;
    job.id = item->id;
    job.weight = &item->weight;
    job.remote_path = item->path;
    job.dest = item->dest;
    job.on_event = [this, item](folder::Event e) { folder_event(*item, e); };
    // Its speed and time left, and the status bar's total, count the bytes as they come (flush).
    job.on_received = [this, item](std::uint64_t n) {
        item->received += n;
        received_ += n;
    };
    // Its files at once: what "At once" leaves of the files other downloads hold.
    job.files_at_once = [this, item] {
        std::lock_guard lock(mutex_);
        return std::max(1, parallel_ - files_in_use(item.get()));
    };
    // Walked and fetched through grab's own SSH client.
    auto target = engine::ssh_target(*ctx);
    if (!target) return fail(target.error());
    job.pool = pools_.get(item->remote, *target, connections_.budget(item->remote));
    job.retries = engine::retries(*ctx);
    job.mapping = item->mapping; // the names it started with, whatever Settings says now
    job.local_name = item->local_name; // numbered when another row had its name (queue_row::place)
    job.dir_is_dest = item->dir_is_dest; // a save-to rule's own folder: into its target itself
    {
        // Failed files kept from before a restart are tried again, as a restart did up to 0.21.
        std::lock_guard lock(mutex_);
        if (std::exchange(item->retry_failed, false)) {
            folder::retry_files(item->tree, false);
            item->touched = true;
        }
    }

    bool by_connection = false;
    if (auto listed = folder::list(job, item->tree, mutex_, item_stop, &by_connection); !listed) {
        {
            std::lock_guard lock(mutex_);
            item->connection_failed = by_connection;
            item->login_refused = item->tree.login_refused;
        }
        return fail(listed.error());
    }
    bool named = false;
    {
        std::lock_guard lock(mutex_);
        item->phase = Phase::checking;
        named = item->names && item->names->path.size() == item->tree.files.size();
    }
    if (!named) new_names(*item); // just listed: the page's rows come
    dirty_ = true;
    // Files already complete on disk (an earlier run, or downloaded before) are not fetched
    // again; big ones with a partial file continue from it.
    folder::mark_existing(job, item->tree, mutex_);
    // Different files already where some of the folder's go: asked about before anything is
    // fetched (it waits, paused), or answered already.
    if (!item_stop.stop_requested()) {
        const auto found = folder::conflicts(job, item->tree, mutex_);
        existing::Choice choice{};
        {
            std::lock_guard lock(mutex_);
            choice = item->existing;
        }
        if (!found.empty() && choice == existing::Choice::ask) {
            // A drive's root (a save-to rule's own folder into E:\) has no name: the server folder's.
            std::string folder_name = util::path_to_utf8(item_dir(*item).filename());
            if (folder_name.empty()) folder_name = remote_basename(item->path);
            std::vector<Asked> asked;
            for (const auto& c : found) {
                if (asked.size() == 5) break;
                asked.push_back(Asked{.name = folder_name + "/" + c.path,
                                      .size = c.size,
                                      .modified = util::parse_rfc3339_seconds(c.modtime),
                                      .mine = existing::local_file(c.local).value_or(existing::Local{}),
                                      .kind = {},
                                      .index = 0,
                                      .folder = {}});
            }
            std::lock_guard lock(mutex_);
            refresh_folder(*item);
            item->asked = std::move(asked);
            item->asked_count = found.size();
            item->status = Status::paused;
            item->waiting = std::format("{} already here differ{} from the server's. Resume to choose: replace, keep both, or skip.",
                                     found.size() == 1 ? "1 file" : std::format("{} files", found.size()),
                                     found.size() == 1 ? "s" : "");
            return;
        }
        if (!found.empty()) {
            {
                std::lock_guard lock(mutex_);
                folder::apply(choice, found, item_dir(*item), item->tree, item->mapping);
                refresh_folder(*item);
                item->touched = true;
            }
            if (choice == existing::Choice::keep_both) new_names(*item); // second-copy names
        }
        job.existing = choice;
    }
    // Free space, now that the folder's size is known: one that can't fit waits, paused, before
    // anything is fetched. Resume goes ahead (after freeing space, or anyway).
    if (!item_stop.stop_requested()) {
        bool check = false;
        std::uint64_t needed = 0;
        {
            std::lock_guard lock(mutex_);
            check = !item->space_ok && item->tree.listed;
            const auto t = folder::totals(item->tree);
            needed = t.total > t.bytes ? t.total - t.bytes : 0;
        }
        if (const auto free = check ? space::free_bytes(item->dest) : std::nullopt; free && needed > *free) {
            auto text = space::shortage(space::drive_of(item->dest), needed, *free);
            text[0] = 'N';
            std::lock_guard lock(mutex_);
            refresh_folder(*item);
            item->status = Status::paused;
            item->space_ok = true;
            item->waiting = text + ". Free some space and Resume, or Resume to download anyway.";
            return;
        }
    }
    std::ptrdiff_t done_before = 0; // files done before this run: whether it moved any
    {
        std::lock_guard lock(mutex_);
        item->phase = Phase::none; // fetching: the first file's start shows it
        done_before = std::ranges::count(item->tree.files, folder::State::done, &folder::File::status);
    }
    folder::run(job, item->tree, mutex_, item_stop);

    // Settings → Downloads: check what this download fetched against the server's checksums.
    std::string checked_note;
    if (!item_stop.stop_requested() && verify_downloads_) {
        bool any = false;
        {
            std::lock_guard lock(mutex_);
            any = std::ranges::any_of(item->tree.files, [](const folder::File& f) {
                return f.status == folder::State::done && f.fetched && !f.verified;
            });
            if (any) item->phase = Phase::verifying;
            item->verify_done = 0;
            item->verify_total = 0;
        }
        if (any) {
            dirty_ = true;
            const auto checked = folder::verify_files(job, item->tree, mutex_, verify_request(*ctx, item, job.pool), item_stop);
            {
                std::lock_guard lock(mutex_);
                item->phase = Phase::none;
                if (checked.files > 0 && !item_stop.stop_requested()) item->check = verify::mark(checked.report);
            }
            if (checked.files > 0 && !item_stop.stop_requested()) checked_note = checked.summary();
        }
    }

    bool cancelled = false;
    {
        std::lock_guard lock(mutex_);
        refresh_folder(*item);
        item->touched = true;
        if (item_stop.stop_requested()) {
            cancelled = item->stop_reason == StopReason::cancel;
            item->status = cancelled ? Status::cancelled : Status::paused;
        } else if (const auto o = folder::outcome(item->tree); o.failed > 0) {
            item->status = Status::failed;
            item->error = folder::failed_text(o, checked_note); // a failed row shows only this
            item->connection_failed = o.by_connection > 0;
            item->login_refused = item->tree.login_refused;
            item->reached = std::ranges::count(item->tree.files, folder::State::done, &folder::File::status) > done_before;
        } else {
            // Files paused one by one keep the folder paused until they are resumed or skipped.
            item->status = o.waiting > 0 ? Status::paused : Status::done;
            if (!checked_note.empty()) item->note = checked_note;
        }
        // Folders inside it the server wouldn't list: the rest comes, and the row's message says
        // what's missing (queue_item, "unreadable").
    }
    if (cancelled) {
        std::lock_guard lock(mutex_);
        discard_folder_partials(*item);
    }
}

json::Value App::queue_item(const Item& i, int position) const {
    Value v = Value::make_object();
    v.set("id", num(i.id));
    v.set("remote", str(i.remote));
    v.set("mode", str(i.mode == Mode::folder ? "folder" : "file"));
    v.set("path", str(i.path));
    v.set("name", str(i.name));
    v.set("dest", str(util::path_to_utf8(i.dest)));
    // Where it lands, or where When done's Move put it (section 9); an upload's source.
    v.set("local", str(util::path_to_utf8(i.moved.empty() || is_up(i) ? item_target(i) : i.moved)));
    if (!i.rule.empty() && !is_up(i)) v.set("rule", str(i.rule)); // the save-to rule that chose `dest`
    if (is_up(i)) {
        // An upload (UPLOADS.md 5.10): "↑ name → Server:/into".
        v.set("dir", str("up"));
        v.set("into", str(i.into));
        v.set("source", str(util::path_to_utf8(i.source)));
    }
    v.set("status", str(status_name(static_cast<int>(i.status))));
    if (!i.asked.empty()) v.set("ask", asked_json(i.asked, i.asked_count, is_up(i) ? &i.asked_taken : nullptr));
    v.set("bytes", num(static_cast<double>(i.bytes)));
    v.set("total", num(static_cast<double>(i.total)));
    // As the row shows them (speed::shown, whole seconds): a change it wouldn't show isn't sent.
    v.set("speed", num(static_cast<double>(speed::shown(i.speed))));
    v.set("eta", i.eta ? num(std::round(*i.eta)) : Value{});
    v.set("current", str(i.current));
    v.set("error", str(i.error));
    v.set("note", str(i.note));
    // A file download Skip ended by keeping the user's own file: done, but nothing of grab's to open.
    if (i.mode == Mode::file && i.status == Status::done && !i.finished && !is_up(i)) v.set("kept", Value::make_bool(true));
    if (!i.waiting.empty()) v.set("waiting", str(i.waiting)); // why it waits paused: a message row
    v.set("connections", num(i.connections));
    // Failed, waiting to be tried again by itself (auto_retry.hpp): in how many minutes (rounded
    // up, so the row changes once a minute), and which try of how many.
    if (const auto w = i.status == Status::failed ? auto_retry_.waiting(i.id) : std::nullopt) {
        const auto left = std::chrono::ceil<std::chrono::minutes>(w->at - auto_retry::Clock::now());
        Value retry = Value::make_object();
        retry.set("minutes", num(static_cast<double>(std::max<std::int64_t>(1, left.count()))));
        retry.set("next", num(w->next));
        retry.set("of", num(w->of));
        v.set("retry", std::move(retry));
    }
    // Listing, checking or verifying, while running (DOWNLOADS-UI.md 5.3), and the ✓ or ⚠ after a check.
    const char* phase = i.status == Status::running ? phase_name(static_cast<int>(i.phase)) : nullptr;
    if (phase != nullptr) v.set("phase", str(phase));
    if (i.check != verify::Mark::none) v.set("check", str(i.check == verify::Mark::ok ? "ok" : "warn"));
    // A folder's files checked so far: "Verifying 12/40".
    if (i.phase == Phase::verifying && i.mode == Mode::folder && i.verify_total > 0) {
        Value checked = Value::make_object();
        checked.set("done", num(static_cast<double>(i.verify_done)));
        checked.set("total", num(static_cast<double>(i.verify_total)));
        v.set("verified", std::move(checked));
    }
    v.set("priority", str(priority_name(i.weight.load())));
    if (position > 0) v.set("position", num(position)); // "Queued #2"
    if (i.mode == Mode::folder && i.tree.listed) {
        // Its files by state, for the folder's row, as the last pass over them counted; the files
        // themselves come by "watchFiles", of generation `gen` (DOWNLOADS-UI.md 6.3).
        auto count = [&](folder::State s) { return num(static_cast<double>(i.counts[static_cast<std::size_t>(s)])); };
        Value files = Value::make_object();
        files.set("total", num(static_cast<double>(i.tree.files.size())));
        files.set("queued", count(folder::State::queued));
        files.set("running", count(folder::State::running));
        files.set("paused", count(folder::State::paused));
        files.set("done", count(folder::State::done));
        files.set("failed", count(folder::State::failed));
        files.set("skipped", count(folder::State::skipped));
        // Big files waiting for its small files, which hold its connections ("Waiting").
        if (i.held > 0) files.set("held", num(static_cast<double>(i.held)));
        v.set("files", std::move(files));
        if (i.gen != 0) v.set("gen", num(i.gen));
        // Folders inside it the server wouldn't list, for a message row under it.
        if (!i.tree.unreadable.empty()) v.set("unreadable", str(folder::unreadable_text(i.tree.unreadable)));
    }
    if (i.expanded) v.set("expanded", Value::make_bool(*i.expanded)); // the user's ▸/▾
    // When done (section 9): the row's choices and how they stand.
    if (!is_up(i)) v.set("after", after_json(i));
    return v;
}

// Unfinished downloads and uploads from the last run come back paused, with their progress, in
// their order: queue.json's downloads and uploads.json's uploads at their places.
void App::restore_queue() {
    std::vector<SavedDownload> downloads;
    if (auto queue = read_queue(queue_path_); !queue) {
        // This run didn't load it, so its saves (at the latest when the window closes) must not
        // delete or replace it (review G212).
        set_aside("The saved download queue", queue_path_, queue.error(), "it starts empty");
    } else if (*queue) {
        downloads = std::move(**queue);
    }
    SavedUploads uploads;
    if (auto saved = read_uploads(uploads_path_); !saved) {
        set_aside("The saved uploads", uploads_path_, saved.error(), "they start empty");
    } else if (*saved) {
        uploads = std::move(**saved);
    }
    leftovers_ = std::move(uploads.leftovers);
    {
        // The folders uploads changed, for Browse; a week on, the file list has caught up.
        constexpr std::int64_t kept_for = 7 * 24 * 3600;
        const auto now = unix_now();
        std::lock_guard lock(browse_mutex_);
        for (const auto& c : uploads.changed) {
            if (c.ended + kept_for < now) continue;
            changed_folders_[{c.server, c.path}] = Changed{.ended = c.ended, .below = c.below};
        }
    }
    for (const auto& [up, k] : combined_order(downloads.size(), uploads.uploads)) {
        items_.push_back(up ? restored_upload(uploads.uploads[k]) : restored_download(downloads[k]));
    }
}

std::shared_ptr<App::Item> App::restored_download(const SavedDownload& saved) {
    auto item = std::make_shared<Item>();
    item->id = next_id_++;
    item->remote = saved.remote;
    item->mode = saved.mode == "folder" ? Mode::folder : Mode::file;
    item->path = saved.path;
    item->name = saved.name;
    item->dest = util::path_from_utf8(saved.dest);
    item->total = saved.total;
    item->space_ok = saved.space_ok;
    item->existing = existing::parse(saved.existing).value_or(existing::Choice::ask);
    item->local_name = util::path_from_utf8(saved.local_name);
    // The names it started with, whatever Settings says now: its partial files are found by them.
    item->mapping = local::Mapping{.replace = saved.name_replace};
    // A save-to rule's own folder goes on into its target; the rule only shows.
    item->dir_is_dest = item->mode == Mode::folder && saved.dir_is_dest;
    item->rule = saved.rule;
    item->expanded = saved.expanded;
    // Saved for an update's restart while running or queued: it goes on by itself. One saved for
    // its When done comes back done (section 9).
    item->status = saved.done ? Status::done : saved.resume ? Status::queued : Status::paused;
    item->weight = weight_of(saved.priority);
    item->servers = item->mode == Mode::file && saved.servers;
    if (item->mode == Mode::file) {
        if (auto p = fetch::saved_progress(item_target(*item), item->path, {}, rclone_remote_of(item->remote))) {
            item->bytes = p->first;
            item->total = p->second;
        }
    } else if (!saved.files.empty()) {
        const auto dir = item_dir(*item);
        for (const auto& f : saved.files) {
            auto c = folder::make_file(f.path, f.size, f.modtime);
            c.status = f.state == "done"      ? folder::State::done
                       : f.state == "skipped" ? folder::State::skipped
                       : f.state == "paused"  ? folder::State::paused
                       : f.state == "failed"  ? folder::State::failed
                                              : folder::State::queued;
            // A failed file shows with its error until the folder runs again (retry_failed).
            if (c.status == folder::State::failed) {
                c.error = f.error;
                item->retry_failed = true;
            }
            c.fetched = f.fetched;
            c.verified = f.verified;
            c.weight = weight_of(f.priority);
            if (!f.local.empty()) {
                c.local = util::path_from_utf8(f.local);
                c.big = true; // a second copy: grab writes it under that name
            }
            if (c.status == folder::State::done) c.bytes = c.size;
            else if (c.big) {
                if (auto p = fetch::saved_progress(folder::target_of(dir, c, item->mapping),
                                                   folder::child_remote_path(item->path, c.path),
                                                   {}, rclone_remote_of(item->remote))) {
                    c.bytes = p->first;
                }
            }
            item->tree.files.push_back(std::move(c));
        }
        item->tree.listed = true;
        refresh_folder(*item);
        item->names = std::make_shared<const queue_view::Names>(queue_view::names_of(item->tree.files, item->mapping));
        item->gen = next_gen_++;
    }
    if (item->mode == Mode::file && item->status == Status::done && item->servers) {
        // Open opens it as before the restart, when it is still there and grab's own (not the user's file
        // a Skip kept, nor one beside a Keep-both copy: When done never moves or opens those).
        std::error_code ec;
        const auto target = item_target(*item);
        if (const auto size = std::filesystem::file_size(target, ec); !ec) {
            item->finished = open_file::Finished{.path = target, .size = size};
        }
    }
    // When done (section 9): the choices; what was still to run when grab closed is planned again as grab
    // starts, and runs nothing by itself (its Move comes back "Move paused") until Resume, unless an
    // update's restart lets it go on (after_ready).
    item->after = after_done::Choices{.open = saved.open, .show = saved.show, .move_to = util::path_from_utf8(saved.move_to)};
    if (!saved.after.empty() && item->status == Status::done) {
        item->after_run.stage = after_done::Stage::ended;
        item->after_run.end = after_done::End::done;
        item->after_run.result = util::path_from_utf8(saved.after_result);
        item->after_run.existing = existing::parse(saved.after_existing).value_or(existing::Choice::ask);
        item->after_run.back = true;
        item->after_run.resume = saved.after_resume;
    }
    // A copy grab was killed in left its temp in the target: only that name, and only if it is one.
    if (const auto temp = util::path_from_utf8(saved.move_temp); !saved.move_temp.empty() && move_to::is_temp(temp, item->after.move_to)) {
        if (const auto why = move_to::remove_tree(temp); !why.empty()) log::write("when done", {item->name, "leftover", saved.move_temp, why});
    }
    return item;
}

// An upload goes on from its partial uploads' records; a folder's look at the server is made
// again when it runs (the server may have changed meanwhile).
std::shared_ptr<App::Item> App::restored_upload(const SavedUpload& saved) {
    auto item = std::make_shared<Item>();
    item->id = next_id_++;
    item->direction = queue_row::Direction::up;
    item->remote = saved.server;
    item->mode = saved.kind == "folder" ? Mode::folder : Mode::file;
    item->path = saved.path;
    item->name = saved.name;
    item->source = util::path_from_utf8(saved.source);
    item->into = saved.into;
    item->total = saved.total;
    item->up_existing = upload::parse_existing(saved.existing).value_or(upload::Existing::ask);
    item->expanded = saved.expanded;
    item->status = saved.resume ? Status::queued : Status::paused;
    item->weight = weight_of(saved.priority);
    item->resend = saved.resend; // its server copy differed: Resume replaces it, as Retry would
    if (item->mode == Mode::file) {
        if (auto p = upload::saved_progress(records_dir_, item->remote, item->path)) {
            item->bytes = p->first;
            item->total = p->second;
        }
    } else if (!saved.files.empty() || !saved.folders.empty()) {
        for (const auto& f : saved.files) {
            auto c = folder::make_file(f.path, f.size, f.modtime);
            c.status = f.state == "done"      ? folder::State::done
                       : f.state == "skipped" ? folder::State::skipped
                       : f.state == "paused"  ? folder::State::paused
                       : f.state == "failed"  ? folder::State::failed
                                              : folder::State::queued;
            if (c.status == folder::State::failed) {
                c.error = f.error;
                item->retry_failed = true;
            }
            c.fetched = f.fetched;
            c.verified = f.verified;
            c.weight = weight_of(f.priority);
            c.local = util::path_from_utf8(f.local); // a Keep-both name on the server
            if (f.resend) item->tree.resend.insert(item->tree.files.size());
            // Its own existing-file choice: the dialog's for it, or the answer when it turned up later.
            if (const auto own = upload::parse_existing(f.choice); own && *own != upload::Existing::ask) {
                item->tree.choices[item->tree.files.size()] = *own;
            }
            item->tree.files.push_back(std::move(c));
        }
        // Big files' bytes from their records, where they go (a Keep-both name too).
        const auto job = upload_job(*item);
        for (auto& c : item->tree.files) {
            if (c.status == folder::State::done) c.bytes = c.size;
            else if (c.big) {
                if (auto p = upload::saved_progress(records_dir_, item->remote, upload::target_of(job, c))) c.bytes = p->first;
            }
        }
        item->tree.folders = saved.folders;
        item->tree.made = saved.made;
        item->tree.temps.insert(saved.temps.begin(), saved.temps.end());
        item->tree.listed = true;
        refresh_folder(*item);
        item->names = std::make_shared<const queue_view::Names>(queue_view::names_of(item->tree.files));
        item->gen = next_gen_++;
    }
    adopt_leftovers(*item);
    return item;
}

namespace {

// A folder's files as queue.json keeps them, copied under the queue's lock in a compact form: each
// file's state and flags in two bytes and every time in one string; the names come from the
// immutable queue_view::Names, copied here only for a folder listed a moment ago without them.
struct SavedFiles {
    std::shared_ptr<const queue_view::Names> names;
    std::vector<std::string> paths;                                     // without names
    std::vector<std::pair<std::size_t, std::filesystem::path>> locals; // without names, by index
    std::vector<std::uint64_t> sizes;
    std::vector<folder::State> states;
    std::vector<std::uint8_t> flags; // 1: fetched, 2: verified (done files), 4: resend (an upload's)
    std::vector<std::uint8_t> weights; // priorities
    std::string times;
    std::vector<std::size_t> time_ends;
    std::vector<std::pair<std::size_t, std::string>> errors; // by index
    std::map<std::size_t, upload::Existing> choices; // an upload's files' own existing-file choices
};

// `resend`: an upload's files whose retry replaces grab's own copy (upload::Tree::resend); `choices`
// its files' own existing-file choices (upload::Tree::choices).
SavedFiles copy_files(const std::vector<folder::File>& files, const std::shared_ptr<const queue_view::Names>& names,
                      const std::set<std::size_t>& resend = {}, const std::map<std::size_t, upload::Existing>& choices = {}) {
    SavedFiles s;
    s.choices = choices;
    const auto n = files.size();
    if (names && names->path.size() == n) {
        s.names = names;
    } else {
        s.paths.reserve(n);
        for (std::size_t k = 0; k < n; ++k) {
            s.paths.push_back(files[k].path);
            if (!files[k].local.empty()) s.locals.emplace_back(k, files[k].local);
        }
    }
    s.sizes.reserve(n);
    s.states.reserve(n);
    s.flags.reserve(n);
    s.weights.reserve(n);
    s.time_ends.reserve(n);
    s.times.reserve(n * 25);
    for (std::size_t k = 0; k < n; ++k) {
        const auto& c = files[k];
        const bool done = c.status == folder::State::done;
        s.sizes.push_back(c.size);
        s.states.push_back(c.status);
        s.flags.push_back(static_cast<std::uint8_t>((done && c.fetched ? 1 : 0) | (done && c.verified ? 2 : 0) |
                                                    (resend.contains(k) ? 4 : 0)));
        s.weights.push_back(static_cast<std::uint8_t>(c.weight));
        s.times += c.modtime;
        s.time_ends.push_back(s.times.size());
        if (c.status == folder::State::failed) s.errors.emplace_back(k, c.error);
    }
    return s;
}

std::vector<SavedFile> saved_files(const SavedFiles& s) {
    std::vector<SavedFile> out;
    out.reserve(s.states.size());
    std::size_t time_at = 0;
    auto local = s.locals.begin(); // both by index
    auto error = s.errors.begin();
    for (std::size_t k = 0; k < s.states.size(); ++k) {
        SavedFile f;
        f.path = s.names ? s.names->path[k] : s.paths[k];
        f.size = s.sizes[k];
        f.modtime = s.times.substr(time_at, s.time_ends[k] - time_at);
        time_at = s.time_ends[k];
        switch (s.states[k]) {
        case folder::State::done: f.state = "done"; break;
        case folder::State::skipped: f.state = "skipped"; break;
        case folder::State::paused: f.state = "paused"; break;
        case folder::State::failed: f.state = "failed"; break;
        case folder::State::queued:
        case folder::State::running: f.state = "queued"; break; // a running one goes on from its partial file
        }
        f.fetched = (s.flags[k] & 1) != 0;
        f.verified = (s.flags[k] & 2) != 0;
        f.resend = (s.flags[k] & 4) != 0;
        f.priority = priority_name(s.weights[k]);
        if (s.names) {
            if (const auto it = s.names->local.find(k); it != s.names->local.end()) f.local = util::path_to_utf8(it->second);
        } else if (local != s.locals.end() && local->first == k) {
            f.local = util::path_to_utf8((local++)->second);
        }
        if (error != s.errors.end() && error->first == k) f.error = (error++)->second;
        if (const auto own = s.choices.find(k); own != s.choices.end() && own->second != upload::Existing::ask) {
            f.choice = std::string(upload::name(own->second));
        }
        out.push_back(std::move(f));
    }
    return out;
}

} // namespace

void App::save_queue() const {
    // The snapshot is taken under the file's lock too, so two savers can't write in the opposite
    // order of their snapshots and leave an older queue on disk (review G53).
    std::lock_guard file_lock(queue_file_mutex_);
    const auto started = std::chrono::steady_clock::now();
    std::vector<SavedDownload> unfinished;
    std::vector<SavedFiles> files; // by unfinished's index
    SavedUploads ups;
    std::vector<SavedFiles> up_files; // by ups.uploads' index
    {
        std::lock_guard lock(browse_mutex_);
        for (const auto& [at, c] : changed_folders_) {
            ups.changed.push_back(SavedChanged{.server = at.first, .path = at.second, .below = c.below, .ended = c.ended});
        }
    }
    double held = 0;
    {
        std::lock_guard lock(mutex_);
        const auto locked = std::chrono::steady_clock::now();
        std::size_t pos = 0; // the place among both
        for (const auto& i : items_) {
            // A done download is kept for its When done still to run (section 9).
            const bool after = after_done::pending(i->after_run.stage);
            if ((i->status == Status::done && !after) || i->status == Status::cancelled) continue;
            if (is_up(*i)) {
                SavedUpload u{.pos = pos++,
                              .server = i->remote,
                              .kind = i->mode == Mode::folder ? "folder" : "file",
                              .source = util::path_to_utf8(i->source),
                              .into = i->into,
                              .path = i->path,
                              .name = i->name,
                              .total = i->total,
                              .priority = priority_name(i->weight.load()),
                              .existing = i->up_existing == upload::Existing::ask ? std::string()
                                                                                  : std::string(upload::name(i->up_existing)),
                              .resume = resume_after_restart_ && i->resume_mark,
                              .expanded = i->expanded,
                              .files = {},
                              .folders = i->tree.folders,
                              .made = i->tree.made,
                              .temps = std::vector<std::string>(i->tree.temps.begin(), i->tree.temps.end()),
                              .resend = i->resend};
                up_files.push_back(copy_files(i->tree.files, i->names, i->tree.resend, i->tree.choices));
                ups.uploads.push_back(std::move(u));
                continue;
            }
            ++pos;
            SavedDownload d{i->remote, i->mode == Mode::folder ? "folder" : "file", i->path, i->name,
                            util::path_to_utf8(i->dest), i->total, {}, priority_name(i->weight.load())};
            d.resume = resume_after_restart_ && i->resume_mark;
            d.space_ok = i->space_ok;
            if (i->existing != existing::Choice::ask) d.existing = std::string(existing::name(i->existing));
            d.local_name = util::path_to_utf8(i->local_name);
            d.expanded = i->expanded;
            d.name_replace = i->mapping.replace;
            d.dir_is_dest = i->dir_is_dest;
            d.rule = i->rule;
            d.servers = i->mode == Mode::file && i->servers;
            d.done = i->status == Status::done;
            // When done: the choices, and once the download ended what of it is still to run.
            d.open = i->after.open;
            d.show = i->after.show;
            d.move_to = util::path_to_utf8(i->after.move_to);
            if (const AfterRun& r = i->after_run; after_done::pending(r.stage)) {
                d.after = r.stage == after_done::Stage::paused ? "paused" : "waiting";
                if (r.existing != existing::Choice::ask) d.after_existing = std::string(existing::name(r.existing));
                d.after_result = util::path_to_utf8(r.result);
                d.after_resume = resume_after_restart_ && r.resume;
                d.move_temp = util::path_to_utf8(r.temp);
            }
            files.push_back(copy_files(i->tree.files, i->names));
            unfinished.push_back(std::move(d));
        }
        ups.leftovers = leftovers_;
        // A running copy's temps and folders too: cut off (grab quitting, killed), it is undone at
        // the next start by the cleaner, which removes temps by their names and only empty folders.
        // (One also among leftovers_ is tried twice: the second finds it gone.)
        for (const auto& [token, u] : copy_undo_) {
            for (const auto& p : u.temps) ups.leftovers.push_back(SavedLeftover{.server = u.server, .kind = "temp", .path = p});
            for (const auto& p : u.folders) ups.leftovers.push_back(SavedLeftover{.server = u.server, .kind = "folder", .path = p});
        }
        held = ms_since(locked);
    }
    for (std::size_t k = 0; k < unfinished.size(); ++k) unfinished[k].files = saved_files(files[k]);
    for (std::size_t k = 0; k < ups.uploads.size(); ++k) ups.uploads[k].files = saved_files(up_files[k]);
    std::error_code ec;
    // queue.json as an older grab reads it: downloads only (UPLOADS.md 5.9).
    std::size_t bytes = 0;
    if (unfinished.empty()) {
        std::filesystem::remove(queue_path_, ec);
    } else {
        const auto text = queue_to_json(unfinished);
        bytes += text.size();
        report_save("the download queue", util::write_file_atomic(queue_path_, text), queue_unsaved_);
    }
    if (ups.uploads.empty() && ups.leftovers.empty() && ups.changed.empty()) {
        std::filesystem::remove(uploads_path_, ec);
    } else {
        const auto text = uploads_to_json(ups);
        bytes += text.size();
        report_save("the uploads", util::write_file_atomic(uploads_path_, text), uploads_unsaved_);
    }
    if (test_logging()) test_log(std::format("save lock={:.2f}ms total={:.0f}ms bytes={}", held, ms_since(started), bytes));
}

// ---- updates ------------------------------------------------------------------------------

void App::post_update() const {
    Value v = Value::make_object();
    v.set("type", str("update"));
    v.set("state", str(update_.state));
    v.set("version", str(update_.version));
    v.set("page", str(update_.page));
    v.set("phase", str(update_.phase));
    v.set("error", str(update_.error));
    v.set("completing", Value::make_bool(update_.completing));
    v.set("note", str(update_.note));
    post(v);
}

void App::maybe_check_updates() {
    if (update_checks_started_) return;
    update_checks_started_ = true;
    const auto current = update::parse_version(GRAB_VERSION).value_or(update::Version{});
    // An update that failed while no window followed it (an installer update closes the one that
    // started it) is shown until it is dismissed: "Update failed: <why>" with Try again.
    // This copy's (grab.exe and grab-gui.exe share a folder), not another copy's sharing %LOCALAPPDATA%.
    if (auto failed = update::pending_failure(update::result_path(), current, util::self_exe_path().parent_path())) {
        update_ = UpdateBanner{"failed", failed->to, {}, {}, failed->error, false, {}};
        if (update_.error.empty()) update_.error = std::format("grab update exited with code {}", failed->exit_code);
        post_update();
    } else if (auto seen = update::parse_version(state_.latest_version); seen && *seen > current) {
        // A newer release an earlier check found shows at once, without asking GitHub again.
        update_ = UpdateBanner{"available", update::to_string(*seen),
                               update::is_release_page(state_.latest_page) ? state_.latest_page : "", {}, {}, false, {}};
        post_update();
    }
    update_tick(); // the check at the start, when it is due
}

void App::update_tick() {
    if (!update_checks_started_) return; // the page's first init comes first: its banner, then the check
    const update::DailyTick at{.on = state_.update_check,
                               .busy = update_check_busy_ || update_.state == "running",
                               .last = state_.last_update_check,
                               .now = unix_now()};
    if (update::daily_tick(daily_, at, daily_times_)) start_update_check(false);
}

void App::start_update_check(bool manual) {
    // Check now while a check runs (the daily one's): that check's result is its answer.
    if (manual) update_check_asked_ = true;
    if (update_check_busy_.exchange(true)) return;
    update_check_thread_ = std::jthread([this, manual](std::stop_token stop) {
        std::optional<Activity> act(std::in_place, *this, "Checking GitHub for a grab update…", "update", !manual);
        auto result = update::check(true, stop);
        if (!result) act->failed();
        act.reset();
        if (stop.stop_requested()) return; // the window closes
        // Busy until the result is taken, on the UI thread: update_tick starts no check in between.
        host_.defer([this, result = std::move(result)] {
            update_check_busy_ = false;
            on_update_checked(result, std::exchange(update_check_asked_, false));
        });
    });
}

json::Value App::update_status_json() const {
    const auto current = update::parse_version(GRAB_VERSION).value_or(update::Version{});
    const auto seen = update::parse_version(state_.latest_version);
    Value v = Value::make_object();
    v.set("last", num(static_cast<double>(state_.last_update_check)));
    v.set("latest", str(seen ? update::to_string(*seen) : ""));
    v.set("newer", Value::make_bool(seen && *seen > current));
    // Whether What's new has that release's own page to open, or grab's releases (update::notes_page).
    v.set("page", Value::make_bool(seen && update::notes_page(state_.latest_page) != update::releases_page));
    v.set("failed", num(static_cast<double>(update_failed_.at)));
    v.set("error", str(update_failed_.error));
    return v;
}

void App::post_update_status() const {
    Value v = Value::make_object();
    v.set("type", str("updateStatus"));
    v.set("status", update_status_json());
    post(v);
}

void App::on_update_checked(const std::expected<update::Check, std::string>& result, bool manual) {
    Value msg = Value::make_object();
    msg.set("type", str("updateChecked"));
    if (!result) {
        // A failed check the window started by itself says so only in Settings → Updates' line;
        // update_tick tries again an hour later.
        update_failed_ = FailedCheck{.at = unix_now(), .error = result.error()};
        post_update_status();
        msg.set("ok", Value::make_bool(false));
        msg.set("text", str("Could not check: " + result.error()));
        if (manual) post(msg);
        return;
    }
    const auto& c = *result;
    const std::string latest = update::to_string(c.release.version);
    state_.last_update_check = unix_now();
    state_.latest_version = latest;
    state_.latest_page = c.release.page;
    update_failed_ = FailedCheck{.at = 0, .error = {}};
    save_state();
    post_update_status();
    // A failure stays until it is dismissed; its Try again installs the latest release anyway.
    if (update_.state != "running" && update_.state != "installed" && update_.state != "failed") {
        if (c.available()) {
            update_ = UpdateBanner{"available", latest, c.release.page, {}, {}, c.release.version == c.current, {}};
        } else if (update_.state == "available") {
            update_ = {};
        }
        post_update();
    }
    if (manual) {
        msg.set("ok", Value::make_bool(true));
        msg.set("available", Value::make_bool(c.available()));
        msg.set("text", str(!c.available()                  ? std::format("grab {} is up to date", update::to_string(c.current))
                            : c.release.version == c.current ? std::format("This folder lacks {}", util::join(c.missing, ", "))
                                                             : std::format("grab {} is available", latest)));
        post(msg);
    }
}

// `grab update` does the work (verify, then the installer or the portable swap). It runs on its
// own, outside grab-gui's job, because for the installer it closes grab-gui (and starts it again);
// its output, written to a file, tells the banner how far it got.
void App::start_update() {
    if (update_.state == "running") return;
    auto fail = [this](std::string why) {
        update_.state = "failed";
        update_.error = std::move(why);
        post_update();
    };
    std::error_code ec;
    const auto grab_exe = util::self_exe_path().parent_path() / L"grab.exe";
    if (!std::filesystem::is_regular_file(grab_exe, ec)) {
        return fail("grab.exe is missing next to grab-gui.exe; get grab from the release page");
    }
    const auto log = std::filesystem::temp_directory_path(ec) / std::format("grab-update-{}.log", GetCurrentProcessId());
    auto started = proc::start_independent(std::vector<std::string>{util::path_to_utf8(grab_exe), "update"}, log);
    if (!started) return fail(started.error());
    update_.state = "running";
    update_.phase = "checking";
    update_.error.clear();
    update_.note.clear();
    post_update();

    update_thread_ = std::jthread([this, child = std::move(*started), log](std::stop_token stop) mutable {
        std::uint64_t offset = 0;
        std::string pending; // output after the last line break
        std::string last_error;
        auto take = [&](std::string line) {
            if (line.ends_with('\r')) line.pop_back();
            if (const auto cr = line.rfind('\r'); cr != std::string::npos) line.erase(0, cr + 1); // curl's progress redraws
            if (update::phase_of(line) == update::Phase::failed) last_error = line.substr(update::text::error.size());
            host_.defer([this, line = std::move(line)] { on_update_line(line); });
        };
        auto read_new = [&] {
            std::ifstream in(log, std::ios::binary);
            if (!in) return;
            in.seekg(static_cast<std::streamoff>(offset));
            const std::string chunk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            offset += chunk.size();
            pending += chunk;
            for (std::size_t nl; (nl = pending.find('\n')) != std::string::npos;) {
                take(pending.substr(0, nl));
                pending.erase(0, nl + 1);
            }
        };
        std::optional<int> code;
        while (!(code = child.wait(std::chrono::milliseconds(250)))) {
            if (stop.stop_requested()) return; // grab-gui is closing; grab update carries on
            read_new();
        }
        read_new();
        if (!pending.empty()) take(pending);
        std::error_code rm;
        std::filesystem::remove(log, rm);
        host_.defer([this, exit_code = *code, last_error] { on_update_finished(exit_code, last_error); });
    });
}

void App::on_update_line(const std::string& line) {
    const auto phase = update::phase_of(line);
    if (phase == update::Phase::failed || phase == update::Phase::other) return;
    // A try GitHub failed shows ("GitHub answered 504 ...; trying again in 3 s (try 2 of 6)") until
    // one gets through or the next step starts.
    update_.note = phase == update::Phase::retrying ? line : std::string();
    switch (phase) {
    case update::Phase::checking: update_.phase = "checking"; break;
    case update::Phase::downloading: update_.phase = "downloading"; break;
    case update::Phase::verified: update_.phase = "verified"; break;
    case update::Phase::installing:
        // grab-gui is closed for the installer and started again afterwards (the close request
        // marks them too): running downloads stop there (partial files kept) and continue in the
        // new one.
        update_.phase = "installing";
        mark_for_restart(true);
        break;
    case update::Phase::done: update_.phase = "done"; break;
    case update::Phase::up_to_date: update_.phase = "up_to_date"; break;
    case update::Phase::retrying:
    case update::Phase::retried:
    case update::Phase::failed:
    case update::Phase::other: break;
    }
    if (update_.state == "running") post_update();
}

void App::on_update_finished(int exit_code, const std::string& last_error) {
    if (resume_after_restart_) mark_for_restart(false); // still here: nothing to continue after
    update_.note.clear();
    if (exit_code == 0 && update_.phase == "done") {
        update_.state = "installed"; // a portable swap, or an installer that left this window open
    } else if (exit_code == 0) {
        update_ = {}; // nothing newer after all
    } else {
        update_.state = "failed";
        update_.error = !last_error.empty() ? last_error : std::format("grab update exited with code {}", exit_code);
    }
    post_update();
}

void App::dismiss_update() {
    if (update_.state != "failed") return;
    update_ = {};
    std::error_code ec;
    std::filesystem::remove(update::result_path(), ec);
}

void App::restart_for_update() {
    std::error_code ec;
    const auto gui_exe = util::self_exe_path().parent_path() / L"grab-gui.exe";
    const auto log = std::filesystem::temp_directory_path(ec) / "grab-gui-restart.log";
    mark_for_restart(true);
    // "--restart PID": the new grab-gui waits for this one to exit instead of handing over to it.
    auto started = proc::start_independent(
        std::vector<std::string>{util::path_to_utf8(gui_exe), "--restart", std::to_string(GetCurrentProcessId())}, log);
    if (!started) {
        mark_for_restart(false);
        update_.state = "failed";
        update_.error = "cannot start grab again: " + started.error();
        post_update();
        return;
    }
    if (host_.quit) host_.quit(); // saves the queue again on the way out, still marked
}

void App::mark_for_restart(bool on) {
    {
        std::lock_guard lock(mutex_);
        for (auto& item : items_) {
            item->resume_mark = on && (item->status == Status::running || item->status == Status::queued);
            // When done's Moves go on by themselves too.
            const auto stage = item->after_run.stage;
            item->after_run.resume = on && after_done::busy(stage);
        }
    }
    resume_after_restart_ = on;
    save_queue();
}

// The banner's What's new: the release's own page only when it is under grab's own releases on
// GitHub, else grab's releases page (update::notes_page, as Settings → Updates' Release notes):
// a release's html_url can't send the browser anywhere else on github.com.
void App::open_release_page() const {
    const std::string page = update::notes_page(update_.page);
    ShellExecuteW(host_.hwnd, L"open", util::to_wide(page).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---- Settings → About, and Updates' "What's new" (SETTINGS.md 3.8, 3.10) ------------------------

void App::open_link(const std::string& which) const {
    const auto link = about::link_named(which);
    if (!link) return; // not one of grab's own pages: nothing is opened
    const std::string url = about::address(*link, state_.latest_page);
#ifndef NDEBUG
    // Tests: the address goes to this file, and no browser opens.
    if (const auto test = util::getenv_utf8("GRAB_TEST_OPENS"); test && !test->empty()) {
        const auto file = util::path_from_utf8(*test);
        const auto before = util::read_file(file).value_or("");
        if (auto noted = util::write_file_atomic(file, before + url + "\n"); !noted) {
            OutputDebugStringW(util::to_wide(noted.error()).c_str());
        }
        return;
    }
#endif
    ShellExecuteW(host_.hwnd, L"open", util::to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void App::post_licence(const std::string& which) const {
    const auto text = find_licence(which);
    if (!text) return; // not a licence grab has
    Value v = Value::make_object();
    v.set("type", str("licence"));
    v.set("which", str(which));
    v.set("text", str(std::string(*text)));
    post(v);
}

void App::copy_version_info() const {
    const std::string text = about::version_info(about::info(host_.webview_version ? host_.webview_version() : ""));
    Value v = Value::make_object();
    v.set("type", str("versionInfoCopied"));
    v.set("ok", Value::make_bool(copy_text(text)));
    v.set("text", str(text));
    post(v);
}

void App::open_settings_folder() const {
    std::error_code ec;
    std::filesystem::create_directories(config_path_.parent_path(), ec);
    show_in_explorer(config_path_); // grab.conf selected when there is one, else its folder
}

json::Value App::about_json() const {
    const auto info = about::info(host_.webview_version ? host_.webview_version() : "");
    Value v = Value::make_object();
    v.set("version", str(info.version));
    v.set("arch", str(info.arch));
    v.set("debug", Value::make_bool(info.debug));
    v.set("author", str(std::string(about::author)));
    v.set("windows", str(info.windows));
    v.set("webview2", str(info.webview2));
    v.set("libssh2", str(info.libssh2));
    v.set("openssl", str(info.openssl));
    v.set("settingsFolder", str(util::path_to_utf8(config_path_.parent_path())));
    return v;
}

// ---- the page's view of the queue (DOWNLOADS-UI.md 6) -------------------------------------------

void App::post_ui(std::string text) const {
    assert(GetCurrentThreadId() == ui_thread_ && "the queue's messages go from the UI thread");
    host_.post(std::move(text));
}

void App::flush() {
    if (!page_ready_) return; // its init asks for everything
    // What the downloads receive, all together, and what the servers acknowledged of the uploads:
    // the status bar's totals (↓, ↑), when either would show another value (speed::shown).
    // Nothing fetching or sending in a direction (as of the last flush): its 0 at once rather than
    // the fading of the last bytes.
    const auto now = speed::Clock::now();
    if (metering_down_) total_meter_.sample(now, received_.load());
    else total_meter_ = {};
    if (metering_up_) total_up_meter_.sample(now, sent_.load());
    else total_up_meter_ = {};
    if (const std::pair totals{speed::shown(total_meter_.rate()), speed::shown(total_up_meter_.rate())};
        totals != totals_posted_) {
        totals_posted_ = totals;
        post_ui(std::format(R"({{"type":"speed","total":{},"up":{}}})", totals.first, totals.second));
    }
    const bool full = std::exchange(queue_changed_, false);
    // A download that fetches has a new speed and time left at every flush, events or not.
    if (!dirty_.exchange(false) && !full && !metering_) return;
    struct Delta {
        int id = 0;
        int gen = 0;
        std::vector<queue_view::Row> rows;
    };
    std::vector<std::pair<int, Value>> rows;
    std::vector<Delta> deltas;
    std::vector<int> fresh; // shown folders with new names: their files go again
    std::size_t passed = 0; // files gone over
    int parallel = 0;
    double held = 0;
    {
        std::lock_guard lock(mutex_);
        const auto locked = std::chrono::steady_clock::now();
        int waiting = 0;
        bool metering_down = false;
        bool metering_up = false;
        for (const auto& i : items_) {
            const bool touched = i->touched.exchange(false);
            const auto w = watches_.find(i->id);
            Watch* watch = w == watches_.end() ? nullptr : &w->second;
            // Changes made while its chunks went had no shadow to diff against: they go now.
            const bool catch_up = watch != nullptr && !watch->send && std::exchange(watch->catch_up, false);
            if (i->mode == Mode::folder && i->tree.listed &&
                (full || touched || catch_up || i->status == Status::running)) {
                // The folder's totals and counts, and the shown files that changed, in one pass.
                const bool diff = watch != nullptr && !watch->send && watch->gen != 0 && watch->gen == i->gen;
                auto p = refresh_folder(*i, diff ? &watch->shadow : nullptr);
                passed += i->tree.files.size();
                if (!p.changed.empty()) deltas.push_back({i->id, i->gen, std::move(p.changed)});
            }
            if (watch != nullptr && !watch->send && i->names && i->gen != 0 && watch->gen != i->gen) fresh.push_back(i->id);
            if (meter(*i, now)) { // after the pass: a folder's files left
                if (is_up(*i)) metering_up = true;
                else metering_down = true;
            }
            rows.emplace_back(i->id, queue_item(*i, i->status == Status::queued ? ++waiting : 0));
        }
        metering_down_ = metering_down;
        metering_up_ = metering_up;
        metering_ = metering_down || metering_up;
        parallel = parallel_;
        held = ms_since(locked);
    }
    // The downloads: all of them when they came, went or moved, else the rows that changed.
    std::vector<std::pair<int, std::string>> texts;
    texts.reserve(rows.size());
    for (const auto& [id, v] : rows) texts.emplace_back(id, json::stringify(v));
    const auto changed = queue_view::changed_items(item_sent_, texts);
    std::size_t queue_bytes = 0;
    if (full || !changed.empty() || parallel != parallel_sent_) {
        std::string text = full ? R"({"type":"queue","items":[)" : R"({"type":"queueDelta","items":[)";
        bool first = true;
        auto add = [&](const std::string& t) {
            if (!first) text += ',';
            first = false;
            text += t;
        };
        if (full) {
            for (const auto& t : texts) add(t.second);
        } else {
            for (const auto k : changed) add(texts[k].second);
        }
        text += std::format(R"(],"parallel":{}}})", parallel);
        parallel_sent_ = parallel;
        queue_bytes = text.size();
        post_ui(std::move(text));
    }
    std::size_t delta_rows = 0;
    std::size_t delta_bytes = 0;
    for (const auto& d : deltas) {
        auto text = queue_view::file_delta_message(d.id, d.gen, d.rows);
        delta_rows += d.rows.size();
        delta_bytes += text.size();
        post_ui(std::move(text));
    }
    for (const int id : fresh) start_files(id);
    if (test_logging() && (queue_bytes > 0 || delta_bytes > 0)) {
        test_log(std::format("flush lock={:.2f}ms files={} {}={}B fileDelta={} rows {}B", held, passed,
                             full ? "queue" : "queueDelta", queue_bytes, delta_rows, delta_bytes));
    }
}

void App::watch_files(int id) {
    watches_[id] = Watch{}; // again after a fold or a reload: the whole list
    start_files(id);
}

// The first answer: every file as it is now, copied in a compact form under the lock, then sent
// in chunks. A folder not listed yet sends when it is (flush).
void App::start_files(int id) {
    const auto w = watches_.find(id);
    if (w == watches_.end()) return;
    auto send = std::make_shared<FilesSend>();
    double held = 0;
    {
        std::lock_guard lock(mutex_);
        const auto locked = std::chrono::steady_clock::now();
        const auto it = std::ranges::find(items_, id, [](const auto& i) { return i->id; });
        if (it == items_.end()) return;
        const Item& item = **it;
        if (!item.tree.listed || !item.names || item.gen == 0 || item.names->path.size() != item.tree.files.size()) return;
        send->names = item.names;
        send->gen = item.gen;
        send->snap = queue_view::snapshot(item.tree.files, item.tree.small_claim > 0);
        held = ms_since(locked);
    }
    if (test_logging()) test_log(std::format("first answer lock={:.2f}ms files={}", held, send->snap.rows.size()));
    w->second.gen = send->gen;
    w->second.shadow.clear();
    w->second.send = send;
    send_files_chunk(id, send);
}

// One chunk, the next on the next turn of the message loop, so input keeps flowing; once all went,
// the deltas go on from what was sent.
void App::send_files_chunk(int id, const std::shared_ptr<FilesSend>& send) {
    const auto w = watches_.find(id);
    if (w == watches_.end() || w->second.send != send) return; // folded, reloaded or sent again since
    post_ui(queue_view::files_message(id, send->gen, send->next, files_chunk, *send->names, send->snap));
    send->next += files_chunk;
    if (send->next < send->snap.rows.size()) {
        host_.defer([this, id, send] { send_files_chunk(id, send); });
        return;
    }
    w->second.shadow = std::move(send->snap.rows);
    w->second.send.reset();
    // The snapshot may be older than the files now (an action, a run's end, a new gen while the
    // chunks went): the next flush compares them.
    w->second.catch_up = true;
    dirty_ = true;
}

// One batch of skips at a time. Where the folder's files land is worked out once for the batch,
// so no partial download deleted takes one. A stop does what was asked for, then ends.
void App::run_discards(const std::stop_token& stop) {
    for (;;) {
        DiscardJob job;
        {
            std::unique_lock lock(discard_mutex_);
            discard_wake_.wait(lock, stop, [&] { return !discard_jobs_.empty(); });
            if (discard_jobs_.empty()) return;
            job = std::move(discard_jobs_.front());
            discard_jobs_.pop_front();
        }
        const auto reserved = queue_view::reserved_names(job.dir, *job.names);
        for (const auto& d : job.discard) fetch::discard(d.target, d.remote_path, reserved, job.rclone_remote);
    }
}

void App::request_save(bool now) {
    {
        std::lock_guard lock(save_mutex_);
        save_wanted_ = true;
        save_now_ = save_now_ || now;
    }
    save_wake_.notify_all();
}

// The saver: a save asked for waits until queue_save_gap after the last one ended, or ten times
// what that one took when that is longer (a 177,000-file folder's queue.json is about 20 MB). An
// urgent one (a download ended) skips the queue_save_gap floor but keeps the ten times, so many
// small downloads ending don't each write a big queue.json. A stop saves what was asked for at
// once, then ends.
void App::run_saves(const std::stop_token& stop) {
    for (;;) {
        {
            std::unique_lock lock(save_mutex_);
            save_wake_.wait(lock, stop, [&] { return save_wanted_; });
            if (!save_wanted_) return;
            // Woken again when an urgent request comes during the wait: its time is earlier.
            while (!stop.stop_requested()) {
                const auto at = save_now_ ? next_urgent_save_ : next_save_;
                const bool urgent = save_now_;
                if (save_wake_.wait_until(lock, stop, at, [&] { return save_now_ != urgent; })) continue;
                break;
            }
            save_wanted_ = false;
            save_now_ = false;
        }
        const auto started = std::chrono::steady_clock::now();
        save_queue();
        const auto ended = std::chrono::steady_clock::now();
        const auto took = ended - started;
        std::lock_guard lock(save_mutex_);
        next_save_ = ended + std::max<std::chrono::steady_clock::duration>(queue_save_gap, 10 * took);
        next_urgent_save_ = ended + 10 * took;
    }
}

bool App::test_logging() {
#ifndef NDEBUG
    static const bool on = !util::getenv_utf8("GRAB_TEST_FLUSH_LOG").value_or("").empty();
    return on;
#else
    return false;
#endif
}

void App::test_log([[maybe_unused]] const std::string& line) {
#ifndef NDEBUG
    static std::mutex m;
    static const auto path = util::path_from_utf8(util::getenv_utf8("GRAB_TEST_FLUSH_LOG").value_or(""));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    std::lock_guard lock(m);
    std::ofstream out(path, std::ios::app | std::ios::binary);
    out << ms << ' ' << line << '\n';
#endif
}

// Debug builds: a folder of `files` made-up files downloaded without a server or disk writes
// (run_fake), for the window's performance checks (DOWNLOADS-UI.md 14, C). One in 25 is a big
// file of 32 MiB, the others from 4 KiB to 1 MiB, a thousand to a folder. Saved in queue.json
// like any folder, so its size and saves can be measured; after a restart it is an ordinary
// paused folder of a server "test" that doesn't exist.
void App::add_fake_folder(std::size_t files) {
    auto item = std::make_shared<Item>();
    item->id = next_id_++;
    item->remote = "test";
    item->mode = Mode::folder;
    item->path = "/fake/synthetic";
    item->name = "synthetic";
    std::error_code ec;
    item->dest = std::filesystem::temp_directory_path(ec);
    item->fake = true;
    item->space_ok = true;
    item->tree.files.reserve(files);
    for (std::size_t k = 0; k < files; ++k) {
        const std::uint64_t size = k % 25 == 7 ? std::uint64_t{32} << 20 : 4096 + (k * 7919) % (std::uint64_t{1} << 20);
        item->tree.files.push_back(folder::make_file(std::format("dir{:03}/file{:06}.bin", k / 1000, k), size, "2026-01-01T00:00:00Z"));
    }
    item->tree.listed = true;
    refresh_folder(*item);
    item->names = std::make_shared<const queue_view::Names>(queue_view::names_of(item->tree.files));
    item->gen = next_gen_++;
    items_.push_back(std::move(item));
}

// GRAB_TEST_FAKE_FOLDER's download: every 100 ms 30 small files land (300 a second) and up to 8
// big files move on at 4 MiB/s each, until all are done or it is stopped, in the start order of a
// real one (folder::next_queued: priority, then folder order). Pause, Resume, Skip and a file's
// priority act as on a real one; the bytes count as received (its speed and the total).
void App::run_fake(Item& item, const std::stop_token& stop) {
    constexpr auto tick = std::chrono::milliseconds(100);
    constexpr double big_speed = 4.0 * 1024 * 1024;
    constexpr std::size_t landing = 30;
    constexpr std::size_t big_at_once = 8;
    std::vector<std::size_t> running; // big files
    std::mutex wait_m;
    std::condition_variable_any wait_cv;
    {
        std::lock_guard lock(mutex_);
        item.phase = Phase::none;
    }
    for (bool left = true; left && !stop.stop_requested();) {
        {
            std::lock_guard lock(mutex_);
            auto& files = item.tree.files;
            std::erase_if(running, [&](std::size_t k) {
                auto& f = files[k];
                if (f.status != folder::State::running) return true;
                if (f.stop_reason != folder::StopReason::none) { // paused or skipped
                    f.status = f.stop_reason == folder::StopReason::pause ? folder::State::paused : folder::State::skipped;
                    f.stop_reason = folder::StopReason::none;
                    f.speed = 0;
                    f.eta.reset();
                    return true;
                }
                const auto moved = std::min(f.size - std::min(f.bytes, f.size), static_cast<std::uint64_t>(big_speed / 10));
                f.bytes += moved;
                item.received += moved;
                received_ += moved;
                f.speed = big_speed;
                f.eta = static_cast<double>(f.size - f.bytes) / big_speed;
                if (f.bytes < f.size) return false;
                f.status = folder::State::done;
                f.fetched = true;
                f.speed = 0;
                f.eta.reset();
                return true;
            });
            while (running.size() < big_at_once) {
                const auto k = folder::next_queued(item.tree, true);
                if (!k) break;
                auto& f = files[*k];
                f.status = folder::State::running;
                f.stop = std::stop_source{};
                f.stop_reason = folder::StopReason::none;
                running.push_back(*k);
            }
            for (std::size_t landed = 0; landed < landing; ++landed) {
                const auto k = folder::next_queued(item.tree, false);
                if (!k) break;
                auto& f = files[*k];
                f.status = folder::State::done;
                item.received += f.size - std::min(f.bytes, f.size);
                received_ += f.size - std::min(f.bytes, f.size);
                f.bytes = f.size;
                f.fetched = true;
            }
            item.tree.files_at_once = static_cast<int>(running.size());
            left = !running.empty() || folder::next_queued(item.tree, false).has_value() ||
                   folder::next_queued(item.tree, true).has_value();
        }
        item.touched = true;
        dirty_ = true;
        std::unique_lock lock(wait_m);
        wait_cv.wait_for(lock, stop, tick, [] { return false; });
    }
    std::lock_guard lock(mutex_);
    for (auto& f : item.tree.files) {
        if (f.status != folder::State::running) continue;
        f.status = folder::State::queued;
        f.speed = 0;
        f.eta.reset();
    }
    ++item.tree.requeued;
    item.tree.files_at_once = 0;
    if (stop.stop_requested()) item.status = item.stop_reason == StopReason::cancel ? Status::cancelled : Status::paused;
    else item.status = folder::outcome(item.tree).waiting > 0 ? Status::paused : Status::done;
    refresh_folder(item);
    item.speed = 0;
    item.eta.reset();
    item.touched = true;
    dirty_ = true;
}

} // namespace grab::gui
