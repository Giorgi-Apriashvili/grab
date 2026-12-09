#pragma once

#include "after_done.hpp"
#include "auto_retry.hpp"
#include "browse.hpp"
#include "cli.hpp"
#include "existing.hpp"
#include "fetch.hpp"
#include "file_list.hpp"
#include "folder_job.hpp"
#include "gui_state.hpp"
#include "json.hpp"
#include "learned_limit.hpp"
#include "local_name.hpp"
#include "open_file.hpp"
#include "pins.hpp"
#include "play_stream.hpp"
#include "power.hpp"
#include "preview_jobs.hpp"
#include "queue_end.hpp"
#include "queue_row.hpp"
#include "queue_view.hpp"
#include "rate.hpp"
#include "saveto.hpp"
#include "schedule.hpp"
#include "server_files.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "space.hpp"
#include "speed.hpp"
#include "ssh_pool.hpp"
#include "ssh_read.hpp"
#include "unpack_rows.hpp"
#include "unpack_write.hpp"
#include "update.hpp"
#include "upload_check.hpp"
#include "upload_existing.hpp"
#include "upload_folder.hpp"
#include "verify.hpp"
#include "webview.hpp"

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <expected>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace grab::gui {

// The GUI's backend: answers the page's messages (see ui/app.js for the protocol), runs
// searches and the download queue on worker threads, and remembers GuiState.
class App {
public:
    // The queue-end choice as it stands (AFTER-DOWNLOAD.md 3.14, 3.15), for the tray: what is armed,
    // the countdown's action and seconds left while one runs, what the queue came to at its start,
    // and the words of a choice refused or of Windows refusing.
    struct WhenDone {
        queue_end::Action action = queue_end::Action::none;
        std::optional<queue_end::Action> counting;
        int seconds = 0;
        bool started = false; // the countdown started just now: the window comes out, a notification
        queue_end::Summary summary;
        std::string error;
    };

    struct Host {
        HWND hwnd = nullptr;
        std::function<void(std::string)> post;             // any thread: JSON to the page
        std::function<void(std::function<void()>)> defer;  // any thread: run on the UI thread
        // Worker thread: a download (or an upload: `up`) finished (ok) or failed (error says why);
        // not called for cancelled ones.
        std::function<void(const std::string& name, bool ok, const std::string& error, bool up)> on_finished;
        std::function<void()> quit; // UI thread: close the window and exit, even with downloads running
        // UI thread: Settings → Appearance changed (state().theme): the window follows at once.
        std::function<void()> theme_changed;
        // Any thread: a change to a server's files from Browse ended (its words, "Copying holiday";
        // ok, and what it said: "Done", the counts skipped or failed, or what went wrong). Not
        // while the window closes.
        std::function<void(const std::string& what, bool ok, const std::string& said)> on_change_ended;
        // UI thread: the WebView2 Runtime the page runs on ("131.0.2903.86"), for Settings → About;
        // empty when it isn't known.
        std::function<std::string()> webview_version;
        // Any thread: the unpack a download's "Downloaded" waited for ended (AFTER-DOWNLOAD.md 3.8):
        // the notification instead (unpack_rows::notice: "Downloaded and unpacked", or "Downloaded;
        // not unpacked" and why). An empty title: the last unpack waiting or running ended, with
        // nothing to tell (the tray's leaving goes by it, as by a download's end). When done's Move
        // (section 9) tells its end the same way: "Downloaded and moved to E:\Series", or an empty title.
        std::function<void(const std::string& title, const std::string& text, bool ok)> on_unpacked;
        // UI thread: the queue ended by itself and its countdown reached 0, or its Now was chosen
        // (AFTER-DOWNLOAD.md 3.13): Close grab, Sleep, Hibernate or Shut down. The queue and gui.json
        // are saved and the choice is back to Do nothing before it is called; the host releases its
        // keep-awake request and acts (src/power_act.cpp), off the UI thread for a sleep.
        std::function<void(queue_end::Action)> power;
        // UI thread: busy() turned true or false (3.12, without another grab), or Keep awake was
        // switched: the host keeps the PC awake while busy and state().keep_awake (3.16).
        std::function<void(bool busy)> busy_changed;
        // UI thread: the queue-end choice or its countdown changed (chosen, started, stopped, dropped,
        // cancelled, acted, refused): the tray follows, and a countdown's start brings the window out
        // with a notification. Not called for each second of a countdown (when_done() has them).
        std::function<void(const WhenDone&)> when_done;
    };

    App(Host host, std::filesystem::path config_path, std::filesystem::path state_path);
    ~App(); // close(), then joins the threads
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // UI thread, as the window closes: what must outlive the program is saved first (the window's
    // settings, the queue: running downloads come back paused, or go on after an update's
    // restart), then every thread is told to stop and every server connection is cut
    // (ssh::close_all_connections), so the destructor's joins end within moments, not after a
    // login stuck on a server that doesn't answer. Once; the destructor calls it too.
    void close();
    // UI thread: `grab update` closes the window to replace grab-gui and starts it again: the
    // running and queued downloads go on there by themselves.
    void will_restart() { mark_for_restart(true); }
    // UI thread: Windows ends the session (signing out, shutting down, an installer's Restart
    // Manager): closing gives a stopped copy only its cleanup's time, as for a restart. Whatever
    // it can't remove then is saved with the leftovers for the next start.
    void will_end_session() { ending_session_ = true; }
    // UI thread: Windows asks whether the session may end (WM_QUERYENDSESSION): a queue-end choice
    // and its countdown are dropped, so nothing sleeps or hibernates the PC in the middle of someone's
    // restart or sign-out (3.15). If the end is cancelled, it stays Do nothing: someone was at the PC.
    void session_ending();

    // UI thread: one message from the page, and the paths of the files WebView2 handed over beside
    // it (a drop's, "uploadDrop"; never taken from the message's text).
    void on_message(const std::string& json, std::vector<std::filesystem::path> paths = {});

    // What the tray icon follows: the downloads and uploads, and the change to a server's files
    // running from Browse (its words; empty: none). keeps_running() of it keeps grab-gui working
    // in the tray with its window closed.
    [[nodiscard]] TrayStatus tray_status() const;
    // The change running from Browse ("Copying holiday"), empty when none: a change counts until
    // its thread ends.
    [[nodiscard]] std::string running_change() const;
    // Whether grab has something left to do by itself (AFTER-DOWNLOAD.md 3.12): what keeps it working
    // in the tray (keeps_running: transfers queued or running, unpacks waiting or running, a failed
    // transfer waiting to be tried again, a Browse change), or an update running. The queue ends when
    // it turns false; keep-awake and Local\grab-busy follow it.
    [[nodiscard]] bool busy() const;

    // The queue's end (AFTER-DOWNLOAD.md part B), UI thread. The choice and its countdown now.
    [[nodiscard]] WhenDone when_done() const;
    // The choices this PC offers, as asked last (at the start and at each choice); `look_again`: who
    // else is signed in is looked at again first (the tray menu, as it opens).
    [[nodiscard]] power::Offers power_offers(bool look_again = false);
    // The page's whenDone {action} and the tray menu's choice: armed from now, or refused (with why,
    // to the page and the tray) when this PC can't do it now. Do nothing disarms.
    void choose_when_done(queue_end::Action a);
    // The countdown's Cancel (whenDoneCancel, the tray's "Cancel sleep"): the choice back to Do nothing.
    void cancel_when_done();
    // Its Now (whenDoneNow, the tray's "Sleep now"): acts at once.
    void when_done_now();
    // Windows says the PC is going to sleep (WM_POWERBROADCAST PBT_APMSUSPEND): the choice and any
    // countdown are dropped, back to Do nothing (3.15).
    void suspending();
    // The host's act came back refused by Windows (why): the page's banner and grab.log say so.
    void power_refused(queue_end::Action a, const std::string& why);
    [[nodiscard]] GuiState& state() { return state_; }
    void save_state() const;
    // gui.json saved as save_state does it, and how that went: for Settings' answer (post_setting).
    [[nodiscard]] std::expected<void, std::string> save_state_said() const;
    void post_import_banner();
    // UI thread: Windows' regional format changed (WM_SETTINGCHANGE "intl"): the page gets the new
    // date patterns ("locale"), for dates written like Windows (Settings → Interface).
    void locale_changed();
    // UI thread, every second: follows the speed schedule, and queues again the transfers whose
    // auto-retry is due (auto_retry_tick).
    void tick();
    // UI thread, every 250 ms, and at once after the user's actions: what changed in the queue
    // goes to the page (DOWNLOADS-UI.md 6.2). The downloads whole ("queue") when they came, went or
    // moved, else those whose row changed ("queueDelta"); the files of the folders the page shows
    // that changed ("fileDelta"), found in the same pass over a folder's files that counts its
    // totals; and the files of a shown folder that was just listed ("files"). Workers only mark
    // the queue as changed.
    void flush();
    // The page's https://grab.ui/preview/<remote>/<path>[?size=N&modified=T][&ahead] requests (the
    // viewer's images, text and PDFs; each part percent-encoded; the row's size and time, for the
    // cache; ahead: a neighbour fetched before it's shown): read through grab's own connections to
    // the server on a preview worker, or from the recent ones kept in memory. A request for a file
    // already being fetched joins that fetch. `reply` answers, from any thread.
    void preview_request(const std::string& url, std::function<void(WebResource)> reply);

    // Something the window may be waiting on, shown in the status bar while it runs: what grab is
    // doing (and the command running, on hover), with real progress where it can be counted, else
    // filled over the time the same step (`timing`, e.g. "lsjson:Box.Guest") took before. Any
    // thread; it ends when it goes out of scope, and its time is remembered unless it failed.
    class Activity {
    public:
        Activity(App& app, std::string text, std::string timing, bool background = false);
        ~Activity();
        Activity(const Activity&) = delete;
        Activity& operator=(const Activity&) = delete;
        void text(std::string text);
        // Counted progress with its message, in one update; the first one is sent at once.
        void progress(std::uint64_t done, std::uint64_t total, std::string text = {});
        void detail(std::string detail);
        // The step it times turned out to be another ("search:Main" became "find:Main" once the
        // way was chosen): its remembered time is that one's, and the bar's estimate follows.
        void timing(std::string key);
        void failed() { failed_ = true; }

    private:
        void send(bool force); // caller holds mutex_; at most ten updates a second

        App& app_;
        int id_ = 0;
        std::string timing_;
        std::chrono::steady_clock::time_point started_;
        std::mutex mutex_;
        std::string text_;
        std::string detail_;
        std::optional<std::uint64_t> done_;
        std::optional<std::uint64_t> total_;
        std::chrono::steady_clock::time_point sent_{};
        bool failed_ = false;
    };

private:
    // A video or audio file, in the program Windows plays it with: {remote, path}. On the Play
    // thread, where a new Play stops one still preparing (review G50).
    void play(const json::Value& msg);
    struct PlayJob {
        std::string remote;
        std::string path;
    };
    void run_plays(const std::stop_token& stop);
    // Through grab's own connections on every server (RCLONE-REPLACEMENT.md, phase 6): the warm
    // part first (the status bar shows it coming in), then the player.
    void run_play(const PlayJob& job, const std::stop_token& stop);

    // What a preview fetch holds while it runs and gives back once its answer went out: the reader
    // (its connections) and the viewer's seat on the server.
    struct PreviewHold {
        std::optional<ssh::Reader> reader;
        std::shared_ptr<ssh::Pool> pool;
        bool seated = false;
    };
    // A job from the queue, on a preview worker (preview::Previews: the cache again, the fetch,
    // every request that joined it answered), then its connections and seat given back.
    void run_preview(const std::shared_ptr<preview::Previews::Job>& job);
    // The fetch on grab's own connections, every server (RCLONE-REPLACEMENT.md, phase 6).
    [[nodiscard]] preview::Fetched preview_answer(const preview::Previews::Job& job, PreviewHold& hold);
    // The viewer's seat on `server`, which it keeps up to preview_seat_idle after a preview, so
    // flipping through images makes downloads step aside once, not for each image. A preview shown
    // takes it, else a free one, else waits for one as a download does (they step aside); a
    // neighbour fetched ahead takes it, else only a free one, waiting for either. False: stopped.
    bool take_viewer_seat(const std::string& server, const preview::Previews::Job& job, const std::stop_token& stop);
    void return_viewer_seat(const std::string& server);
    // Gives back the viewer's seats idle longer than preview_seat_idle. UI thread (tick).
    void release_viewer_seats();
    // A server saved, trusted or removed: its previews kept go (review G36) and the login the
    // previews remembered as failed is tried again (Pool::acquire_remembered).
    void forget_server_previews(const std::string& server);
    // A server removed, or moved to another user, host or port: also its pool (Pools::forget) and
    // what the window learned for it, its connection limit and timings (G122; server_ops drops
    // the saved ones).
    void forget_server(const std::string& server);
    // `first`: ahead of the jobs queued already (the preview shown now).
    void queue_preview(std::function<void()> job, bool first = false);
    void run_preview_jobs(const std::stop_token& stop);
    // A plaintext password or passphrase, overwritten when it is dropped.
    class Secret {
    public:
        Secret() = default;
        explicit Secret(std::string s) : s_(std::move(s)) {}
        ~Secret() { wipe(); }
        Secret(Secret&& o) noexcept : s_(o.s_) { o.wipe(); } // copy, then wipe: no stray bytes
        Secret& operator=(Secret&& o) noexcept {
            if (this != &o) {
                wipe();
                s_ = o.s_;
                o.wipe();
            }
            return *this;
        }
        Secret(const Secret&) = delete;
        Secret& operator=(const Secret&) = delete;
        [[nodiscard]] const std::string& value() const { return s_; }
        [[nodiscard]] bool empty() const { return s_.empty(); }
        void wipe() {
            SecureZeroMemory(s_.data(), s_.size());
            s_.clear();
        }

    private:
        std::string s_;
    };

    // A server change waiting for the user to trust the host key.
    struct Pending {
        enum class Kind { add, edit, trust } kind = Kind::add;
        servers::NewServer server; // its proxy's password left out: in proxy_secret
        Secret secret;
        Secret proxy_secret; // the proxy's password as typed in the form
        server_ops::HostKeys keys;
        // Beside the fingerprints: the keys were read through a proxy and one isn't pinned yet
        // (server_ops::fetch_note).
        std::string note;
        bool moved = false; // an edit to another user, host or port
    };
    enum class Status { queued, running, paused, done, failed, cancelled, skipped };
    // What a running download does besides fetching, for its Status (DOWNLOADS-UI.md 5.3): a
    // folder is listed, then checked (files already here, the question about different ones, the
    // free space); a finished download is checked against the server's checksums.
    enum class Phase { none, listing, checking, verifying };
    // Why a running download is being stopped.
    enum class StopReason { none, pause, cancel };
    // A file already there that a download would replace, for the question; for an upload's
    // question, a file on the server its upload would replace (UPLOADS.md 5.5), `mine` the local
    // file, `kind` how they compare (upload::kind_name) and `index` the folder's file it is.
    struct Asked {
        std::string name; // as shown: the file's name, or its path in the folder
        std::uint64_t size = 0;
        std::optional<std::int64_t> modified; // the server's, Unix seconds
        existing::Local mine;
        std::string kind = {}; // uploads only
        std::size_t index = 0; // a folder upload's file (Tree::files' index)
        // A Download's file: the folder on this PC it goes into, when its picks go to more than
        // one (save-to rules), so two files named alike are told apart; "" otherwise.
        std::string folder = {};
    };

    // A download's "When done" once it ended (AFTER-DOWNLOAD.md section 9; app_after.cpp), under mutex_:
    // where it stands, what its plan (after_done::plan) said once its sets were over, and its Move.
    struct AfterRun {
        after_done::Stage stage = after_done::Stage::none;
        after_done::End end = after_done::End::other;
        // The plan: what the Move moves (queue.json "afterResult" while it waits), whether that is a
        // folder, and whether Open and Show run after it (they run on where it ended up).
        std::filesystem::path result;
        bool folder = false;
        bool open = false;
        bool show = false;
        std::filesystem::path shown;
        std::uint64_t turn = 0; // its Move's place in the mover's queue
        // Moving: bytes copied of all (a copy to another drive; a rename has none).
        std::uint64_t done = 0;
        std::uint64_t total = 0;
        std::filesystem::path to; // moved: where the result is now
        std::string error;        // not moved: why; paused with the question: its words
        std::string note;         // what Open said when it didn't open ("Not opened: it's a program. ..."), and a Move's note
        std::string not_opened;   // what Open said, for grab.log's line once it ends (on where the result is then)
        bool restart = false;     // paused by grab closing: "Move paused", Resume to move
        // Came back from a restart: nothing of it runs by itself (a Move comes back paused) until Resume,
        // unless an update's restart (`resume`, queue.json "afterResume") let it go on.
        bool back = false;
        bool resume = false;
        bool notice = false; // its "Downloaded" notification waits for the Move, which says where it went
        // The answer to the Move's question about a name taken in the target, and the question's file.
        existing::Choice existing = existing::Choice::ask;
        std::vector<Asked> ask;
        std::string ask_mine; // what is at its name in the target: "file" or "folder"
        // While moving: why it is being stopped, the stop, and a copy's temp (queue.json "moveTemp"; also
        // one a stopped copy couldn't remove, until it is removed).
        StopReason stop_reason = StopReason::none;
        std::stop_source stop;
        std::filesystem::path temp;
        // Another row's Move carries this row's result (the file rows of one set): that row's id, whose
        // state this row shows and whose Pause, Resume and Cancel this row's act on.
        int with = 0;
    };

    // An archive set downloads bring (AFTER-DOWNLOAD.md 3.3, 3.8; app_unpack.cpp): where it is, the
    // rows that bring it, its state as they show it. Shared by those rows (Item::sets) and the
    // window's list of sets (unpack_sets_), all under mutex_.
    struct UnpackSet {
        std::filesystem::path root; // the folder `first` is below: a folder row's own folder, a file row's dest
        std::string first;          // its first part's path below `root`, '/' between folders
        bool folder_row = false;    // a folder download's (its parts are the folder's files), else file rows'
        std::vector<int> rows;      // the rows that bring it: its folder row, or the file rows of its parts
        // The set as last found, and each part's file there: a file row's id, or a folder's file
        // index (-1: none), and whether it was on disk; so a change to a row decides it again
        // without the disk (review_sets). Empty until found (a set restored from queue.json).
        unpack_set::Set set;
        std::vector<int> refs;
        std::vector<bool> on_disk;
        // File rows still bringing an .sfv to its folder when it was found: it waits for them (their
        // names may tell of more parts), and review_sets lets it go when they end otherwise.
        std::vector<int> sfv_rows;
        unpack_rows::SetView view; // its state and what its rows show
        std::uint64_t turn = 0;    // when it became ready: the unpack queue's order (FIFO)
        bool asked = false;        // the row menu's Unpack: unpacked whatever grab's own rules say (queue.json "asked")
        // Waiting for its turn or unpacking when an update's restart was marked: it goes on by itself
        // after the restart (queue.json "resume"), as the downloads marked so do.
        bool resume = false;
        bool dropped = false;      // cancelled because a part's download was: waits again after its Retry
        // The answer to its question about files already there, and the question's files.
        existing::Choice existing = existing::Choice::ask;
        std::vector<Asked> ask;
        std::size_t ask_count = 0;
        // While its child runs: why it is being stopped, and the stop.
        StopReason stop_reason = StopReason::none;
        std::stop_source stop;
    };

    // A download, or an upload (UPLOADS.md 5.10): both share the queue, its ids, its order and the
    // server's connection budget. An upload's `remote` is its server, `path` where it goes there
    // (grab's form), `source` the local file or folder it sends, `into` the server folder it goes
    // into; `dest` and what a download keeps of its local copy are unused.
    struct Item {
        int id = 0;
        queue_row::Direction direction = queue_row::Direction::down;
        std::string remote;
        Mode mode = Mode::file;
        std::string path;
        std::string name;
        std::filesystem::path dest;
        std::filesystem::path source;
        std::string into;
        Status status = Status::queued;
        std::uint64_t bytes = 0;
        std::uint64_t total = 0;
        // While it fetches (meter): what came over about the last 5 s, and its time left.
        double speed = 0;
        std::optional<double> eta;
        int connections = 0;
        std::string current;
        std::string error;
        std::string note;
        // Why it waits paused for the user (the question about files already there, or the free
        // space): its own message row. The note is plain information for the Status tooltip.
        std::string waiting;
        std::stop_source stop;
        StopReason stop_reason = StopReason::none;
        // Bandwidth priority as a weight: high 4, normal 2, low 1. Atomic: running streams
        // read it at every limiter request.
        std::atomic<int> weight{2};
        // Running or queued when an update decided to restart grab-gui: saved to continue by
        // itself afterwards (it may be paused by the shutdown before the last save).
        bool resume_mark = false;
        // While running: listing or checking (folders), or verifying, which is checking against
        // the server's checksum; a file whose check was stopped (paused) is checked when it
        // resumes, although it is complete on disk.
        Phase phase = Phase::none;
        bool verify_pending = false;
        // A folder being checked: its files with their result so far, of how many.
        std::size_t verify_done = 0;
        std::size_t verify_total = 0;
        // What the last check found, for the row's ✓ or ⚠ (verify::mark).
        verify::Mark check = verify::Mark::none;
        // The free-space check is done: "Download anyway" was chosen, or Resume after the check
        // paused it (a folder too big for the drive once listed).
        bool space_ok = false;
        // A different file already at a target: what to do. Answered before queuing, or when a
        // folder was listed; ask = not answered (it then waits paused with the question).
        existing::Choice existing = existing::Choice::ask;
        // An upload's file already on the server: what to do (the dialog's For all, or a picked
        // file's own choice; a folder's files with their own are in tree.choices). Ask: nothing
        // was there when the dialog looked and the setting is Ask, so a file that turns up there
        // makes it wait with the question. And a file whose copy there verify found different:
        // its retry replaces that copy, grab's own.
        upload::Existing up_existing = upload::Existing::skip;
        bool resend = false;
        std::filesystem::path local_name; // a file's Keep-both name, instead of the server's
        // How a download names what it writes on this PC: [grab] name_replace when it was added
        // (local::Mapping; queue.json "nameReplace"), so a change in Settings never renames a
        // download already in the list and its partial files keep their names. Uploads: the
        // look-alikes, unused.
        local::Mapping mapping;
        // A save-to rule's own folder: its files land in `dest` itself (queue_row::Row::dir_is_dest;
        // queue.json "dirIsDest"). And the folder of the rule that chose `dest`, for showing
        // (queue.json "rule"); "" Save to or Download to….
        bool dir_is_dest = false;
        std::string rule;
        // A done file download: the server's copy it left (fetched, already there, or a copy an
        // earlier Keep both kept) and its size, which Open opens. Unset otherwise, and when Skip
        // kept the user's own file there.
        std::optional<open_file::Finished> finished;
        // Waiting for that answer: some of the files concerned, and how many there are; an
        // upload's also counted by how they compare.
        std::vector<Asked> asked;
        std::size_t asked_count = 0;
        upload::Taken asked_taken;
        // Folders: their files once listed (under mutex_); an upload's as walked, with what it adds
        // (upload::Tree), which a download leaves empty.
        upload::Tree tree;
        // A listed folder's file names, which the page's rows, queue.json and the actions by index
        // read without the lock, and their generation, which the page's "files" and actions carry:
        // new when the folder is listed or restored, or its files' local names change (Keep both).
        std::shared_ptr<const queue_view::Names> names;
        int gen = 0;
        std::array<std::size_t, 6> counts{}; // its files by folder::State, as the last pass counted
        std::size_t held = 0;          // its big files waiting for its small files (queue_view::Pass)
        std::size_t left_files = 0;    // its files still to come, and their bytes, as the last pass counted
        std::uint64_t left_bytes = 0;
        // Its files changed since the last flush (a pass over them is due); set without mutex_.
        std::atomic<bool> touched{false};
        // The payload bytes it received, every READ's reply (small and big files alike) counted as
        // it comes: its speed and time left follow it (meter, speed.hpp). Any thread.
        std::atomic<std::uint64_t> received{0};
        // UI thread (flush), while it fetches: its speed, the pace its time left is learned from,
        // and the time left as shown. `metered`: they hold something, dropped once it stops.
        speed::Meter speed_meter;
        speed::Pace pace;
        speed::Countdown countdown;
        bool metered = false;
        // The user's ▸/▾ in the Downloads table, kept in queue.json; unset: the default rule.
        std::optional<bool> expanded;
        // Restored with failed files: they are queued again when it runs, as a restart did.
        bool retry_failed = false;
        // Its last run failed by its connection to the server (fetch::Result::connection; a
        // folder's listing, or some of its files): auto-retry may try it again (auto_retry.hpp).
        // Set by the run, read when it ends.
        bool connection_failed = false;
        // Its last run failed, but not by its connection, and moved some files: the server
        // answered (auto_retry::End::reached). Set by a folder's run, read when it ends.
        bool reached = false;
        // When the user last paused or skipped some of a folder's files (fileAction), under mutex_:
        // the row's end soon after is the user's, not one by itself (AFTER-DOWNLOAD.md 3.12).
        std::optional<std::chrono::steady_clock::time_point> stopped_files_at;
        bool fake = false; // debug builds: GRAB_TEST_FAKE_FOLDER's folder, whose files advance by themselves
        // Unpacking (AFTER-DOWNLOAD.md, chunk 2; downloads only). Whether its sets unpack: the switch
        // when it was added, or the row menu's Unpack and Don't unpack (queue.json "unpack").
        bool unpack_wanted = false;
        // A file download whose last run fetched its file, not "already there" (queue.json "fetched"),
        // and whether it ended with the server's file at its name (queue.json "servers"): not a Skip
        // that kept the user's own file, nor a Keep-both copy under another name. Only such a file
        // counts as grab's own (3.3), and only it is ever removed or deleted.
        bool fetched = false;
        bool servers = false;
        // Its download ended, and its sets are still being found (unpack_after): the tray counts it as
        // running meanwhile, so nothing sees an idle queue between a download's end and its unpack.
        bool ending = false;
        // The archive sets it brings, and whether its "Downloaded" notification waits for them (3.8).
        std::vector<std::shared_ptr<UnpackSet>> sets;
        bool notice_waits = false;
        // A file download whose set unpacked: what Show selects (the one file, or the folder or file
        // the archive's files went into), and what Open opens when it isn't a file (Item::finished is
        // the one file then).
        std::filesystem::path unpacked;
        // "When done" (AFTER-DOWNLOAD.md section 9): the row's choices beside unpack_wanted (queue.json
        // "open", "show", "moveTo"), set while its download is unfinished, and how they stand once it ended.
        after_done::Choices after;
        AfterRun after_run;
        // Where its Move put the result: a folder row's folder (its Open and its files' Show go there), a
        // file row's file when nothing was unpacked (Show selects it; Item::finished and unpacked follow
        // the move themselves).
        std::filesystem::path moved;
        // Whether it brings archives (after_done::brings_archives), for the folder's names of generation
        // `archives_gen`: worked out again when a folder's names change.
        mutable std::optional<bool> archives;
        mutable int archives_gen = -1;
    };

    void post(const json::Value& message) const;
    // The answer to a change Settings made (SETTINGS.md 3.11): {type, <key>: the value grab holds
    // now}, with `error` when gui.json couldn't be saved (the value holds until grab closes all the
    // same), so the page says "Saved" only once it is.
    struct SettingAnswer {
        std::string_view type; // the message's type: "verify"
        std::string_view key;  // the value's key in it: "on"
    };
    void post_setting(SettingAnswer answer, json::Value value, const std::expected<void, std::string>& saved) const;
    void send_init();
    void start_search(const json::Value& msg);
    // A search of one server, or of all ("*"). `update`: the same search again after a file list
    // was refreshed; it never starts another refresh. `under`: a search below a folder, of one
    // server, for folders and files at once. `both`: folders and files at once (req.mode unused),
    // from a server's top or All servers'.
    void run_search(int id, const std::string& remote, const engine::SearchRequest& req, bool update, bool both,
                    const std::optional<std::string>& under);
    // Folders and files below `under`: from the server's list when it holds that folder, else
    // live with the folder as the only root. Notes where the answer came from in `status`.
    [[nodiscard]] std::expected<std::vector<engine::Hit>, std::string> search_below(
        const engine::Context& ctx, const std::string& server, const engine::SearchRequest& req,
        const std::string& under, bool update, const proc::RunOptions& run, json::Value& status);
    // A search, list or Browse through grab's own SSH client on `server`: its pool
    // (the budget configured first), shared with the downloads, and a seat of one connection
    // taken from the budget into `seat` now (fetch::Listing, review G191), which a walk widens to
    // up to 8 (GrabSide::walk_seat). Any thread.
    [[nodiscard]] std::expected<engine::GrabSide, std::string> grab_side(const engine::Context& ctx,
                                                                         const std::string& server,
                                                                         std::optional<fetch::Listing>& seat,
                                                                         std::stop_token stop);

    // How Browse gets a folder's rows: `newest`, from the file list or this session's live listing,
    // whichever is newer (listed live when neither has it); `live`, listed from the server now
    // (Refresh, F5), its failure shown; `fresh`, listed from the server as Settings → Interface's
    // "List each folder from the server when I open it" asks (SETTINGS.md 3.6), unless it was in
    // the last fresh_for seconds (a double-click, Back then Forward), with the newest rows standing
    // in when the server can't be reached (the browse answer's `unreached`), at once while it
    // couldn't in the last minute.
    enum class Listing { newest, live, fresh };
    static constexpr std::int64_t fresh_for = 5;
    // Browse mode: a folder of one server, from its file list when the list holds the folder's
    // contents, else listed live (kept for the session per server and folder). One request at a
    // time on browse_thread_; a new one stops the last. `top`: the server's top; `listing`: where
    // its rows come from; `update`: the same folder again after its list was refreshed; `typed`:
    // `path` was typed in the address bar (a file's path opens its folder; an error leaves the
    // folder on screen as it was); `pin`: `path` is a pin's from Quick access, taken exactly as
    // saved, never through browse::address_path, and otherwise opened as a typed one (PINS.md 3.3).
    // The answer says which (`typed`, `pin`).
    void run_browse(int id, const std::string& remote, const std::string& path, bool top, Listing listing, bool update,
                    bool typed, bool pin);
    // Folder names for the address bar's suggestions, from the list and this session's live
    // listings; never from the server. Without a list it starts fetching one ("later": ask again).
    void suggest(const std::string& remote, const std::string& path);
    struct LastBrowse {
        int id = 0;
        std::string remote;
        std::string path;
        bool top = false;
        bool typed = false;
        bool pin = false;
    };
    struct LiveFolder {
        std::vector<browse::Item> items;
        std::int64_t listed = 0; // Unix seconds
    };

    // Saved file lists (file_list.hpp), one per server, all under lists_mutex_.
    struct ListSlot {
        bool loaded = false; // read from disk once
        std::shared_ptr<const file_list::List> list;
        std::shared_ptr<const browse::Index> index; // the list's folders, built on the first browse
        bool refreshing = false;
        // A change on the server came while it was being fetched: fetched again once it ends.
        bool again = false;
        std::string error; // why the last refresh failed
        int failures = 0;  // refreshes failed in a row
        std::chrono::steady_clock::time_point retry_after{}; // no automatic refresh before
    };
    ListSlot& list_slot(const std::string& server); // caller holds lists_mutex_
    // The server's list, if it fits `ctx`, with its browse index; any thread.
    struct ListView {
        std::shared_ptr<const file_list::List> list;
        std::shared_ptr<const browse::Index> index;
    };
    [[nodiscard]] ListView list_view(const std::string& server, const engine::Context& ctx);
    // Fetches a new list in the background; any thread. `asked`: the user's Refresh, which goes
    // ahead even while a failed one waits to be tried again.
    void start_refresh(const std::string& server, bool asked = false);
    void on_list_refreshed(const std::string& server); // UI thread: shows the last search again
    void prune_lists();                                // drops lists of servers no longer configured
    // Download (or Download to…): {dest, once, rememberAs, groups: [{remote, mode, items}], existing,
    // force} (SAVETO.md 3.7). Each pick goes to its own folder (saveto::plan): with `once`
    // (Download to…) `dest`, else its save-to rule's, else `dest`, this server's Save to, which is
    // remembered under `rememberAs` (a server, or '*' for All servers) when a pick used it. A
    // folder on a drive that isn't there refuses the whole Download; unless `force`, a selection
    // that won't fit on a drive, with what downloads already queued there still need, comes back
    // as "spaceShort" instead of being queued.
    void enqueue(const json::Value& msg);
    // Where each item of a selection goes: its folder (saveto::plan) and the names it takes there
    // (queue_row::place against the rows in the list: a number when another row lands on its name,
    // or the row it joins). By (server, path, folder); an item that would land in its folder
    // itself, or that is part of a folder, has none.
    struct Placement {
        queue_row::Placed placed;
        std::filesystem::path dest;
        bool dir_is_dest = false;
        std::string rule;
    };
    using Placements = std::map<std::tuple<std::string, std::string, bool>, Placement>;
    // The picks of `groups` as saveto::plan takes them, in the groups' order: (server, path, folder).
    [[nodiscard]] static std::vector<saveto::Pick> picks_of(const json::Value& groups);
    // Each pick's folder by the rules as they are now (the page's answer is never trusted for it).
    [[nodiscard]] saveto::Plan plan_for(const std::vector<saveto::Pick>& picks, const std::filesystem::path& dest, bool once);
    [[nodiscard]] Placements placements_for(const std::vector<saveto::Pick>& picks, const saveto::Plan& plan);
    // The row an item of the selection makes as `placed` says; none when it has no placement.
    [[nodiscard]] static std::optional<queue_row::Row> placed_row(const Placements& placed, const std::string& remote,
                                                                  const std::string& path, bool folder);
    // What each item of the selection in `groups` still needs on disk in its folder: files less
    // what is there already; folders as their server's saved list holds them (`partial` when it
    // doesn't hold all of one). `placed`: the names the selection's downloads take (placements_for).
    [[nodiscard]] std::vector<space::Need> needed_for(const json::Value& groups, const Placements& placed);
    // The files of the selection that would replace a different file in their folders (folders as
    // their server's saved list holds them), named as `placed` says: up to `shown` of them, and how
    // many in all; with the folder of each when they go to more than one. `covered` gets the items
    // (server, path) with such files whose all are known: files, and folders the list holds
    // completely.
    std::vector<Asked> conflicts_for(const json::Value& groups, const Placements& placed, std::size_t shown, std::size_t& count,
                                     std::set<std::pair<std::string, std::string>>* covered = nullptr);
    // How downloads added now name their files: [grab] name_replace as grab.conf has it (the
    // look-alikes when it can't be read: the download then fails on it anyway).
    [[nodiscard]] local::Mapping current_mapping() const;
    // The answer for a download waiting with the question: it goes on. "resolveExisting" {id,
    // choice}: a download's choice (existing.hpp's names); an upload's (upload_existing.hpp's),
    // with `overrides` {place in its question's list: choice} and `always` (resolve_upload).
    void resolve_existing(int id, const json::Value& msg);
    // An upload waiting with the question about files that turned up on its server: each gets its
    // own choice or the one for all (upload::answer for a folder), and it goes on. `always`: that
    // one is the setting now, and the upload's own for any more that turn up.
    void resolve_upload(Item& item, upload::Existing all, const std::map<std::size_t, upload::Existing>& own, bool always);
    // An upload stopped by files that turned up on its server meanwhile, under Ask: it waits
    // paused with the question, its files (the first late_shown) in `asked`. Caller holds mutex_.
    void ask_upload(Item& item, std::vector<Asked> asked, std::size_t count, const upload::Taken& taken);
    // The question's files for the page: {count, files: [{name, size, modified, mineSize,
    // mineModified, kind?}]}; an upload's also counted by how they compare (`taken`).
    [[nodiscard]] static json::Value asked_json(const std::vector<Asked>& asked, std::size_t count,
                                                const upload::Taken* taken = nullptr);
    // Where a file download lands: its server name made safe, or its Keep-both name; an upload's
    // source (queue_row::local_of).
    [[nodiscard]] static std::filesystem::path item_target(const Item& item);
    // A folder download's own local directory, by the names it started with (folder::local_dir).
    [[nodiscard]] static std::filesystem::path item_dir(const Item& item);
    [[nodiscard]] static queue_row::Row row_of(const Item& item);
    [[nodiscard]] static bool is_up(const Item& item) { return item.direction == queue_row::Direction::up; }
    // Queue actions; `id` 0 means every item the action applies to.
    void pause_items(int id);
    void resume_items(int id);
    void cancel_items(int id);
    void retry_item(int id);
    // Files of a folder download by their index (the page's rows): "fileAction" {id, gen, act:
    // pause|resume|retry|skip, ranges: [[from, to], ...]}, one lock, one save and one flush for
    // all of them. Rows of another generation change nothing.
    void file_action(const json::Value& msg);
    // Their priority inside the folder, "setFilePriority" {id, gen, ranges, priority: high|normal|
    // low}, the same way.
    void set_file_priority(const json::Value& msg);
    // A file of a folder download in Explorer, "showFile" {id, gen, index}.
    void show_file(int id, int gen, std::size_t index);
    void show_in_explorer(const std::filesystem::path& target) const; // selected, or its folder when it's gone
    // A finished file in its default app (DOWNLOADS-UI.md, chunk H): "openFile" {id} for a file
    // download, {id, gen, index} for a file of a folder download, on the UI thread. The file is
    // found from the queue's own state, never from the page: only a done one that is still as grab
    // wrote it opens, and the Downloads head says why another doesn't. One that Windows would run
    // as a program opens only with `run` (the page's "Run" to its question, "openAsk"): without
    // it the page is asked.
    void open_finished(int id, int gen, std::optional<std::size_t> index, bool run);
    // A finished folder download's own folder in Explorer, "openDir" {id} ("openFolder" shows a
    // download selected in the folder it went to).
    void open_dir(int id);
    // Explorer on `dir` itself, or why not in the Downloads head (open_dir, and an unpacked set's folder).
    void open_folder(const std::filesystem::path& dir);
    // A short note in the Downloads head (the page's dlNote): why a file didn't open.
    void post_downloads_note(const std::string& text) const;
    void clear_finished();
    void set_parallel(int n);
    // Queue order (`before` = another item's id, 0 = the end) and bandwidth priority.
    void move_item(int id, int before);
    void set_priority(int id, int weight);
    // The global speed limits (UI thread), downloads' (↓) and uploads' (↑) apart: for each, the
    // user's own setting, the speed schedule, or a change made while the schedule limits that
    // direction, which holds until its next change there. `token`: the page's set (setLimit),
    // answered by the "limit" message that carries it and the direction.
    void set_limit(schedule::Dir dir, bool on, double mibps, int token = 0);
    void set_schedule(const json::Value& rules);
    [[nodiscard]] schedule::Applied current_limit(schedule::Dir dir, const schedule::Now& now) const;
    // Applies what holds now for both directions and tells the page about any change; with a
    // set's `token`, always, the token and the set's direction (`dir`) in the message.
    void update_limit(int token = 0, schedule::Dir dir = schedule::Dir::down);
    // A new rate for one direction's limiter: only that direction's speeds start again.
    void set_rate(schedule::Dir dir, std::uint64_t bytes_per_s);
    [[nodiscard]] json::Value limit_message(const schedule::Now& now) const;
    // The folder picker. Its answer ("folderPicked") carries `purpose` back: "dest" for Save to,
    // "downloadTo" for the menu's Download to..., "saveToRule" for a save-to rule made or changed
    // in Browse's menus or Settings' list, "saveToTarget" for Settings' Add (titled by the rule's
    // server `folder`, saveto::picker_title).
    void pick_folder(std::wstring current, std::string purpose, std::string_view folder = {});
    void pick_file(std::wstring current);
    // Windows' file dialog (UI thread): files, or folders, one or several (`multi`), starting in
    // `start` when it is a folder; empty when cancelled.
    [[nodiscard]] std::vector<std::filesystem::path> pick_paths(const std::wstring& title, bool folders, bool multi,
                                                                const std::filesystem::path& start) const;
    // Windows' Save As dialog (UI thread, SETTINGS.md 3.9): a *.log file, named `current`'s name
    // and starting in its folder, with no overwrite question (grab appends); nullopt when
    // cancelled. The page's "pickSaveFile" {purpose: 'log', current}, answered with "fileSaved"
    // {purpose, path}; the page then sends setSetting logFile, which checks the file can be written.
    [[nodiscard]] std::optional<std::filesystem::path> pick_save_file(const std::filesystem::path& current) const;
    void pick_log_file(std::filesystem::path current);
    // Settings → Logging (log.hpp): what this window writes with, from [grab]'s keys (at the
    // start, when Settings reads grab.conf again and after each change here); the log's standing
    // for the page ("logStatus": the file, its size, why writing fails) and Explorer at the log's
    // folder (made if missing) with the file selected; Clear logs, which deletes grab's own log
    // files only, answered with "logsCleared" {deleted, error?} and the status.
    void apply_log(const GrabDefaults& defaults) const;
    [[nodiscard]] json::Value log_status_json() const;
    void post_log_status() const;
    void open_log_folder() const;
    void clear_logs();
    void open_item_folder(int id);
    // To the Windows clipboard, lines ending in CR LF; false when it couldn't be put there.
    [[nodiscard]] bool copy_text(const std::string& text) const;
    void open_config() const;

    // Settings: server operations run one at a time on settings_thread_.
    void settings_task(std::function<void(std::stop_token)> task);
    void settings_error(const std::string& message) const;
    [[nodiscard]] std::expected<server_ops::Env, std::string> load_env() const;
    void post_servers(const server_ops::Env& env) const;
    void post_host_keys(const Pending& p) const;
    void servers_changed(); // settings thread: refresh the settings list, the search view and the pins
    void save_server(const json::Value& msg);
    void apply_pending(Pending pending, std::stop_token stop);
    void test_server(const std::string& name, std::stop_token stop);
    void cancel_pending();

    // Updates (UI thread unless noted). The banner's state, sent to the page as "update".
    struct UpdateBanner {
        std::string state;   // "" (none), "available", "running", "installed", "failed"
        std::string version; // of the release ("0.7.0")
        std::string page;    // its release page, for "What's new"
        std::string phase;   // while running: "checking", "downloading", "verified", "installing"
        std::string error;
        bool completing = false; // the same version, adding programs a portable folder lacks
        // While running: the last failed try and what comes next, until one gets through.
        std::string note;
    };
    void maybe_check_updates(); // once, at the page's first init
    // Every second (tick), from the page's first init on: starts the daily check when
    // update::daily_tick says so, so a window left open or in the tray for days keeps checking
    // (SETTINGS.md 3.8). Never while a check or an update runs.
    void update_tick();
    void start_update_check(bool manual);
    void on_update_checked(const std::expected<update::Check, std::string>& result, bool manual);
    // Settings → Updates' "Last checked" line: {last, latest, newer, page, failed, error}: the last
    // check that got its answer (Unix seconds; 0: never) and the newest release it read (`newer`:
    // than this build; `page`: What's new has its own page to open), then a check since that
    // didn't (when, and why; 0 and "": none). In init, and as "updateStatus" after every check,
    // the daily one's too.
    [[nodiscard]] json::Value update_status_json() const;
    void post_update_status() const;
    void start_update();        // runs `grab.exe update` from this program's folder
    void on_update_line(const std::string& line);
    void on_update_finished(int exit_code, const std::string& last_error);
    // The failed banner closed: the failure `grab update` kept (update::Result) isn't shown again.
    void dismiss_update();
    void restart_for_update();  // starts the new grab-gui, which waits for this one, and exits
    void mark_for_restart(bool on); // marks (or unmarks) running and queued downloads, then saves
    void post_update() const;
    void open_release_page() const;

    // Settings → About and Updates' "What's new" (SETTINGS.md 3.10). "openLink" {which} opens one
    // of grab's own pages in the browser by its name (about::link_named): the page never says an
    // address. Debug builds: with GRAB_TEST_OPENS=<file> the address is added to that file as a
    // line instead, so the live checks need no browser. "licence" {which} is answered with the
    // text built into this program (find_licence); "copyVersionInfo" puts about::version_info on
    // the clipboard and answers "versionInfoCopied" {ok, text}; "openFolder" {which: 'settings'}
    // shows grab.conf in Explorer (its folder, made if missing, when there is no grab.conf yet).
    void open_link(const std::string& which) const;
    void post_licence(const std::string& which) const;
    void copy_version_info() const;
    void open_settings_folder() const;
    [[nodiscard]] json::Value about_json() const; // init's `about`: what the page shows of this build
    void worker_loop(std::stop_token stop);
    void run_item(const std::shared_ptr<Item>& item, std::stop_token app_stop);
    void run_file(const std::shared_ptr<Item>& item, const std::stop_token& item_stop);
    void run_folder(const std::shared_ptr<Item>& item, const std::stop_token& item_stop);
    void folder_event(Item& item, folder::Event e); // a running folder's progress: marks it for the next flush
    // A listed folder's totals and file counts from one pass over its files; with `shadow`, also
    // its files changed since (queue_view::pass). Caller holds mutex_.
    static queue_view::Pass refresh_folder(Item& item, std::vector<queue_view::Shadow>* shadow = nullptr);
    // A new generation of a listed folder's names. Built without mutex_, on the worker that alone
    // writes its files' paths and local names (the listing, Keep both).
    void new_names(Item& item);
    // What a verification of `item`'s download needs: grab's own connections to its server (the
    // download's pool, else the server's from pools_), or why there are none; the budget and its
    // id; the row's "12 of 40" as files end.
    [[nodiscard]] verify::Request verify_request(const engine::Context& ctx, const std::shared_ptr<Item>& item,
                                                 const std::shared_ptr<ssh::Pool>& download_pool);
    void discard_folder_partials(const Item& item) const; // cancelled folder download: big files' .grabpart
    // grab.conf's rclone remote for `server` (else the name): partial downloads are told apart by
    // it, so another server's of the same path is left alone (review G20).
    [[nodiscard]] std::string rclone_remote_of(const std::string& server) const;
    // Another row, not over, for the same server file into the same place (compared as Windows
    // names it): it shares `item`'s partial download. Caller holds mutex_.
    [[nodiscard]] std::shared_ptr<Item> twin_of(const Item& item) const;
    // Whether another download row, not over, writes `file` (queue_row::writes): with save-to rules
    // a file row and the folder row holding it share that file's partial download, so cancelling
    // or skipping in one leaves it for the other. Caller holds mutex_.
    [[nodiscard]] bool written_by_another(const Item& item, const std::filesystem::path& file) const;
    // Files the running downloads but `except` download right now, as "At once" counts them: a
    // file is one, a folder the files it runs (at least one). Caller holds mutex_.
    [[nodiscard]] int files_in_use(const Item* except = nullptr) const;
    // A failed or cancelled row queued again (Retry): a file goes on from its partial download
    // when one is left. Caller holds mutex_.
    void requeue(Item& item);
    // Auto-retry (Settings → Connection; auto_retry.hpp), UI thread under mutex_ unless said: what
    // the schedule knows checked against the rows (one the user retried, paused, cancelled or
    // removed is forgotten), and those due queued again: a file whole, a folder only its files
    // that failed by their connection. Takes mutex_.
    void auto_retry_tick();
    // "stopRetry" {id}: the row stays Failed and isn't tried again by itself. Takes mutex_.
    void stop_auto_retry(int id);
    // The queue's end, every second from tick (AFTER-DOWNLOAD.md 3.12, 3.15): busy() followed (the
    // host's busy_changed, Local\grab-busy), then queue_end::step with what ended by itself and what
    // the user stopped since, and what it did carried out.
    void queue_end_tick();
    // At 0, or Now: saved first, the log's line, then the host acts (Host::power).
    void act_now(queue_end::Action a);
    // "whenDone" {action, power, countdown?: {action, left, of, endsAt, downloaded, uploaded,
    // unpacked, failed, notes}, error?} to the page; with `tell`, the host's when_done too.
    void post_when_done(const std::string& error = {}, bool tell = true);
    // That message's {action, power, countdown?, error?} without its type: init's "whenDone" too, so
    // a page reloaded during a countdown sees it at once.
    [[nodiscard]] json::Value when_done_json(const std::string& error) const;
    [[nodiscard]] json::Value power_json() const;
    // What the queue came to, from the rows in the list now (a countdown's start). Takes mutex_.
    [[nodiscard]] queue_end::Summary summary_now();
    // Settings → Connection's values: [grab]'s connect_timeout, io_timeout and retries (in seconds
    // and tries; null: not set) and their built-in values, and the auto-retry settings; and
    // Transfers' [grab] name_replace (nameReplace, null: the look-alikes). Takes mutex_
    // (post_servers' thread calls it too).
    [[nodiscard]] json::Value connection_json(const GrabDefaults& defaults) const;
    // "setSetting" {key, value, token} (SETTINGS.md 3.11): connectTimeout, ioTimeout, retries and
    // nameReplace into grab.conf [grab] (value null: Default, the line removed), autoRetry {on,
    // times, minutes}, browseLive (true or false), dateFormat and sizeFormat (is_date_format,
    // is_size_format) into gui.json (null: the default); answered "setting" {key, value, token,
    // error?} with what holds then.
    void set_setting(const json::Value& msg);
    // The host's own texts in the window (util::format_size, util::local_date: errors, notes,
    // progress) follow Settings → Interface's formats, as state_ holds them.
    void apply_formats() const;
    // The connection budget for a server (`ctx`, as grab.conf has it now): its ceiling, lowered to
    // what grab (or the command) learned under that ceiling and route (LIMITS.md 3.2), read from
    // limits.json each time, and to the window's own limit kept beside it; one more while the
    // window tries one more (learned::Window::budget).
    [[nodiscard]] int connection_budget(const std::string& remote, const engine::Context& ctx);
    void on_budget_learned(const std::string& server, int budget); // any thread
    // After a transfer on `server` ended done: with no refusal since `refusals_before` and full use
    // since `full_before` (every connection in use with more wanted, fetch::Connections::full_uses)
    // and `pool_before` (the server's pool with its whole limit logged in, none turned away:
    // ssh::Pool::Usage), a learned limit is marked used fully, so the next command on it tries one
    // more (LIMITS.md 3.4).
    void download_went_well(const std::string& server, std::uint64_t refusals_before, std::uint64_t full_before,
                            const ssh::Pool::Usage& pool_before);
    // tick's look at each server used (learned::Window::tick): full use, the window's tries at one
    // more starting and ending, the seats and the pool's limit following. UI thread.
    void limits_tick();
    // "serverForgetLimit" {name}: what grab learned of the server's connections goes (the window's
    // card and the form's Forget), answered "limitForgotten" {name, ok, text}; the server list is
    // posted again. Settings thread.
    void forget_limit(const std::string& name);
    // The window's Test on a seat of the server's own connections (LIMITS.md decision 4).
    [[nodiscard]] server_ops::TestOn test_seat(const std::string& name);
    // Reports the window's failed saves of limits.json, once (report_save).
    void report_limits();
    // A download's row for the page; `position`: its place among the waiting ones (0: none).
    // Caller holds mutex_.
    [[nodiscard]] json::Value queue_item(const Item& item, int position) const;
    // A download's speed and time left at a flush (`now`), from what it received (Item::received):
    // a folder's time left from its pace in files and bytes (speed::Pace), a file's from its bytes
    // and speed, both through a speed::Countdown. Only while it fetches (running, not listing,
    // checking or verifying); after, they are dropped. Whether anything changed or may change at
    // the next flush. Caller holds mutex_; UI thread.
    static bool meter(Item& item, speed::Clock::time_point now);
    // The queue's messages to the page, from the UI thread only (a debug assert checks it).
    void post_ui(std::string text) const;
    // The page shows a folder's files (DOWNLOADS-UI.md 6.3): "watchFiles" {id} for each open
    // folder, "unwatchFiles" {id} when it is folded; the page's init drops every watch. A watched
    // folder's files go in chunks of files_chunk rows, one per turn of the message loop, then the
    // rows that changed at each flush.
    struct FilesSend {
        std::shared_ptr<const queue_view::Names> names;
        queue_view::Snapshot snap;
        int gen = 0;
        std::size_t next = 0;
    };
    struct Watch {
        int gen = 0; // the generation sent or being sent; 0: none yet
        std::vector<queue_view::Shadow> shadow; // what the page has, once every chunk went
        std::shared_ptr<FilesSend> send;        // while the chunks go: no deltas meanwhile
        bool catch_up = false; // every chunk went: the next flush diffs it even if not running or touched
    };
    void watch_files(int id);
    void start_files(int id);
    void send_files_chunk(int id, const std::shared_ptr<FilesSend>& send);
    void restore_queue();
    [[nodiscard]] std::shared_ptr<Item> restored_download(const SavedDownload& saved);
    [[nodiscard]] std::shared_ptr<Item> restored_upload(const SavedUpload& saved);
    // queue.json now, from any thread: unfinished downloads; and uploads.json: unfinished uploads
    // and what uploads left on servers. Under mutex_ it copies only compact data (each file's
    // state in a few bytes, the names from Item::names); the text is made after.
    void save_queue() const;

    // ---- unpacking after download (app_unpack.cpp; AFTER-DOWNLOAD.md, chunk 2) ----
    // The files a row's sets are looked for among: a folder row's tree (its local names), a file
    // row's folder on disk with the files the list's file rows bring there; each with how its
    // download stands, the .sfv files' names read. Takes mutex_ for the rows only; nullopt: no
    // such download row.
    struct Gathered {
        std::filesystem::path root;
        std::vector<unpack_rows::Entry> entries;
        bool folder_row = false;
        local::Mapping mapping;   // the row's (3.3: the download that completed the set decides)
        bool dir_is_dest = false; // a save-to rule's own folder: a set at its top unpacks as a lone one
        std::string target_name;  // a file row's file, as Entry::path names it
    };
    [[nodiscard]] std::optional<Gathered> gather(int id);
    // A download ended (worker thread, after Verify): its sets found and decided (a done row, or a
    // folder that failed with some sets whole) when it unpacks, else the sets it is part of decided
    // again. Whether its "Downloaded" notification waits for an unpack now queued.
    bool unpack_after(const std::shared_ptr<Item>& item);
    // Row `id`'s sets from its files and the disk (gather), each decided (unpack_rows::decide) and
    // queued when ready; `asked`: the row menu's Unpack (a set ended or left alone is decided again,
    // whatever grab's own rules say); `restoring`: grab starting again, when a set found ready only
    // waits (unpack_rows::back_after_restart). Not under mutex_.
    void find_sets(int id, bool asked, bool restoring);
    // Caller holds mutex_: how download `i` stands for the sets it brings parts of (3.3's table).
    [[nodiscard]] unpack_rows::Row download_row(const Item& i) const;
    // Caller holds mutex_: the sets waiting for parts (or dropped by a part's cancel) decided again by
    // their rows as they are now (3.3's table), without the disk. A file rows' set whose rows all
    // ended done goes to its turn; a folder's only from the folder's end (find_sets).
    void review_sets();
    // Caller holds mutex_: `set` in its new state, as `d` says.
    void apply_decision(UnpackSet& set, const unpack_rows::Decision& d);
    // Caller holds mutex_: a row's sets paused (Pause) or cancelled (Cancel) as 3.8 says: waiting for
    // their turn, or unpacking (the child is stopped, its work folder removed), and on Cancel also
    // waiting for parts or paused.
    void stop_sets(Item& item, StopReason reason);
    // The unpacker thread: one set at a time, the oldest ready first (3.4).
    void run_unpacks(const std::stop_token& stop);
    void run_unpack(const std::shared_ptr<UnpackSet>& set, const std::stop_token& stop);
    // Caller holds mutex_: `set`'s rows whose notification waited and whose sets are all over now, and the
    // notifications When done decided meanwhile (after_said_: a Move that won't run says why, `said`).
    struct NoticeDue {
        std::string name;
        std::vector<unpack_rows::SetView> sets;
        int id = 0; // the row
        std::optional<unpack_rows::Notice> said;
    };
    std::vector<NoticeDue> notices_due();
    void send_notices(const std::vector<NoticeDue>& due) const;
    // "unpack" {ids} (Unpack, Unpack again, Retry unpack) and "noUnpack" {ids} (Don't unpack).
    void unpack_items(const json::Value& msg, bool on);
    // The row's sets as it shows them, by Item::sets' order: whether each asks the clash question,
    // and the set ahead of one waiting for its turn. Caller holds mutex_.
    [[nodiscard]] std::vector<unpack_rows::SetView> unpack_views(const Item& item) const;
    // The row's "unpack" for the page (unpack_rows::row_json, with a clash question's `ask`); caller
    // holds mutex_.
    [[nodiscard]] json::Value unpack_json(const Item& item) const;
    // The set of `root`/`first`, made (and listed in unpack_sets_) when there is none. Caller holds mutex_.
    std::shared_ptr<UnpackSet> set_at(const std::filesystem::path& root, const std::string& first, bool folder_row);
    // Caller holds mutex_: `set` is one of row `item`'s.
    static void attach(Item& item, const std::shared_ptr<UnpackSet>& set);
    // Caller holds mutex_: Don't unpack on row `item` (the menu's, or When done's Unpack turned off): its
    // sets aren't unpacked, one unpacking stops (3.10).
    static void decline_sets(Item& item);

    // ---- When done (app_after.cpp; AFTER-DOWNLOAD.md section 9, chunk 7a) ----
    // "setAfter" {ids, what: unpack | open | show | moveTo, value}: the one change (true or false; for
    // moveTo a folder, or null for none) on every listed row that takes it: unfinished downloads
    // (after_done::takes), Unpack on only those that may bring archives. Answered "afterSet"
    // {what, value, applied: [ids], left: [ids], error?}.
    void set_after(const json::Value& msg);
    // Caller holds mutex_: row `item`'s download just ended (unpack_after): its when-done waits for its
    // sets (Stage::sets) when it has a choice and ended done, or failed as a folder with some files in
    // and no try waiting for it (after_done::end_of).
    void after_ended(Item& item);
    // The row's status as after_done's rules take it.
    [[nodiscard]] static after_done::Status after_status(Status status);
    // Caller holds mutex_: the rows whose when-done waited for their sets, those whose sets are over
    // now planned (after_done::plan): a Move to its turn (the mover), else Open and Show at once (on the
    // UI thread). Rows back from a restart run nothing by themselves (a Move waits paused).
    void after_ready();
    // The row as after_done::plan sees it. Caller holds mutex_.
    [[nodiscard]] after_done::Row after_row(const Item& item, std::span<const unpack_rows::State> sets) const;
    // Whether another download not over yet writes in row `item`'s place or into one of `places` (its
    // download, what it unpacked to), or another row's set still to unpack is in there. Caller holds mutex_.
    [[nodiscard]] bool written_into(const Item& item, std::initializer_list<std::filesystem::path> places) const;
    // Caller holds mutex_: the "Downloaded" notification row `item` kept for its Move (AfterRun::notice),
    // now with what the Move came to (after_done::notice); nullopt when it kept none.
    std::optional<unpack_rows::Notice> after_notice(Item& item, after_done::Stage stage, const std::filesystem::path& to,
                                                    const std::string& why);
    // Caller holds mutex_: Open and Show of `item`'s plan on `result` and `shown`, on the UI thread.
    void after_acts(const Item& item, const std::filesystem::path& result, const std::filesystem::path& shown);
    // The mover: one Move at a time, the oldest first (3.4's rule for unpacks).
    void run_moves(const std::stop_token& stop);
    void run_move(const std::shared_ptr<Item>& item, const std::stop_token& stop);
    // UI thread: When done's Open and Show (Explorer for a folder). Debug builds: GRAB_TEST_OPEN_LOG=<file>
    // gets a line "open\t<path>" or "show\t<path>" instead, so no check ever opens a player or Explorer.
    void after_open(const std::string& row, const std::filesystem::path& path, bool folder);
    void after_show(const std::string& row, const std::filesystem::path& path);
    // The row whose when-done `item` shows and acts on: the row whose Move carries its result
    // (AfterRun::with), else itself. Caller holds mutex_.
    [[nodiscard]] Item& after_owner(Item& item);
    // That row's when-done, as `item` shows it. Caller holds mutex_.
    [[nodiscard]] const AfterRun& after_of(const Item& item) const;
    // Caller holds mutex_: Pause (a Move waiting goes paused, one moving stops and comes back paused) and
    // Cancel (nothing more of it runs; one moving stops) of a row's when-done.
    void stop_after(Item& item, StopReason reason);
    // Caller holds mutex_: Resume: a Move paused (not with the question) goes to its turn, and a row back
    // from a restart runs the rest of it. Whether a Move was queued.
    bool resume_after(Item& item);
    // Caller holds mutex_: a Move of `from` to `to` happened: the rows whose result, unpacked file or
    // folder was there point at the new place (Item::finished, unpacked, moved).
    void rebase_moved(const std::filesystem::path& from, const std::filesystem::path& to);
    // Caller holds mutex_: the row's "after" for the page (after_done::row_json, with its question's `ask`).
    [[nodiscard]] json::Value after_json(const Item& item) const;
    // Whether the row brings archives: a file row by its name, a folder row by its listed files;
    // unknown before the folder is listed. Caller holds mutex_.
    [[nodiscard]] static std::optional<bool> archives_of(const Item& item);
    // A folder row's folder now: where a Move put it, else item_dir.
    [[nodiscard]] static std::filesystem::path folder_now(const Item& item);

    // ---- uploads (app_upload.cpp; UPLOADS.md 5.10) ----
    // "Upload files here…" / "Upload folder here…" in Browse: the file dialog (UI thread), then the
    // check of what was picked and of the server folder, sent to the page as "uploadCheck" {token,
    // phase: local | server | ready | refused | cancelled, ...} for the confirm dialog.
    void pick_upload(const std::string& server, const std::string& dir, bool folders, int token);
    // Files and folders dropped on Browse (UPLOADS.md 5.10, chunk 4): the same check and dialog as
    // the file dialog's pick, or the refusal when WebView2 handed over no paths or only its own
    // copies of files that have no place on disk (from inside a .zip, a mail's attachments; a
    // browser's link shortcut when `url`, a URL came with the drop).
    void drop_upload(int token, const std::string& server, const std::string& dir, bool url, std::vector<std::filesystem::path> paths);
    // "uploadCheck" {token, phase: refused, why} with nothing looked at.
    void post_refused(int token, const std::string& server, const std::string& dir, const std::string& why) const;
    struct UploadCheck {
        int token = 0;
        upload::Check check;            // written by its thread alone; read once it is over
        std::atomic<bool> ready{false}; // the server folder takes it: Upload may start it
        std::atomic<bool> over{false};  // its thread ended
        std::jthread thread;            // last: joined before the rest goes
    };
    void start_check(int token, const std::string& server, const std::string& dir, std::vector<std::filesystem::path> paths);
    void run_check(UploadCheck& c, const std::vector<std::filesystem::path>& paths, const std::stop_token& stop);
    void post_check(const UploadCheck& c, std::string_view phase) const;
    void cancel_check(int token);
    // "uploadStart" {token, choice, overrides, always}: the checked items into the queue, each an
    // upload with the answer about the files already there (upload::apply_answer): `choice` for
    // all, `overrides` {place in the dialog's list: choice} for single files; `always` saves the
    // choice as the setting (set_upload_existing).
    void start_upload(int token, const upload::Answer& answer, bool always);
    // Settings → Uploads, or a question's "Always do this" (UI thread): gui.json's uploadExisting,
    // told to the page ("uploadExisting" {choice}).
    void set_upload_existing(upload::Existing choice);
    void run_upload_file(const std::shared_ptr<Item>& item, const std::stop_token& item_stop);
    void run_upload_folder(const std::shared_ptr<Item>& item, const std::stop_token& item_stop);
    // An upload's folder job, without its pool and hooks: what discard and skip_file need too.
    [[nodiscard]] upload::FolderJob upload_job(Item& item);
    // A cancelled upload: what it left on the server (its temps, partial uploads and the folders
    // it made) goes to the leftovers, which the cleaner removes. Without mutex_.
    void discard_upload(const std::shared_ptr<Item>& item);
    // Leftovers of `server` noted (saved, then removed by the cleaner). Without mutex_.
    void add_leftovers(const std::string& server, const upload::Leftovers& left);
    // An upload queued (new, retried or restored) takes over the leftovers it uses: a file its own
    // partial upload, which it goes on from; a folder its big files' partial uploads below it and
    // the folders it made (back into its Tree::made). Everything else stays for the cleaner, as do
    // temps (their tokens are an earlier run's) and what the cleaner's pass holds (cleaning_).
    // Caller holds mutex_.
    void adopt_leftovers(Item& item);
    void run_cleanups(const std::stop_token& stop);
    void clean_pass(const std::string& server, const std::stop_token& stop); // one server's, on cleaner_
    void wake_cleaner(const std::string& server);
    // Before an upload to `server` starts: waits while the cleaner's pass is removing leftovers
    // there, so the upload sees the server after it. Whether it waited.
    bool wait_for_cleaner(const std::string& server, const std::stop_token& stop);
    // An upload ended: the folders it changed are listed live again when shown (not from this
    // session's live listings, nor the file list), and Browse shows them again now if it is there.
    // Without mutex_.
    void upload_ended(const Item& item);
    void refresh_browse(); // UI thread

    // ---- changes to a server's files from Browse (app_files.cpp; SERVER-OPS.md, chunk 2) ----
    // The page's "files…" messages: each server's account for the menus (read-only or not), a
    // rename, a new folder, a paste (a look at the names taken there first, then the move or copy),
    // a delete (its folders counted first), Properties with its folder size and sums. Each runs on
    // a thread of its own (server_files: one connection and one seat of the server's budget) and
    // answers "filesDone" {token, ...}; a copy, delete or count says how far it is
    // ("filesProgress"), and "filesCancel" {token} stops it. One change at a time in the window:
    // a second is refused, naming the one running. Before a change, the paths a transfer or Play
    // is using are refused (busy_refusal); after it, Browse, the file list and the previews forget
    // what it changed (files_changed).
    void files_message(const std::string& type, const json::Value& msg);
    struct FilesTask {
        int token = 0;
        bool change = false; // renames, makes, moves, copies or deletes: one at a time
        bool answered = false; // a change's answer posted: the next may start (under files_mutex_)
        std::string what;    // a change's words, for the refusal of a second ("Copying holiday")
        // A change's answer, under files_mutex_: whether it did what was asked, and in a few words
        // ("Done", "Done; 2 skipped", the error), for the tray's notice when it ends there.
        bool ok = false;
        std::string said;
        // A copy, from just before it starts on its server, and its connection's timeout
        // (Where::timeout), under files_mutex_: close() waits that long (at most
        // server_files::close_piece_most) for the copy-data piece it may be in.
        bool copying = false;
        std::chrono::milliseconds timeout{0};
        std::atomic<bool> over{false};
        std::jthread thread; // last: joined before the rest goes
    };
    // Runs `run` on a thread of its own as task `token`; a change while another runs is refused.
    void start_files_task(int token, bool change, std::string what, std::function<void(const std::stop_token&)> run);
    // A server's connections for these, and its grab.conf entry (the sums' shell keys). Any thread.
    struct FilesServer {
        server_files::Where where;
        RcloneRemote remote;
    };
    [[nodiscard]] std::expected<FilesServer, std::string> files_server(const std::string& server);
    // The server's account (accounts_), asked when not known or `again`; told to the page
    // ("filesAccount"). Any thread but the UI's.
    std::expected<server_files::Account, std::string> files_account(const std::string& server, const FilesServer& fs,
                                                                    const std::stop_token& stop, bool again);
    void post_account(const std::string& server, const std::expected<server_files::Account, std::string>& account) const;
    // Why a change of `paths` on `server` may not run: a download, an upload or Play uses one of
    // them, one holding them, or one inside them; compared as given and with their folders' real
    // paths (server_files::resolved), so a link to a folder hides nothing. `resolved_paths`: theirs.
    [[nodiscard]] std::optional<std::string> files_busy(const FilesServer& fs, const std::string& home,
                                                        const std::vector<std::string>& paths,
                                                        std::vector<std::string>& resolved_paths, const std::stop_token& stop);
    // After a change: Browse lists the folders it changed live again (and shows the one on
    // screen again now), the previews of its paths go, the server's file list drops `went` (the
    // paths that surely left their places; the rest waits for the fetch) and is fetched again
    // (search results keep no deleted or renamed file). Any thread.
    void files_changed(const std::string& server, const std::string& home, const server_files::Changed& changed,
                       const std::vector<std::string>& went);
    // The change task `token` has posted its answer `v` (filesDone): the one-change slot is free for
    // the next, while it follows up (files_changed); what it said is kept for the tray (ok, said).
    // close() still waits for it to end.
    void files_answered(int token, const json::Value& v);
    // The change task `token` copies now, on a connection with this timeout (close_wait's piece).
    void files_copying(int token, std::chrono::milliseconds timeout);
    // A copy's temps and folders as they come and go (server_files::Undo): kept in copy_undo_,
    // saved with the leftovers (uploads.json), so a copy cut off midway (grab quitting, killed) is
    // undone at the next start by the cleaner. Any thread.
    void files_undo(int token, const std::string& server, const server_files::Undo& u);
    // The copy task `token` is over: what it couldn't undo (copy_undo_'s rest) goes to the
    // leftovers for the cleaner, and the save follows at once.
    void files_undo_over(int token);

    // ---- Quick access: the pinned folders (pins.hpp; PINS.md, chunk 1) ----
    // The page's pinsAdd {server, path, name?, at?} (`name` and `at`, a place in the server's list,
    // only from Undo), pinsRemove {server, path}, pinsRename {server, path, name} ("" the folder's
    // own name again), pinsMove {server, path, to} (an index in the server's list) and pinsClear
    // {server} (Unpin all: every pin of the server, the others' kept): one change, checked (a
    // server of grab.conf's; the path and name in their limits), made to the file as it is then
    // (pins::update), and answered with the whole list ("pins"), with `error` when it was refused
    // or couldn't be saved. The page never sends its list: a follow or a Remove made meanwhile
    // would be undone. UI thread.
    void pins_message(const std::string& type, const json::Value& msg);
    // `edit` made to the pins file, pins_ replaced and posted. Any thread.
    void change_pins(const std::function<std::expected<bool, std::string>(pins::Pins&)>& edit);
    // grab's own rename, move or delete carried into the pins (`edit`: pins::follow or
    // pins::deleted), when it touches one of pins_ (no read or write otherwise): written, and
    // posted when the list or the file changed or it failed. Also while the window closes: the
    // change was made. Any thread.
    void carry_pins(const std::function<bool(pins::Pins&)>& edit);
    // pins_ from the file as it is now (a page load; `grab server remove` or add, or a Remove or Add
    // in the window, may have changed it). One that can't be read is moved aside and the list starts
    // empty; one that can't be read at all is left where it is and pins_ stay. What to tell, else
    // "". Caller holds pins_mutex_.
    [[nodiscard]] std::string reload_pins();
    // A change's outcome into pins_ (not when the file couldn't be read: they stay), a file it moved
    // aside told. Caller holds pins_mutex_.
    void took_pins(pins::Updated& done);

    // ---- Save-to rules (saveto.hpp; SAVETO.md, chunk 1a) ----
    // The page's saveToAdd {server, folder, to, typed?} (`typed`: Settings' Add, the folder read as
    // an address typed in Browse is, browse::address_path; else exactly as Browse or a hit has it;
    // Undo sends the old values again), saveToChange {server, folder, to} (a new target) and
    // saveToRemove {server, folder}: one change, checked (a server of grab.conf's the window lists;
    // the folder and the target in their limits, the target not a file on this PC), made to the
    // file as it is then (saveto::update), and answered with the whole list ("saveTo"), with
    // `error` when it was refused or couldn't be saved, and `field` when a refusal is about one of
    // the message's values ("server", "folder", "to": Settings' Add says it beside that box). The
    // page never sends its list. UI thread (a typed target on a share that doesn't answer waits
    // there as long as Windows does).
    void saveto_message(const std::string& type, const json::Value& msg);
    // `edit` made to the rules file, saveto_ replaced and posted, with `field` beside an error: the
    // value an edit refused is about, which the edit sets before it returns its refusal (read once
    // it ran). Any thread.
    void change_saveto(const std::function<std::expected<bool, std::string>(saveto::Rules&)>& edit,
                       const std::string& field = {});
    // grab's own rename or move carried into the rules (saveto::follow), or the login folder Browse
    // learned kept for a server with rules (saveto::set_home), when it changes saveto_ (no read or
    // write otherwise): written, and posted when the list or the file changed or it failed. Any
    // thread.
    void carry_saveto(const std::function<bool(saveto::Rules&)>& edit);
    // saveto_ from the file as it is now (as reload_pins). What to tell, else "". Caller holds
    // saveto_mutex_.
    [[nodiscard]] std::string reload_saveto();
    // A change's outcome into saveto_ (as took_pins). Caller holds saveto_mutex_.
    void took_saveto(saveto::Updated& done);
    // The rules as the page takes them (init.saveTo, "saveTo"): {servers: {name: {home, rules:
    // [{folder, to}]}}}, of the servers the window lists (grab.conf read now), in its order; `home`
    // the login folder the backend matches them by (the one Browse knows now, else the kept one;
    // "" none). Caller holds saveto_mutex_.
    [[nodiscard]] json::Value saveto_json() const;
    // {type: saveTo, servers, error?, field?} (`field` only beside an error). Caller holds
    // saveto_mutex_, so the lists go out in the order they were written.
    void post_saveto(const std::string& error, const std::string& field = {}) const;
    // A removed or added server's Save to out of state_ (saved when it had one), and named in the
    // next init's destinationsGone so the page drops its own copy (SAVETO.md 3.10). UI thread.
    void drop_destination(const std::string& name);
    // `text` told once the page is open (now, if it is), as a saved file set aside is. Any thread.
    void tell(std::string text);
    // {type: pins, pins: {server: [{path, name?}]}, error?}: `all` of grab.conf's servers only (a
    // server's pins whose section was renamed or deleted by hand stay in the file, hidden, and show
    // again once a server of that name is configured). Caller holds pins_mutex_, so the lists go
    // out in the order they were written.
    void post_pins(const pins::Pins& all, const std::string& error) const;
    // queue.json soon, from any thread: at most once every queue_save_gap (longer after a slow
    // save), on saver_. now (a download ended): without the queue_save_gap floor, still at most
    // once every ten times the last save's duration. Closing and an update's restart save at once.
    void request_save(bool now = false);
    void run_saves(const std::stop_token& stop);
    // Debug builds, GRAB_TEST_FLUSH_LOG=<file>: a line per flush, first answer and save (the
    // lock held, rows, bytes), for the performance checks (DOWNLOADS-UI.md 14, C).
    [[nodiscard]] static bool test_logging();
    static void test_log(const std::string& line);
    void add_fake_folder(std::size_t files); // debug builds: GRAB_TEST_FAKE_FOLDER=N
    void run_fake(Item& item, const std::stop_token& stop);
    void report_save(std::string_view what, const std::expected<void, std::string>& saved,
                     std::atomic<bool>& failing) const;
    void set_aside(std::string_view what, const std::filesystem::path& p, const std::string& why,
                   std::string_view instead);

    Host host_;
    std::filesystem::path config_path_;
    std::filesystem::path state_path_;
    std::filesystem::path queue_path_;
    std::filesystem::path uploads_path_; // uploads.json, beside queue.json
    std::filesystem::path records_dir_;  // partial uploads' records (upload.hpp)
    std::filesystem::path recent_path_; // recent searches, sealed (gui_state.hpp)
    std::filesystem::path pins_path_;   // Quick access, sealed (pins.hpp)
    // Quick access as last read or written (pins.hpp); the file is the list, this its copy for the
    // page and to skip the file for a change that touches no pin. Declared before the settings
    // thread and the files tasks, which change it (servers_changed, carry_pins), so it outlives
    // them both.
    mutable std::mutex pins_mutex_; // guards pins_; held through a change's write and its post
    pins::Pins pins_;
    std::filesystem::path saveto_path_; // the save-to rules, sealed (saveto.hpp)
    // The save-to rules as last read or written, as pins_ for Quick access (the same threads change
    // it: servers_changed, carry_saveto). Taken before files_mutex_, never while it is held.
    mutable std::mutex saveto_mutex_; // guards saveto_; held through a change's write and its post
    saveto::Rules saveto_;
    // The login folder a server's rules had when its last rule was removed in this window
    // (saveto::home_left), so an Undo's add makes it again as it was; dropped at every server
    // change, as accounts_. Guarded by saveto_mutex_.
    std::map<std::string, std::string, std::less<>> saveto_left_;
    std::filesystem::path limits_path_; // learned connection limits, shared with the command
    // The two programs' marks beside it (LIMITS.md decision 5), held by pools_ while connected; and
    // the window's learned limits, its own kept beside limits.json's (learned::Window; thread-safe,
    // and read by post_servers).
    std::shared_ptr<limit_mark::Marks> marks_;
    mutable learned::Window limits_;
    std::chrono::steady_clock::time_point limits_looked_{}; // UI thread: limits_tick's last look
    GuiState state_;
    // UI thread: servers whose Save to a Remove or an Add dropped since the last init, which says
    // so once (init.destinationsGone), so the page forgets its own copy too (SAVETO.md 3.10).
    std::vector<std::string> destinations_gone_;
    std::vector<std::string> notices_; // UI thread: saved files set aside, told once the page is open
    std::string import_banner_;        // UI thread: the one-time notice after an import, until the page shows it
    bool page_ready_ = false;          // UI thread: the page has sent "init"
    bool closed_ = false;              // UI thread: close() ran
    fetch::Connections connections_;
    ssh::Pools pools_;          // grab's own SSH connections: engine = grab servers, every server's verification
    // The download limit (↓), shared by every download's streams, and the upload limit (↑),
    // shared by every upload's: apart, so neither direction's flows or changes touch the other's.
    rate::RateLimiter down_limiter_;
    rate::RateLimiter up_limiter_;
    std::atomic<bool> verify_downloads_{false}; // GuiState::verify_downloads, for the workers
    // GuiState::upload_existing, for the upload checks' threads.
    std::atomic<upload::Existing> upload_existing_{upload::Existing::ask};
    std::string limit_posted_;  // the last "limit" message, so only changes are sent

    struct LastSearch {
        int id = 0;
        std::string remote;
        engine::SearchRequest req;
        bool both = false;
        std::optional<std::string> under;
    };
    std::filesystem::path lists_dir_;
    std::mutex lists_mutex_; // guards lists_, refresh_threads_, last_search_
    std::map<std::string, ListSlot> lists_;
    std::map<std::string, std::jthread> refresh_threads_;
    LastSearch last_search_;
    // After the lists: the search thread uses them and starts refreshes, so it ends first.
    std::jthread search_thread_;
    std::atomic<bool> search_replaced_{false}; // a stopped search is being replaced: no "cancelled"
    // Guards last_browse_, shown_browse_, live_folders_, changed_folders_ and unreachable_.
    mutable std::mutex browse_mutex_;
    LastBrowse last_browse_;  // the last request, again after a list refresh
    LastBrowse shown_browse_; // the folder the window shows: where a failed typed path leaves it
    std::map<std::pair<std::string, std::string>, LiveFolder> live_folders_; // (server, folder)
    // When a server last couldn't list a folder the file list shows empty, or one opened while
    // Settings → Interface lists each folder (Listing::fresh), for want of a connection (Unix
    // seconds): for a minute after that, or until a listing there works, such folders open from
    // the list (or an earlier listing) at once instead of waiting on another connect (PINS.md, B6;
    // SETTINGS.md 3.6).
    std::map<std::string, std::int64_t> unreachable_;
    // Folders uploads changed (server, folder): the end of the last upload there, and whether the
    // folders below it changed too (a folder upload's own). A listing older than that, the file
    // list's or a live one, isn't shown: the folder is listed live instead. Kept in uploads.json,
    // so a restart doesn't show the list from before (live check G, chunk 3).
    struct Changed {
        std::int64_t ended = 0; // Unix seconds
        bool below = false;
    };
    std::map<std::pair<std::string, std::string>, Changed> changed_folders_;
    // When an upload last changed `folder` of `server` (changed_folders_), if one did; the
    // server's entries older than `list_fetched` (its file list's time, 0 none) are dropped, the
    // list showing them. Caller holds browse_mutex_; `dropped` set when some went.
    [[nodiscard]] std::optional<std::int64_t> changed_at(const std::string& server, const std::string& folder,
                                                         std::int64_t list_fetched, bool& dropped);
    std::jthread browse_thread_; // after the lists, which it uses

    UpdateBanner update_;
    bool update_checks_started_ = false;
    // A check runs: from its start until its result is taken on the UI thread, so the tick starts
    // none in between.
    std::atomic<bool> update_check_busy_{false};
    bool update_check_asked_ = false; // UI thread: Check now waits for the check running, whoever started it
    update::Daily daily_;             // UI thread: update_tick's
    const update::DailyTimes daily_times_ = update::daily_times();
    // UI thread: the last check that got no answer, until one does (update_status_json).
    struct FailedCheck {
        std::int64_t at = 0; // Unix seconds; 0: none
        std::string error;
    };
    FailedCheck update_failed_;
    std::jthread update_check_thread_;
    std::jthread update_thread_; // follows a running `grab update`
    // Set while an update is about to restart grab-gui: save_queue() then saves the marked
    // downloads (Item::resume_mark) to continue by themselves after the restart.
    std::atomic<bool> resume_after_restart_{false};
    bool ending_session_ = false; // UI thread (will_end_session)

    // The queue's end (AFTER-DOWNLOAD.md part B), UI thread but the two flags: the choice and its
    // countdown (Do nothing at every start, decision 6); what this PC can do, asked at the start and
    // at each choice; busy() as last followed, and Local\grab-busy held while it is; a row or an unpack
    // that ended by itself (done, failed: worker and unpacker threads), and a stop by the user (Pause,
    // Cancel, Clear finished, Don't unpack, Stop trying), since the last tick; what the queue came to
    // at the countdown's start.
    queue_end::State queue_end_;
    power::Caps caps_;
    bool busy_ = false;
    power::BusyMark busy_mark_;
    std::atomic<bool> ended_by_itself_{false};
    std::atomic<bool> stopped_by_user_{false};
    queue_end::Summary summary_;

    std::mutex settings_mutex_; // guards pending_
    std::optional<Pending> pending_;
    std::atomic<bool> settings_busy_{false};
    std::jthread settings_thread_;

    // Guards items_, next_id_, next_gen_, parallel_, leftovers_, copy_undo_, auto_retry_.
    // Worker threads read parallel_ here rather than state_, which belongs to the UI thread.
    mutable std::mutex mutex_;
    std::condition_variable_any wake_;
    std::vector<std::shared_ptr<Item>> items_;
    auto_retry::Schedule auto_retry_; // the failed transfers that wait to be tried again by themselves
    int next_id_ = 1;
    int next_gen_ = 1;
    int parallel_ = 4;
    std::vector<SavedLeftover> leftovers_; // what uploads left on servers to undo (uploads.json)
    // What each copy running from Browse made and hasn't placed or removed yet, by its task's token
    // (files_undo): saved with leftovers_, never given to the cleaner while the copy runs.
    struct CopyUndo {
        std::string server;
        std::set<std::string> temps;   // grab's form
        std::set<std::string> folders; // grab's form
    };
    std::map<int, CopyUndo> copy_undo_;
    // The page's view, UI thread (dirty_ any thread): what flush() sends next.
    DWORD ui_thread_ = 0;
    std::atomic<bool> dirty_{false}; // something changed: set by workers, actions, folder events
    bool queue_changed_ = true;      // downloads came, went or moved: the next flush sends "queue"
    std::map<int, std::string> item_sent_; // each download's row as last sent
    int parallel_sent_ = 0;
    int unpacking_sent_ = 0; // archive sets being checked or unpacked, as last sent (the head's "1 unpacking")
    bool metering_ = false; // a download or upload moves bytes: every flush samples its meters
    bool metering_down_ = false; // a download does: the ↓ total is sampled
    bool metering_up_ = false;   // an upload does: the ↑ total is
    // Everything the downloads receive, together (each Item::received's bytes too), and everything
    // the servers acknowledged of the uploads (their Item::received): the status bar's total speeds
    // and its graph, sent as {"type":"speed","total","up"} when a shown value changes.
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> sent_{0};
    speed::Meter total_meter_;
    speed::Meter total_up_meter_;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> totals_posted_; // (↓, ↑) as last sent
    std::map<int, Watch> watches_; // the folders whose files the page shows, by id
    mutable std::mutex queue_file_mutex_; // one writer of queue.json at a time
    std::mutex save_mutex_;               // guards save_wanted_, save_now_, next_save_, next_urgent_save_
    std::condition_variable_any save_wake_;
    bool save_wanted_ = false;
    bool save_now_ = false; // the one wanted is urgent (request_save(true))
    std::chrono::steady_clock::time_point next_save_{};
    std::chrono::steady_clock::time_point next_urgent_save_{};
    mutable std::atomic<bool> queue_unsaved_{false}; // the last save of queue.json failed (shown once)
    mutable std::atomic<bool> state_unsaved_{false}; // the same for gui.json
    mutable std::atomic<bool> uploads_unsaved_{false}; // and for uploads.json
    mutable std::atomic<bool> limits_unsaved_{false}; // and for limits.json

    // The status bar's activities: their ids, and how long steps took (from and to gui.json).
    std::atomic<int> next_activity_{1};
    std::mutex timings_mutex_;
    std::map<std::string, int> timings_;

    // Play's local stream server; after connections_ and pools_, which its streams use.
    play::Server play_server_{connections_};
    std::mutex play_mutex_; // guards play_next_, play_current_, play_job_
    std::condition_variable_any play_wake_;
    std::optional<PlayJob> play_next_;
    std::stop_source play_current_; // the Play preparing now
    std::optional<PlayJob> play_job_; // its file, while it prepares (Browse leaves it be)
    std::jthread play_thread_;      // after play_server_: joined before it goes
    // The previews being fetched, by file, and the ones kept in memory (thread-safe).
    preview::Previews preview_jobs_;
    // Guards preview_queue_, viewer_seats_, preview_workers_.
    std::mutex preview_mutex_;
    std::condition_variable_any preview_wake_; // a job queued, a viewer seat back
    std::deque<std::function<void()>> preview_queue_;
    struct ViewerSeat {
        int id = 0;    // the viewer's own in connections_, joined at High priority while it has seats
        int held = 0;  // seats it has: in use, or kept
        int in_use = 0;
        int taking = 0; // in take_viewer_seat, waiting for a seat
        std::chrono::steady_clock::time_point idle_since;
    };
    std::map<std::string, ViewerSeat> viewer_seats_; // by server
    std::vector<std::jthread> preview_workers_; // after the members their jobs use

    // Skipped big files' partial downloads, deleted on discarder_: the names of where a folder's
    // files land (queue_view::reserved_names) take long for a big folder, so not on the UI thread.
    struct DiscardJob {
        std::shared_ptr<const queue_view::Names> names;
        std::filesystem::path dir;
        std::string rclone_remote;
        std::vector<folder::Discard> discard;
    };
    void run_discards(const std::stop_token& stop);
    std::mutex discard_mutex_; // guards discard_jobs_
    std::condition_variable_any discard_wake_;
    std::deque<DiscardJob> discard_jobs_;
    std::jthread discarder_; // what was asked for is done at its stop

    // Upload checks, one dialog's at a time; those whose thread ended are dropped at the next.
    std::mutex checks_mutex_;
    std::vector<std::shared_ptr<UploadCheck>> checks_;
    // The cleaner: the servers whose leftovers it tries next, and the server of the pass it is
    // making ("" none), both under clean_mutex_. clean_wake_ also tells the end of a pass.
    std::mutex clean_mutex_;
    std::condition_variable_any clean_wake_;
    std::set<std::string> clean_servers_;
    std::string cleaning_server_;
    // The leftovers the cleaner's pass took (under mutex_): no upload adopts them meanwhile; they
    // leave leftovers_ at the pass's end, or stay when the server couldn't remove them.
    std::vector<SavedLeftover> cleaning_;
    std::jthread cleaner_;
    // Browse's changes on servers and their looks (app_files.cpp): each server's account as asked
    // this session, the servers being asked, and the tasks running, those whose thread ended
    // dropped at the next start. All under files_mutex_.
    mutable std::mutex files_mutex_;
    std::map<std::string, server_files::Account> accounts_;
    std::set<std::string> accounts_asking_;
    std::atomic<bool> files_closing_{false}; // close() ran: what a stopped change did isn't followed up
    // After what its tasks use above (a paste waits for the cleaner, a copy cut off wakes it):
    // their threads are joined before those go.
    std::vector<std::shared_ptr<FilesTask>> files_tasks_;
    std::filesystem::path last_upload_dir_; // UI thread: where the upload dialog last picked from

    // Unpacking (app_unpack.cpp): every set a row brings, the next turn's number (all under mutex_);
    // the unpacker, which runs one child at a time, is below with the other threads.
    std::vector<std::shared_ptr<UnpackSet>> unpack_sets_;
    std::uint64_t next_turn_ = 1;
    std::condition_variable_any unpack_wake_;
    std::atomic<unpack::Fate> after_unpack_{unpack::Fate::keep}; // GuiState::after_unpack, for the unpacker
    // When done's Moves (app_after.cpp): the next turn's number, and the notifications of rows whose Move
    // won't run, which notices_due hands on (both under mutex_); the mover runs one at a time.
    std::uint64_t next_move_turn_ = 1;
    std::vector<NoticeDue> after_said_;
    std::condition_variable_any move_wake_;

    std::jthread saver_; // ends after workers_, unpacker_ and mover_: the saves they asked for are made, the last at its stop
    std::jthread unpacker_; // ends before saver_: what its last set came to is in the saver's last save
    std::jthread mover_;    // ends before saver_ too: a Move stopped by closing is saved waiting (it comes back paused)
    std::vector<std::jthread> workers_; // last member: stopped and joined first
};

} // namespace grab::gui
