#pragma once

// What grab-gui remembers between runs (%APPDATA%\grab\gui.json, see state_dir). Pure data +
// JSON, so it lives in grab_core and is unit-tested.

#include "auto_retry.hpp"
#include "conn_budget.hpp"
#include "json.hpp"
#include "schedule.hpp"
#include "util.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab {

struct WindowPlacement {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool maximized = false;
    bool operator==(const WindowPlacement&) const = default;
};

// The results' order chosen with a column header.
struct SortOrder {
    std::string key; // "name" | "size" | "modified"
    std::string dir; // "asc" | "desc"
    // With a Size sort, the sort before it ("name" or "modified"), which orders the folders after
    // the files (folders have no size); empty for their default order.
    std::string then_key{};
    std::string then_dir{};
    bool operator==(const SortOrder&) const = default;
};
// {"key":"modified","dir":"desc"}, or {"key":"size","dir":"desc","then":{"key":"name","dir":"asc"}};
// nullopt for anything else. A `then` that isn't a Name or Modified sort is dropped.
[[nodiscard]] std::optional<SortOrder> sort_from_json(const json::Value& v);
[[nodiscard]] json::Value sort_to_json(const SortOrder& s);

inline constexpr int min_parallel = 1;
inline constexpr int max_parallel = 8;
inline constexpr double min_limit_mibps = schedule::min_mibps;
inline constexpr double max_limit_mibps = schedule::max_mibps;

// The split between Browse (or Settings) and Downloads keeps the Downloads panel's share of the
// height the two take (DOWNLOADS-UI.md 4.1; the grip in the panel's head moves it), so it
// survives resizing, maximizing and DPI changes; the page also keeps both panes their minimum
// heights.
inline constexpr double split_min = 0.15;
inline constexpr double split_max = 0.85;
inline constexpr double split_default = 0.45; // the page's, while gui.json has none
// A share as kept: a number, clamped to split_min..split_max; nullopt for anything else.
[[nodiscard]] std::optional<double> split_from_json(const json::Value& v);

// The Downloads table's columns, as the page names them (DOWNLOADS-UI.md 5.1): the ones that
// sort, and whose width can be dragged; the ≡ handle and the two action slots do neither.
inline constexpr std::array<std::string_view, 7> download_columns = {"name", "status", "progress", "size",
                                                                     "speed", "eta", "priority"};
inline constexpr int min_column_px = 24;
inline constexpr int max_column_px = 4000;

// How the Downloads table shows its rows: the sort chosen with a column header and the widths
// dragged by hand, in CSS px; the page applies each column's own minimum.
struct DownloadsView {
    std::optional<SortOrder> sort;     // absent: the default order (no then_key)
    std::map<std::string, int> widths; // column -> px; absent: the column's default
    bool operator==(const DownloadsView&) const = default;
};
// {"sort":{"key":"size","dir":"desc"},"widths":{"name":320}}: a sort on another key or
// direction is dropped, and so are widths of unknown columns or not numbers; the others are
// clamped to min_column_px..max_column_px. Anything but an object is the default view.
[[nodiscard]] DownloadsView downloads_view_from_json(const json::Value& v);
[[nodiscard]] json::Value downloads_view_to_json(const DownloadsView& v);

struct GuiState {
    std::optional<WindowPlacement> window;
    // The window layout this file was last saved with (window_size::layout); 0 before grab 0.22,
    // whose smaller windows grow once to the new default size.
    int layout = 0;
    std::string last_remote;
    std::map<std::string, std::string> destinations; // remote -> last destination folder
    std::optional<SortOrder> sort;                   // absent: the default order
    std::optional<double> split;                     // the Downloads panel's share; absent: split_default
    DownloadsView downloads;
    int parallel = 4;                               // downloads at once, min_parallel..max_parallel
    // remote -> connection budget learned from refusals, as grab 0.17 and older saved it here; read
    // only, to carry it over to limits.json (learned_limits_path), and no longer written.
    std::map<std::string, int> server_limits;
    // How long steps took ("lsjson:Box.Guest" -> ms, a moving average), for the status bar's
    // progress where nothing can be counted.
    std::map<std::string, int> timings;
    bool verify_downloads = false;                   // check each download against the server's checksum
    // Settings → Uploads: what an upload does with a file already on the server, by
    // upload_existing.hpp's names: "ask" (the upload dialog asks, starting on Skip) or the choice
    // its "Always do this" saved. An older grab saving gui.json drops it: Ask again, which replaces
    // nothing unasked.
    std::string upload_existing = "ask";
    bool limit_on = false;                           // global download speed limit (↓)
    double limit_mibps = 5.0;                        // its value, kept while switched off
    // Outside the schedule's times for a direction the limits here apply; a change made during
    // them holds until the schedule's next change there.
    std::vector<schedule::Rule> speed_schedule;
    std::optional<schedule::Override> limit_change;
    // The uploads' own limit (↑), and its change during the schedule: gui.json's
    // "uploadLimitOn", "uploadLimitMiBps" and "uploadLimitChange", beside the download limit's
    // keys, which keep their meaning for an older grab. An older grab saving gui.json drops them
    // (and the schedule's upload speeds): the upload limit is off again.
    bool upload_limit_on = false;
    double upload_limit_mibps = 5.0;
    std::optional<schedule::Override> upload_limit_change;
    bool update_check = true;                        // look for a new release once a day
    std::int64_t last_update_check = 0;              // Unix seconds; 0 = never
    std::string latest_version;                      // the newest release seen ("0.7.0"), if any
    std::string latest_page;                         // its release page
    // Settings → Appearance: "auto" (follow Windows), "light" or "dark" (is_theme). gui.json's
    // "theme", written only when not Auto: an older grab ignores it and follows Windows, and
    // saving its settings drops it (Auto again).
    std::string theme = "auto";
    // Settings → Connection: try failed transfers again by themselves (auto_retry.hpp; the window's
    // only). gui.json's "autoRetry" {on, times, minutes}, written only when not the default (off, 3
    // times, 5 minutes); a value out of range is brought into it, one of another kind ignored.
    auto_retry::Settings auto_retry;
    // Settings → Interface (SETTINGS.md 3.6), the window's only: list each folder from the server
    // when Browse opens it (gui.json's "browseLive", off), and how dates and sizes are written
    // ("dateFormat": is_date_format; "sizeFormat": is_size_format). Each is written only when not
    // the default, as the theme: an older grab ignores them, and saving its settings drops them.
    bool browse_live = false;
    std::string date_format = "iso";
    std::string size_format = "iec";
    // Settings → Transfers → After download (AFTER-DOWNLOAD.md 3.10): unpack the archive sets a
    // download brings (gui.json's "unpack", off after the update: decision 4), and what happens to
    // their archives after a good unpack ("afterUnpack": "keep", "recycle" or "delete", unpack::
    // parse_fate's words; decision 3 keeps them). Each written only when not the default, as the
    // theme: an older grab ignores them, and saving its settings drops them.
    bool unpack = false;
    std::string after_unpack = "keep";
    // Keep the PC awake while grab downloads, uploads or unpacks (AFTER-DOWNLOAD.md 3.16, decision 8:
    // on by default). gui.json's "keepAwake", written only when off.
    bool keep_awake = true;
    bool operator==(const GuiState&) const = default;
};

// Settings → Appearance's choices: "auto", "light" or "dark".
[[nodiscard]] bool is_theme(std::string_view name);
// Settings → Interface's dates: "iso" (2026-11-30 14:05) or "windows" (the user's regional format).
[[nodiscard]] bool is_date_format(std::string_view name);
// Its sizes: "iec" (KiB, MiB: 1024), "explorer" (KB, MB like File Explorer: 1024) or "si" (kB,
// MB: 1000).
[[nodiscard]] bool is_size_format(std::string_view name);
// The styles util's texts follow in the window for those names (anything else: grab's own).
[[nodiscard]] util::DateStyle date_style_of(std::string_view name);
[[nodiscard]] util::SizeStyle size_style_of(std::string_view name);
// Whether the window is dark under `theme` while Windows' apps are dark (`windows_dark`, its
// AppsUseLightTheme) or not: Light and Dark hold it, anything else is Auto and follows Windows.
[[nodiscard]] bool theme_is_dark(std::string_view theme, bool windows_dark);

// What the tray icon follows: the downloads and uploads running, queued and paused, the bytes done
// of the known sizes of those running and queued, the archive sets waiting for their turn to unpack
// or unpacking (AFTER-DOWNLOAD.md 3.12), the failed transfers waiting to be tried again by themselves
// (Auto retry), the downloads whose "Move to" waits for its turn or moves (section 9), and a change to
// a server's files from Browse still going, by its words ("Copying holiday"; empty: none).
struct TrayStatus {
    int running = 0;
    int queued = 0;
    int paused = 0;
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
    int unpacking = 0;
    int retrying = 0;
    int moving = 0;
    std::string change;
};
// The tray icon's tooltip: "grab", "grab: 2 downloading, 1 paused, 43%", "grab: copying holiday",
// "grab: 2 downloading, 43%; copying holiday", "grab: 1 unpacking", "grab: 2 downloading, 43%, 1
// unpacking", "grab: 1 waiting to try again", "grab: 1 moving".
[[nodiscard]] std::string tray_tip(const TrayStatus& s);
// Whether grab-gui keeps working with its window closed (hidden in the tray, leaving by itself once
// this turns false): downloads or uploads running or queued, an archive set waiting for its turn to
// unpack or unpacking, a failed transfer waiting to be tried again by itself (3.20: leaving would lose
// its try), a download's Move waiting for its turn or moving, or a change still going. The window's
// queue end goes by the same (App::busy, 3.12).
[[nodiscard]] bool keeps_running(const TrayStatus& s);
// The tray's Quit asks this first while something keeps grab-gui running (empty: nothing does).
[[nodiscard]] std::string quit_question(const TrayStatus& s);
// What the notification says when closing the window hides grab-gui in the tray.
struct TrayNotice {
    std::string title;
    std::string text;
};
[[nodiscard]] TrayNotice tray_notice(const TrayStatus& s);

// Where the window keeps gui.json, queue.json and recent for the configuration at `grab_conf`:
// <config>/grab for the default one, <config>/grab/configs/<config_folder_name> for any other
// (GRAB_CONFIG, --config), so two configurations' windows never share a queue (review G35).
[[nodiscard]] std::filesystem::path state_dir(const std::filesystem::path& grab_conf);
// The window's WebView2 profile for the configuration at `grab_conf`: empty (the Default one) for
// the default configuration, "grab-<config_key of its folder>" for any other. The page's colour
// scheme belongs to the profile, so two configurations' windows don't set each other's.
[[nodiscard]] std::string webview_profile(const std::filesystem::path& grab_conf);

// The window's recent searches (state_dir's "recent"): a JSON array of the page's entries, at
// most recent_max, newest first. Sealed for the current Windows user (DPAPI), as the file lists
// are: what was searched for is unreadable to other accounts and to a copy of the file.
inline constexpr std::size_t recent_max = 20;
// An empty array when there is none. One that can't be read (damaged, another user's, DPAPI
// failing for now) is moved aside as "recent.bad-<time>" first, so the next save doesn't
// replace it, and the list starts empty (review G215).
[[nodiscard]] json::Value load_recent(const std::filesystem::path& file);
// Keeps the first recent_max objects (an entry's text at most 4 KiB); none removes the file.
bool save_recent(const std::filesystem::path& file, const json::Value& items);

// One file of a folder download, as saved.
struct SavedFile {
    std::string path; // relative to the folder
    std::uint64_t size = 0;
    std::string modtime;
    // "queued" | "paused" | "done" | "skipped" | "failed" (since 0.22; grab 0.21 reads it as
    // "queued", which retries the file, as a restart did then)
    std::string state = "queued";
    bool fetched = false;  // done by the download, not found on disk already
    bool verified = false; // checked against the server's checksum
    std::string local = {}; // Keep both: its second-copy name, relative to the folder
    std::string error = {}; // a failed file's
    // Its priority in the folder: "high" | "normal" | "low", written only when not normal (since
    // 0.22; grab 0.21 reads only the keys it knows, so its files are all normal there).
    std::string priority = "normal";
    // An upload's file whose server copy verify found different: its retry replaces that copy,
    // grab's own (upload::Tree::resend). Written only when set; downloads never set it.
    bool resend = false;
    // An upload's file with an existing-file choice of its own (upload::Tree::choices: the
    // dialog's choice for that file, or the answer to a file that turned up there later), by
    // upload_existing.hpp's names; "" none, it follows the upload's. Written only when set.
    std::string choice = {};
    bool operator==(const SavedFile&) const = default;
};

// An unfinished download, kept across restarts in state_dir's queue.json.
struct SavedDownload {
    std::string remote;
    std::string mode = "file"; // "file" | "folder"
    std::string path;
    std::string name;
    std::string dest;
    std::uint64_t total = 0;
    std::vector<SavedFile> files; // a folder's files, once it was listed
    std::string priority = "normal"; // bandwidth priority: "high" | "normal" | "low"
    // Saved for an update's restart while it was running or queued: it continues by itself
    // instead of coming back paused.
    bool resume = false;
    // The free-space check is done: "Download anyway" was chosen, or Resume after it paused it.
    bool space_ok = false;
    // A different file already there: "replace" | "both" | "skip", "" not answered (existing.hpp).
    std::string existing = {};
    std::string local_name = {}; // a file's Keep-both name
    // A folder's files shown (true) or folded (false) by the user in the Downloads table; unset:
    // open unless the folder is done or cancelled.
    std::optional<bool> expanded = {};
    // The character it puts in place of those Windows can't have in a name, as [grab]
    // name_replace was when it was added (local::Mapping): its partial files are found by the
    // names it started with. "" grab's look-alikes, as every download saved before 0.28 (since
    // 0.28; written only when set; one local::replace_problem refuses reads as "").
    std::string name_replace = {};
    // A save-to rule's own folder: its files land in `dest` itself, not dest\<its name>
    // (queue_row::Row::dir_is_dest; "dirIsDest", since 0.30, written only when set). An older grab
    // reads the row without it: resumed there, it lands in dest\<its name>.
    bool dir_is_dest = false;
    // The folder of the save-to rule that chose `dest`, for showing ("rule", since 0.30, written
    // only when set); "" Save to or Download to….
    std::string rule = {};
    // Unpacking (AFTER-DOWNLOAD.md 3.9), each written only when set, since 0.31. An older grab reads
    // such a row as an unfinished download that comes back paused: its Resume finds the files there
    // ("already there, nothing fetched") and ends done, without unpacking.
    //   unpack       the row unpacks its sets (Item::unpack_wanted: the switch at enqueue, or Unpack;
    //                "Don't unpack" clears it)
    //   fetched      a file row's download fetched its file (a folder's files have their own mark)
    //   servers      a file row's download ended with the server's file at its name (not a Skip
    //                that kept the user's own, nor a Keep-both copy): only such a part is grab's own
    //   verified     a file row's Verify proved its file the server's (a damaged part stays, 3.7)
    //   done         its download ended done: it is saved for its sets, and comes back done
    //   unpackSets   [{first, state, error?, existing?, archives?, asked?, resume?}]: each set of the
    //                row with a state, `first` its first part's path below the row's folder ('/'),
    //                `state` unpack_rows::saved_name's word, `error` its message, `existing` the answer
    //                to its clash question when one was given, `archives` "kept" or "gone" after a
    //                good unpack, `asked` the menu's Unpack asked for it, `resume` it goes on by
    //                itself after an update's restart
    bool unpack = false;
    bool fetched = false;
    bool servers = false;
    bool verified = false;
    bool done = false;
    struct UnpackSet {
        std::string first;
        std::string state;
        std::string error = {};
        std::string existing = {};
        std::string archives = {};
        bool asked = false;
        bool resume = false;
        bool operator==(const UnpackSet&) const = default;
    };
    std::vector<UnpackSet> unpack_sets = {};
    // "When done" (AFTER-DOWNLOAD.md section 9), each written only when set, since 0.31. An older grab
    // ignores them: the row only downloads (and unpacks) there.
    //   open, show, moveTo  the row's choices (after_done::Choices): open the result, show it in
    //                       Explorer, move it to that folder
    //   after               its when-done once the download ended: "waiting" (for its unpack, for its
    //                       turn, or moving) or "paused"
    //   afterExisting       the answer to its move's question about a name taken in the target
    //   afterResult         what its Move moves, once planned (a file row's unpacked file is known only
    //                       until a restart)
    //   afterResume         it goes on by itself after an update's restart
    //   moveTemp            a copy's temp in the target while it ran (move_to::is_temp): removed at the
    //                       next start
    bool open = false;
    bool show = false;
    std::string move_to = {};
    std::string after = {};
    std::string after_existing = {};
    std::string after_result = {};
    bool after_resume = false;
    std::string move_temp = {};
    bool operator==(const SavedDownload&) const = default;
};

// Queue order: moves `id` to just before `before` (0 = to the end). Unknown ids, or moving an
// item before itself, change nothing. Returns whether the order changed.
bool move_before(std::vector<int>& ids, int id, int before);

[[nodiscard]] std::vector<SavedDownload> parse_queue(std::string_view json_text); // bad entries skipped
// queue.json as saved: nullopt when there is none; an error when it exists but can't be read or
// isn't a JSON array, so that it is never replaced unseen (review G212).
[[nodiscard]] std::expected<std::optional<std::vector<SavedDownload>>, std::string>
read_queue(const std::filesystem::path& p);
[[nodiscard]] std::string queue_to_json(const std::vector<SavedDownload>& items);

// An unfinished upload (UPLOADS.md 5.9), kept in state_dir's uploads.json beside queue.json. Its
// own file: queue.json is a bare array that an older grab reads as downloads, so an upload saved
// there would come back as a download of its server path.
struct SavedUpload {
    std::size_t pos = 0;       // its place among the downloads and uploads saved, in the queue's order
    std::string server;
    std::string kind = "file"; // "file" | "folder"
    std::string source;        // the local file or folder, UTF-8
    std::string into;          // the server folder it goes into, grab's form ("" the login folder)
    std::string path;          // where it goes there: the file or folder, grab's form
    std::string name;
    std::uint64_t total = 0;
    std::string priority = "normal";
    std::string existing = {}; // a file already there: upload_existing.hpp's names, "" ask
    bool resume = false;       // as SavedDownload::resume
    std::optional<bool> expanded = {};
    std::vector<SavedFile> files;     // a folder's files, once walked (SavedFile::local: a Keep-both name)
    std::vector<std::string> folders; // a folder's own folders below it, as walked (empty ones too)
    std::vector<std::string> made;    // the server folders it made, below it ("" itself): a cancel removes them
    std::vector<std::string> temps;   // its temp files left on the server: its next run removes them
    // A file whose server copy verify found different: its retry replaces that copy (Item::resend).
    bool resend = false;
    bool operator==(const SavedUpload&) const = default;
};

// A server folder an upload changed (the window's Browse lists it live while its listings are
// older): when the last upload there ended, and whether the folders below it changed too.
struct SavedChanged {
    std::string server;
    std::string path; // grab's form
    bool below = false;
    std::int64_t ended = 0; // Unix seconds
    bool operator==(const SavedChanged&) const = default;
};

// What uploads left on the server to undo (UPLOADS.md 5.3), tried again at the next start: a temp
// file of grab's, a big file's partial upload (by its record), a folder an upload made (removed
// only once empty).
struct SavedLeftover {
    std::string server;
    std::string kind; // "temp" | "partial" | "folder"
    std::string path; // on the server, grab's form
    bool operator==(const SavedLeftover&) const = default;
};

// uploads.json: {"version": 1, "uploads": [...], "leftovers": [...], "changed": [...]} ("changed"
// only when there are some).
struct SavedUploads {
    std::vector<SavedUpload> uploads;
    std::vector<SavedLeftover> leftovers;
    std::vector<SavedChanged> changed;
    bool operator==(const SavedUploads&) const = default;
};
inline constexpr int uploads_version = 1;
// Bad entries skipped, as parse_queue.
[[nodiscard]] SavedUploads parse_uploads(std::string_view json_text);
// uploads.json as saved: nullopt when there is none; an error when it exists but can't be read,
// isn't a JSON object, or is of a newer version, so that it is never replaced unseen.
[[nodiscard]] std::expected<std::optional<SavedUploads>, std::string> read_uploads(const std::filesystem::path& p);
[[nodiscard]] std::string uploads_to_json(const SavedUploads& u);
// The saved downloads (queue.json's order) and uploads (at their SavedUpload::pos) in one order:
// each entry {upload?, its index in its own list}. An upload whose place is past the others goes
// after them; downloads fill the places between, in their order (an older grab may have changed
// queue.json since).
[[nodiscard]] std::vector<std::pair<bool, std::size_t>> combined_order(std::size_t downloads,
                                                                       const std::vector<SavedUpload>& uploads);

// Unknown or malformed content yields defaults for the affected fields, never an error: a
// broken state file must not keep the GUI from starting.
[[nodiscard]] GuiState parse_gui_state(std::string_view json_text);
[[nodiscard]] std::string gui_state_to_json(const GuiState& state);

// gui.json as saved: nullopt when there is none; an error when it exists but can't be read or
// isn't a JSON object, so that the defaults never replace it unseen (review G213).
[[nodiscard]] std::expected<std::optional<GuiState>, std::string> read_gui_state(const std::filesystem::path& p);
// The connection limits grab learned per server from refusals, shared by the window and the
// command (review G195): state_dir's "limits.json", {"server": n, "find checks": {...}, "limit
// details": {"server": {...}}} (see save_find_check and load_limit_entries). `before`: what
// gui.json held as "serverLimits" (grab 0.17 and older), used while the file doesn't exist yet.
[[nodiscard]] std::filesystem::path learned_limits_path(const std::filesystem::path& grab_conf);
// The plain numbers, by server, whatever they were learned under.
[[nodiscard]] std::map<std::string, int> load_learned_limits(const std::filesystem::path& file,
                                                             const std::map<std::string, int>& before = {});
// Sets one server's learned limit as a plain number (taken as learned under the ceiling and route
// of now, budget::Learned::adopted), or drops it (nullopt) with what is kept beside it, under the
// settings lock and from the file as it is then: both programs write it.
[[nodiscard]] std::expected<void, std::string> save_learned_limit(const std::filesystem::path& file,
                                                                  const std::string& server, std::optional<int> limit,
                                                                  const std::map<std::string, int>& before = {});
// Each server's learned limit with what limits.json keeps beside it (LIMITS.md 3.5): the plain
// number as grab 0.21-0.28 read it, and under "limit details" (a key no server name can be) the
// ceiling and route it was learned under, when, and the times of the tries at one more. A number
// without details, or with damaged ones, is adopted (budget::Learned::adopted); details without a
// number are ignored.
[[nodiscard]] std::map<std::string, budget::Learned> load_limit_entries(const std::filesystem::path& file,
                                                                        const std::map<std::string, int>& before = {});
[[nodiscard]] std::optional<budget::Learned> load_limit_entry(const std::filesystem::path& file, const std::string& server,
                                                              const std::map<std::string, int>& before = {});
// Changes one server's entry under the settings lock, from the file as it is then (the merges of
// budget::lowered and the rest): `change` gets the entry (nullopt: none) and returns what to keep
// (nullopt: none). Written only when that differs; the other servers' entries and the find checks
// stay. Gives what the file holds for the server then.
using LimitChange = std::function<std::optional<budget::Learned>(const std::optional<budget::Learned>&)>;
[[nodiscard]] std::expected<std::optional<budget::Learned>, std::string>
change_limit_entry(const std::filesystem::path& file, const std::string& server, const LimitChange& change,
                   const std::map<std::string, int>& before = {});

// A server's answer to grab's find check (ssh_find.hpp), which limits.json keeps beside the
// limits under "find checks", per login ("user@host:port"), so that neither program asks it
// again each run (engine::find_memory says how long it holds).
struct SavedFindCheck {
    bool works = false;
    std::string answer;
    std::int64_t checked = 0; // Unix seconds
    bool operator==(const SavedFindCheck&) const = default;
};
// `login`'s saved answer; nullopt when there is none (or no file, or a damaged one).
[[nodiscard]] std::optional<SavedFindCheck> load_find_check(const std::filesystem::path& file, std::string_view login);
// Sets `login`'s answer, or drops it (nullopt), under the settings lock and from the file as it
// is then; answers checked before `drop_before` (Unix seconds) go too. The limits stay; `before`
// as for save_learned_limit, so the first answer saved doesn't lose gui.json's old limits.
[[nodiscard]] std::expected<void, std::string> save_find_check(const std::filesystem::path& file, std::string_view login,
                                                               const std::optional<SavedFindCheck>& check,
                                                               std::int64_t drop_before,
                                                               const std::map<std::string, int>& before = {});

// Replaced in one step (util::write_file_atomic); the error says why it couldn't be.
[[nodiscard]] std::expected<void, std::string> save_gui_state(const std::filesystem::path& p, const GuiState& state);

} // namespace grab
