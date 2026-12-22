#pragma once

// A folder download, shared by grab-gui's queue and the grab command. The folder is walked once
// over SFTP on the server's pooled connections (Job::pool), and files already on disk are not
// fetched again. Files from small_limit up take grab's resumable ranged download (fetch::run) as
// many at once as "At once" says, their pieces spread over the folder's connections; smaller ones
// go beside them on every free connection, many in flight on each (RCLONE-REPLACEMENT.md, phase
// 3). Of each kind, files of a higher priority (File::weight) start first. The whole folder is one
// user of its server's connection budget and one share of a speed limit.
//
// The caller owns the folder's state (Tree) and the mutex guarding it, so it can show the
// files and act on single ones (pause, resume, skip) while the download runs.

#include "config.hpp"
#include "engine.hpp"
#include "existing.hpp"
#include "fetch.hpp"
#include "folder.hpp"
#include "local_name.hpp"
#include "rate.hpp"
#include "verify.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace grab::folder {

// Why a running big file is being stopped; the folder's own stop ends every file.
enum class StopReason { none, pause, skip };

// Files under this size go beside the At once files on any free connection, many in flight on
// each (the user's choice, 2026-10-27). One can't be split over connections, so
// counting them against At once would leave most connections idle in a folder of small files.
// From here up a file is fetched as a single download is (fetch::run): resumable, its pieces
// spread over the folder's connections, and At once counts it.
inline constexpr std::uint64_t small_limit = std::uint64_t{2} << 20;

struct File {
    std::string path; // relative to the folder, '/'-separated
    std::uint64_t size = 0;
    std::string modtime;
    bool big = false; // fetched like a single file (resumable, At once counts it); otherwise beside them
    State status = State::queued;
    std::uint64_t bytes = 0;
    double speed = 0;
    std::optional<double> eta;
    std::string error;
    std::stop_source stop; // a running big file's own stop
    StopReason stop_reason = StopReason::none;
    bool fetched = false;  // done by this download, not found on disk already
    bool verified = false; // checked against the server's checksum (verify_files)
    // Where it goes instead, relative to the folder ("e01 (2).mkv"): Keep both, or a name another
    // file of the folder has on Windows (settle_names).
    std::filesystem::path local = {};
    // Its priority inside the folder (DOWNLOADS-UI.md 7): high 4, normal 2, low 1. Higher ones
    // start first, among the small files and among the big ones; running big files split the
    // folder's connections and its part of a speed limit by it. The grab command keeps every file
    // normal: the folder's order.
    int weight = 2;
    // A running big file none of whose streams reads now: its size check, or waiting for a
    // connection the folder's other files or another download hold; never once all its bytes are
    // in. The window shows it waiting or queued, as it isn't downloading. Not saved.
    bool waiting = false;
    // Failed by its connection to the server (fetch::Result::connection), never by the login, the
    // file or the disk: the window's auto-retry queues it again (retry_connection_files). Not
    // saved: a restored folder's failed files wait for Retry.
    bool connection = false;
};
[[nodiscard]] File make_file(std::string path, std::uint64_t size, std::string modtime);
// A file of a folder's files (sorted by path) whose name an earlier file or any folder of the
// listing has on Windows ("README" and "readme", folders "Docs" and "docs"; review G25), under the
// download's `mapping` (a:b and a?b are both a_b with '_'), gets a numbered one, as Keep both
// names them: "readme (2)", "a_b (2)".
void settle_names(std::vector<File>& files, const local::Mapping& mapping = {});
// A folder's file saved under another name than the server's: `saved` is its path in the folder
// on this PC, the characters Windows can't use replaced by `mapping` (or the look-alikes), or
// `numbered` (File::local, settle_names).
struct Renamed {
    std::string path; // the server's, relative to the folder
    std::filesystem::path saved;
    bool numbered = false;
};
// Those of `files`, in their order (what grab -n lists for a folder).
[[nodiscard]] std::vector<Renamed> renamed(const std::vector<File>& files, const local::Mapping& mapping = {});
// Which files take fetch::run (File::big): every file from small_limit up.
void set_big(std::vector<File>& files);

// A folder download's state. Every access holds the caller's mutex.
struct Tree {
    bool listed = false;
    std::vector<File> files;
    int connections = 0;   // open right now
    int files_at_once = 0; // its big files running
    // The connections its small files' workers hold now.
    int small_connections = 0;
    // Its small files' workers still at work, each claiming one of the folder's connections whether
    // it holds one now, waits for one, logs in again or waits after a broken connection: counted
    // from before the big files start (folder::run) until each finds no small file left. The big
    // files share only the connections the claim leaves, so a running big file that waits for a
    // connection meanwhile waits for the small files (the window says "Waiting").
    int small_claim = 0;
    // Folders below the folder that the walk couldn't read ("a/b: permission denied"): the rest is
    // downloaded and these are said (review G55).
    std::vector<std::string> unreadable;
    // The login the server refused that ended its last listing or run, or some of its files there
    // (fetch::Result::login_refused): the folder's row and the command go by it (ADD-SERVER.md 5.9).
    std::optional<ssh::Refused> login_refused;
    // Bumped wherever a file is queued again, or a file's priority or kind (File::big) changes: the
    // next file's cursors (next_queued) then start over from the first file. A file queued again
    // without it could be passed over, and the folder never end.
    std::uint64_t requeued = 0;
    // next_queued's cursors, by kind (small, big) and priority (high, normal, low): no queued file
    // of that kind and priority is before one, since `requeued` was `cursors_at`.
    std::array<std::array<std::size_t, 3>, 2> cursors{};
    std::uint64_t cursors_at = ~std::uint64_t{0};
};

// One of the three priorities' weights (high 4, normal 2, low 1): the nearest for any other.
[[nodiscard]] constexpr int priority_weight(int weight) { return weight >= 4 ? 4 : weight <= 1 ? 1 : 2; }
// The next file to start of the small ones or of the big ones (`big`), under the caller's mutex:
// the queued one of the highest priority, in folder order among those; nullopt when none is
// queued. It stays queued: the caller starts it under the same lock. Amortized O(1): cursors that
// only move forward until a file is queued again (Tree::requeued).
[[nodiscard]] std::optional<std::size_t> next_queued(Tree& tree, bool big);
// An unfinished file's priority (by its index), under the caller's mutex: queued ones move in the
// start order, a running one gets its new share at its next reads. Whether it changed anything.
bool set_priority(Tree& tree, std::size_t index, int weight);
// The running big files' parts of the folder's connections its small files don't claim (`free`),
// by their priorities (`weights`, in the same order): free × w / Σw, the connections left over one
// each by the largest remainders (ties: the higher priority, then the earlier file), so the parts
// add up to `free`; each at least 1, so every file keeps going. With fewer connections than files,
// 1 each for the highest priorities (the earlier file first) and 0 for the others, which wait; with
// none free (the small files claim them all), 0 each: they all wait.
[[nodiscard]] std::vector<int> connection_parts(int free, std::span<const int> weights);

struct Totals {
    std::uint64_t bytes = 0; // finished files plus the progress of the others
    std::uint64_t total = 0; // skipped files count in neither
    double speed = 0;
    std::optional<double> eta;
    std::size_t files = 0; // not skipped
    std::size_t files_done = 0;
};
[[nodiscard]] Totals totals(const Tree& tree);

// Actions on single files, by their index in Tree::files (the page's rows), under the caller's
// mutex. Each says whether it changed anything; an index past the files does nothing. Those that
// queue a file again bump Tree::requeued.
bool pause_file(Tree& tree, std::size_t index);
bool resume_file(Tree& tree, std::size_t index); // a file paused by itself
void resume_paused(Tree& tree);                  // every paused file
// A failed file is queued again, its error gone.
bool retry_file(Tree& tree, std::size_t index);
// A big file's partial download to delete once the caller's mutex is released: fetch::discard
// with these.
struct Discard {
    std::filesystem::path target;
    std::string remote_path;
    fetch::Reserved reserved;
};
// Where the folder's files land (dir: its local directory; `mapping`: the download's,
// Job::mapping), which no partial download may take. Under the caller's mutex.
[[nodiscard]] fetch::Reserved reserved_names(const std::filesystem::path& dir, const Tree& tree,
                                             const local::Mapping& mapping = {});
// `remote_path`: the folder's. Returns the partial download to delete after unlocking, if any,
// without its `reserved`: a batch of skips builds those once, outside the lock
// (queue_view::reserved_names). `skipped`: whether it changed anything. `mapping`: the download's.
std::optional<Discard> skip_file(Tree& tree, const std::filesystem::path& dir, const std::string& remote_path,
                                 std::size_t index, bool* skipped = nullptr, const local::Mapping& mapping = {});
// Failed files are queued again; with `all_unfinished` (after a cancel) every file not done or
// skipped.
void retry_files(Tree& tree, bool all_unfinished);
// Only the failed files whose connection failed (File::connection) queued again, their errors gone
// (the window's auto-retry, auto_retry.hpp); the others stay failed. How many.
std::size_t retry_connection_files(Tree& tree);

// How the files ended after run(), under the caller's mutex.
struct Outcome {
    std::size_t failed = 0;
    std::size_t by_connection = 0; // of those failed, by their connection (File::connection)
    std::size_t waiting = 0; // queued or paused
    std::string first_error; // "<path>: <error>"
};
[[nodiscard]] Outcome outcome(const Tree& tree);
// A folder whose files failed, as its row and the command say it: "2 files failed. <first
// error>", then what verification found of the files that came (`checked`, Checked::summary;
// empty when none ran), since a failed row shows only this.
[[nodiscard]] std::string failed_text(const Outcome& o, std::string_view checked = {});
// The folders below it the walk couldn't read (Tree::unreadable), for the row's message: "1 folder
// couldn't be read: a/b: permission denied", or the first of several and ", ..."; "" for none.
[[nodiscard]] std::string unreadable_text(const std::vector<std::string>& unreadable);

// Where a file of the folder goes (dir: the folder's local directory): its server name made
// safe by the download's `mapping` (Job::mapping), or its Keep-both name.
[[nodiscard]] std::filesystem::path target_of(const std::filesystem::path& dir, const File& f,
                                              const local::Mapping& mapping = {});

// The folder's own local directory: DEST\<folder name> (local::relative of its name, by `mapping`).
[[nodiscard]] std::filesystem::path local_dir(const std::filesystem::path& dest, const std::string& remote_path,
                                              const local::Mapping& mapping = {});
[[nodiscard]] std::string child_remote_path(const std::string& folder, const std::string& rel);
struct Job;
// A job's local directory: local_dir, or DEST\<job.local_name> when it has one, or DEST itself
// with Job::dir_is_dest.
[[nodiscard]] std::filesystem::path job_dir(const Job& job);
// The name a job's files are shown under in the existing-file question: its directory's, or the
// server folder's when that directory is a drive's root (a save-to rule's own folder into E:\).
[[nodiscard]] std::string shown_name(const Job& job);

// Deletes what a cancelled folder (`remote_path`) leaves behind: its big files' partial
// downloads, grab's by their records. Finished files stay; a small file is only written whole; so
// does one whose target `keep` names (another download writes it and goes on from that partial).
void discard_partials(const std::string& remote_path, const std::filesystem::path& dir, const Tree& tree,
                      std::string_view rclone_remote = {}, const local::Mapping& mapping = {},
                      const std::function<bool(const std::filesystem::path&)>& keep = {});

enum class Event {
    progress,   // bytes moved; frequent, so throttle what it triggers
    changed,    // a file started or ended
    checkpoint, // listed, or a pass over the queued files ended: worth saving
};

struct Job {
    const engine::Context* ctx = nullptr;
    fetch::Connections* connections = nullptr; // the server's pool; list() and run() need it
    // How many of its files it may download at the same time now: "At once", less what other
    // downloads hold; at least 1. Called without the caller's mutex. Unset: 4.
    std::function<int()> files_at_once;
    rate::RateLimiter* limiter = nullptr;      // nullptr: unlimited
    std::string server;                   // grab.conf section: the connection pool
    int id = 0;                           // the folder's id in the pool and the limiter
    // The folder's bandwidth priority against other downloads (its files share it by their own,
    // File::weight); nullptr = normal.
    const std::atomic<int>* weight = nullptr;
    std::string remote_path;
    std::filesystem::path dest; // DEST: files land in DEST\<folder name>\...
    // The local folder's name instead of the server's, e.g. "Season 1 (2)" when another pick of
    // the same command has that name too; empty: the server's (local_dir).
    std::filesystem::path local_name;
    // The folder's files land in DEST\... itself, not DEST\<folder name>\...: a save-to rule's own
    // folder, whose contents go into the rule's target (SAVETO.md 3.3).
    bool dir_is_dest = false;
    // Replace: different files already there may be replaced. Otherwise none is: conflicts were
    // answered before run() (skipped, or a second copy), and one that appears meanwhile fails.
    existing::Choice existing = existing::Choice::ask;
    engine::CommandHook on_command; // sees each step before it is taken (the walk, a file's reads)
    std::function<void(Event)> on_event; // called without the mutex held
    // Told the bytes of each READ's reply as it comes, small files' and big files' alike, from the
    // thread that read it, without the mutex: the folder's speed is what arrives (speed.hpp).
    std::function<void(std::uint64_t)> on_received;
    // Tests: called on the small files' thread before their workers start, which a busy machine
    // may start late.
    std::function<void()> on_small_start;
    // The server's pool of grab's own SSH connections, which the folder is walked and fetched
    // through. Needed, and so is `connections`.
    std::shared_ptr<ssh::Pool> pool;
    // How many times in a row a file's connection is tried again after it failed ([grab] retries,
    // fetch::Download::retries): its big files' ranges, and its small files' workers.
    int retries = default_retries;
    // How its files and its own folder are named on this PC: the mapping the download was added
    // with ([grab] name_replace then), kept while it lasts, so its partial files keep their names.
    local::Mapping mapping;
};

// Lists the folder into the tree, unless it is listed already. A stop returns early with the
// tree still unlisted. `by_connection`, when given, says whether a failure was only the
// connections' (ssh::walk's): a later try may get through; a login the server refused is noted in
// Tree::login_refused.
[[nodiscard]] std::expected<void, std::string> list(const Job& job, Tree& tree, std::mutex& m, std::stop_token stop,
                                                    bool* by_connection = nullptr);
// Marks queued files already complete on disk (fetch::up_to_date) as done; big ones with a
// partial download get its progress.
void mark_existing(const Job& job, Tree& tree, std::mutex& m);

// A queued file whose place holds a different file (another size, or older than the server's).
struct Conflict {
    std::string path;            // relative to the folder
    std::filesystem::path local; // the file there
    std::uint64_t size = 0;      // the server's
    std::string modtime;
};
// After mark_existing: the queued files that would replace a different file.
[[nodiscard]] std::vector<Conflict> conflicts(const Job& job, Tree& tree, std::mutex& m);
// The answer, under the caller's mutex: Skip leaves those files out, Keep both gives each a
// second-copy name, Replace changes nothing. `mapping`: the download's (Job::mapping).
void apply(existing::Choice choice, const std::vector<Conflict>& found, const std::filesystem::path& dir, Tree& tree,
           const local::Mapping& mapping = {});
// Fetches the queued files until none is left or `stop`. Files still running at a stop are
// queued again, ready for the next run.
void run(const Job& job, Tree& tree, std::mutex& m, std::stop_token stop);

// After run(): checks the files this download fetched, and has not checked yet, against the
// server's checksums (verify::run), each by its own path, whatever its local name. A file is
// marked verified as soon as its result is known, so a stop keeps what was done. Copies proven to
// differ are deleted and marked failed, as are copies that are gone, so a retry fetches them again;
// the others stay done. `base` gives the server's pool (or why there is none) and the caller's
// hooks (on_progress, on_command when the job has none); the rest comes from the job.
struct Checked {
    std::size_t files = 0; // checked; 0 when there was nothing to check
    verify::Report report;
    [[nodiscard]] std::string summary() const; // for the row and the command
};
[[nodiscard]] Checked verify_files(const Job& job, Tree& tree, std::mutex& m, verify::Request base,
                                   std::stop_token stop);

} // namespace grab::folder
