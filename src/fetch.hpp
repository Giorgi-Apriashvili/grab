#pragma once

// grab's own resumable file download. A file is fetched in byte ranges: several streams, each on
// a connection of the server's pool reading its range with SFTP READs of exact bounds, write into
// "<name>.grabpart" at the right offsets, and "<name>.grabpart.json" records how much of each
// chunk is on disk. Stopping keeps both; the next run continues from there, even after grab
// restarts. The streams of all downloads share each server's connection budget (conn_budget).
//
// Those files are grab's only when the record parses and names the same server file: grab never
// replaces, reuses or deletes anything it can't prove it made. When the names are taken by
// something else (the user's files, or files of a folder being downloaded), a download uses
// "<name>.2.grabpart" and so on.

#include "config.hpp"
#include "conn_budget.hpp"
#include "rate.hpp"
#include "ssh.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::ssh {
class Pool;
} // namespace grab::ssh

namespace grab::fetch {

inline constexpr std::uint64_t min_chunk = std::uint64_t{16} << 20;
inline constexpr std::uint64_t max_chunk = std::uint64_t{128} << 20;
// A busy range is split for an idle stream only when both halves get at least this much (split's
// default); a download splits from min_split_grab, a piece costing one round trip on a connection
// the pool keeps.
inline constexpr std::uint64_t min_split = std::uint64_t{4} << 20;
inline constexpr std::uint64_t min_split_grab = std::uint64_t{1} << 20;
// READs grab's engine keeps in flight per connection (a Storage Box connection's speed follows it).
inline constexpr int grab_depth = 64;
// Under a speed limit of `rate` bytes/s (> 0), on one of `streams` connections reading under it:
// READs of an eighth of a second of its part (32 KiB up to the largest READ), so data comes evenly.
[[nodiscard]] std::uint64_t limited_read(std::uint64_t rate, int streams);
// ...and the most such a connection keeps on its way, each READ asked for after its tokens: a
// quarter second of the limit between them, at least two READs, so a connection carries its part
// over a round trip of up to a quarter second (one READ at a time reached only about 2 MiB/s per
// connection on Main, whatever the limit). No more: connections that just logged in get their
// replies late at first (TCP's slow start) while their READs go on being asked for, and what they
// have on their way then comes all at once, above the limit.
[[nodiscard]] std::uint64_t limited_in_flight(std::uint64_t rate, int streams);
// A limit switched on or lowered while a connection has more than this on its way drops it (its
// range goes on over a new login), as nothing can call back READs already asked for; with less, it
// is charged to the new rate. At least two of the largest READs: a new login costs about a second
// with nothing coming, more than that much costs at a lowered limit.
[[nodiscard]] std::uint64_t limited_keep(std::uint64_t rate, int streams);
// A stream stepping aside with at most this much on its way waits for it (and writes it) and hands
// its connection to the pool, where Play or another download takes it without a login: about a
// second on a Storage Box connection (1.3-2.5 MiB/s), less than its login (1.3-3.5 s). More is
// dropped with the connection, as the waiter would wait for it.
inline constexpr std::uint64_t hand_over_max = std::uint64_t{2} << 20;
// How long downloads keep Play's depth after its stream stopped being urgent (Connections::urgent):
// a player reads in bursts, each of which would find the downloads' queues full again.
inline constexpr std::chrono::seconds urgent_hold{2};
// A server that refuses every connection this long, with no data meanwhile, fails the download:
// it is full with something else's connections (review G9).
inline constexpr std::chrono::minutes refused_give_up{5};
// Whether logins turned away (or "not now") have gone on for refused_give_up: from the first
// (`since`, set by the first call) on the pool's clock. Started again while the program has
// connections of its own logged in to the server: those work, so it is a cap or a login gate
// holding new ones back, not a server full of others', and the caller waits on (LIMITS.md 3.10).
[[nodiscard]] bool refused_too_long(const ssh::Pool& pool, std::optional<std::chrono::steady_clock::time_point>& since);
// Whether a transfer has had a connection in this run. A folder's files share the folder's: they ask
// for one several at a time, and the server may refuse one's login before another has said that it
// got the connection there was. Thread-safe.
class Reached {
public:
    // One request of the server's pool for a connection, while it lives; got(): it came.
    class Ask {
    public:
        explicit Ask(Reached& reached) : reached_(reached) { reached_.begin(); }
        ~Ask() { reached_.end(got_); }
        Ask(const Ask&) = delete;
        Ask& operator=(const Ask&) = delete;
        void got() { got_ = true; }

    private:
        Reached& reached_;
        bool got_ = false;
    };
    // Whether one came, once the requests under way have ended (a refused login ends them at once).
    [[nodiscard]] bool had();

private:
    void begin();
    void end(bool got);
    std::mutex mutex_;
    std::condition_variable changed_;
    int asking_ = 0;
    bool had_ = false;
};
// A transfer under way when the server refuses another login of it (ADD-SERVER.md 5.9: the password
// changed meanwhile, say) goes on over the connections there are: whether it does, for one that had
// a connection in this run, while the program has any open there. The pool makes no login meanwhile
// (Pool::Remembered), so asking it again each refused_login_rest costs the server nothing. One that
// never had a connection, a queue's next item, fails at once instead.
[[nodiscard]] bool goes_on(const ssh::Pool& pool, Reached& reached);
inline constexpr std::chrono::seconds refused_login_rest{1};
// Whether a connection dropped now (for a new speed limit, or for the one waiting for it) could be
// made again: not while the pool remembers a refused login.
[[nodiscard]] bool replaceable(const ssh::Pool& pool);

// Chunk size for a file of `size` bytes fetched over up to `streams` connections: enough chunks
// to keep every stream busy, within [floor, max_chunk]. A download passes min_split_grab (a chunk
// costs a round trip), so a folder's 20 MiB file spreads over its connections too.
[[nodiscard]] std::uint64_t chunk_size_for(std::uint64_t size, int streams, std::uint64_t floor = min_chunk);
// The streams a transfer with `remaining` bytes to go could keep busy, were the server's budget
// higher (full use, LIMITS.md 3.4): one per two of a split's smallest pieces (min_split_grab), 1
// up to the 16 a transfer runs at most.
[[nodiscard]] int streams_wanted(std::uint64_t remaining);

// A byte range of the file and how much of it, from its start, is on disk.
struct Range {
    std::uint64_t start = 0;
    std::uint64_t length = 0;
    std::uint64_t done = 0;
    [[nodiscard]] std::uint64_t remaining() const { return length - done; }
    bool operator==(const Range&) const = default;
};

// Progress of one partial file, saved as "<name>.grabpart.json". The ranges cover the file
// exactly; they start as equal chunks, and near the end a stream that ran out of work splits
// the busiest range so the last bytes don't trickle in over a single connection.
struct State {
    std::string rclone_remote;
    std::string path;    // remote path
    std::uint64_t size = 0;
    std::string modtime; // as rclone reports it; a changed file starts over
    std::vector<Range> ranges;

    [[nodiscard]] std::uint64_t bytes_done() const;
    [[nodiscard]] bool complete() const;
    bool operator==(const State&) const = default;
};

[[nodiscard]] State new_state(std::string rclone_remote, std::string path, std::uint64_t size, std::string modtime,
                              std::uint64_t chunk);
// Splits the unfinished tail of range `i`: of its bytes not asked for yet, the second half
// (rounded to 64 KiB) becomes a new range appended at the end, whose index is returned. `asked`:
// bytes past its done ones that its stream has already asked the server for (grab's engine), which
// stay with it so none is fetched twice. nullopt when either part would be below `min_piece`.
std::optional<std::size_t> split(State& s, std::size_t i, std::uint64_t asked = 0, std::uint64_t min_piece = min_split);
// Whether two modification times are the same moment, however written: rclone writes them in this
// PC's time zone (so a time zone change, or summer time, changes the text), grab's engine in UTC.
[[nodiscard]] bool same_modtime(std::string_view a, std::string_view b);
[[nodiscard]] std::string state_to_json(const State& s);
// nullopt for malformed or inconsistent state (ranges not covering the file exactly, progress
// beyond a range).
[[nodiscard]] std::optional<State> state_from_json(std::string_view text);

// The server's file as one STAT gives it.
struct RemoteStat {
    std::uint64_t size = 0;
    std::string modtime;
    bool is_dir = false;
};

// Whether a local copy already holds the server's file: the same size, and modified no earlier
// than the server's copy (2 s slack for coarse file systems). grab and rclone give a finished
// file the server's time; a later one is a copy made after the server's last change, e.g. by an
// older grab. Times in nanoseconds since 1970 UTC; without the server's time, size decides.
[[nodiscard]] bool up_to_date(std::uint64_t local_size, std::int64_t local_mtime, std::uint64_t size,
                              std::optional<std::int64_t> modtime);
// The same for a file on disk (false when there is none); `modtime` as rclone reports it.
[[nodiscard]] bool up_to_date(const std::filesystem::path& local, std::uint64_t size, std::string_view modtime);

// Where a file comes from: the server (its rclone_remote, which partial downloads are told apart
// by) and the file's path there.
struct Source {
    std::string rclone_remote;
    std::string path;
};

// One partial download's files: the data, and the record of its State beside it.
struct PartialFiles {
    std::filesystem::path part;   // <target>.grabpart, or <target>.<slot>.grabpart
    std::filesystem::path record; // the same name plus ".json"
    bool operator==(const PartialFiles&) const = default;
};
inline constexpr int max_slot = 9;
// Slot 1 is "<target>.grabpart"; slots 2 to max_slot are "<target>.<slot>.grabpart".
[[nodiscard]] PartialFiles partial_files(const std::filesystem::path& target, int slot);

// Names a partial download must not take, in a folder download where the folder's own files
// land; empty: none.
using Reserved = std::function<bool(const std::filesystem::path&)>;

struct Partial {
    PartialFiles files;
    State state;
};
// grab's partial download of `target` from the server file `remote_path`: the first slot, not
// reserved, whose record parses and names that file, from the rclone remote `rclone_remote` when
// one is given. The same path on another server is another file: its partial is left alone
// (review G20).
[[nodiscard]] std::optional<Partial> find_partial(const std::filesystem::path& target, std::string_view remote_path,
                                                  const Reserved& reserved = {}, std::string_view rclone_remote = {});
// The first slot for a new partial download of `target`: not reserved, and nothing at either name.
[[nodiscard]] std::optional<PartialFiles> free_partial(const std::filesystem::path& target, const Reserved& reserved = {});
// Its bytes done and total size.
[[nodiscard]] std::optional<std::pair<std::uint64_t, std::uint64_t>>
saved_progress(const std::filesystem::path& target, std::string_view remote_path, const Reserved& reserved = {},
               std::string_view rclone_remote = {});
// Deletes it: the record, and the data file while it has the size grab gave it. Nothing else.
void discard(const std::filesystem::path& target, std::string_view remote_path, const Reserved& reserved = {},
             std::string_view rclone_remote = {});
// Moves it to `to`'s first partial names, so a download to `to` goes on from it (Keep both after
// the file there turned out different; review G74). False when there is none, or `to`'s names
// are taken.
bool move_partial(const std::filesystem::path& from, const std::filesystem::path& to, std::string_view remote_path,
                  std::string_view rclone_remote);

// The connection pools of all servers, shared by every running download. Thread-safe.
class Connections {
public:
    // Called (from the thread that logged in) when a server's pool confirmed a lower limit
    // (refused): the budget it learned.
    using OnLearned = std::function<void(const std::string& server, int budget)>;
    explicit Connections(OnLearned on_learned = {}) : on_learned_(std::move(on_learned)) {}

    // Sets a server's budget (creating its pool); running streams above it finish normally.
    void configure(const std::string& server, int budget);
    // `weight`: bandwidth priority (high 4, normal 2, low 1); shares follow it. `play`: a Play
    // stream's seat, which a transfer steps aside for even at its share while it waits holding none
    // (budget::ServerPool::add_user).
    void join(const std::string& server, int id, int weight = 2, bool play = false);
    void set_weight(const std::string& server, int id, int weight);
    void leave(const std::string& server, int id);
    // Waits until `id` may open one more connection; false when `stop` was requested first.
    // `staggered`: kept ServerPool::stagger after the last start, as reserve's first seat is (a
    // search's, a list fetch's, a walk's or Verify's: logins on Main start as they always did);
    // downloads pass false, the server's ssh::Pool pacing its own logins.
    bool acquire(const std::string& server, int id, std::stop_token stop, bool staggered = true);
    // One more connection for `id` (joined) only if one is free now: within the budget, and no
    // other user waiting for one. It never waits and never counts as waiting, so no download hands
    // a connection back for it: a preview's extra connections, the viewer's neighbours fetched
    // ahead. Released as acquire's.
    [[nodiscard]] bool try_acquire(const std::string& server, int id);
    // Takes up to `id`'s whole share at once (for a walk that manages its own connections,
    // Listing), at most `at_most`; at least 1 unless stopped (0). The first is acquire's, staggered;
    // the rest follow at once. With `settle`, it waits that long for downloads above their shares
    // to hand connections back first.
    int reserve(const std::string& server, int id, std::stop_token stop, int at_most = 1 << 20,
                std::chrono::milliseconds settle = std::chrono::milliseconds(0));
    void release(const std::string& server, int id, int count = 1);
    // When `id` holds more connections than its share while another download waits for its own
    // (e.g. one just joined), gives one up and returns true; the caller then stops that stream
    // and must not release it again.
    bool yield_if_over_share(const std::string& server, int id);
    // Whether a user of the server other than `id` holds or waits for a connection (Play's idle
    // streams then give theirs back: one held to its share by Play's weight never waits).
    [[nodiscard]] bool others_present(const std::string& server, int id);
    // Play (play_stream.hpp): `depth` > 0 while its stream `id` on the server warms up or has a
    // request waiting for bytes; 0 once it no longer does. Meanwhile, and urgent_hold after, the
    // server's downloads keep at most that many READs in flight per connection, Play's own: a
    // Storage Box shares itself among READs in flight and a link fills its queues, so a download's
    // 64 per connection would hold Play's bytes back.
    void urgent(const std::string& server, int id, int depth);
    // READs a download's connection may keep in flight now: `normal`, or Play's depth (above).
    [[nodiscard]] int read_depth(const std::string& server, int normal);
    // A login to the server was turned away, as its ssh::Pool reported it (the program's
    // ssh::Pools::on_refusal; never by the downloads themselves, so nothing counts twice): counted,
    // and a limit the pool confirmed (`verdict.lowered`) lowers the budget (running streams above it
    // finish normally) and goes to on_learned.
    void refused(const std::string& server, const budget::Verdict& verdict);
    // How many refusals this server has had so far: a download that ends with the same number it
    // started with had none.
    [[nodiscard]] std::uint64_t refusals(const std::string& server);
    // How many connections `id` (joined) could use now: a download's streams, were the budget
    // higher; forgotten when it leaves.
    void wants(const std::string& server, int id, int connections);
    // How often the server's connections were all seen in use with someone wanting more (full use,
    // LIMITS.md 3.4): a run that ends with a higher number than it started with had full use.
    [[nodiscard]] std::uint64_t full_uses(const std::string& server);
    // Whether the server's connections are all in use now with someone wanting more (what full_uses
    // counts), and whether any user holds or waits for one: the window's looks for a try at one more.
    [[nodiscard]] bool full(const std::string& server);
    [[nodiscard]] bool busy(const std::string& server);
    [[nodiscard]] int active(const std::string& server, int id);
    [[nodiscard]] int budget(const std::string& server);
    // The server's connections in use now, by every user.
    [[nodiscard]] int in_use(const std::string& server);
    // `id`'s fair part of the server's budget now.
    [[nodiscard]] int share(const std::string& server, int id);
    // A pool id of its own for a short user (a listing): negative, so never a download's.
    [[nodiscard]] int new_id();

private:
    std::atomic<int> next_id_{0};
    budget::ServerPool& pool(const std::string& server); // caller holds mutex_
    // Counts full use (full_uses) when the server's connections are all taken and someone waits for
    // one or could use more than it has (full_locked). Caller holds mutex_.
    void note_full(const std::string& server, const budget::ServerPool& p);
    [[nodiscard]] bool full_locked(const std::string& server, const budget::ServerPool& p) const;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::map<std::string, budget::ServerPool> pools_;
    std::map<std::string, std::uint64_t> refusals_;
    std::map<std::string, std::uint64_t> full_uses_;
    std::map<std::string, std::map<int, int>> wants_; // server -> user -> connections it could use
    struct Urgent {
        int depth = 0;
        std::chrono::steady_clock::time_point until; // max: while it is urgent
    };
    std::map<std::string, std::map<int, Urgent>> urgent_; // server -> Play's streams
    OnLearned on_learned_;
};

// Connections from a server's pool for one walk of a tree (a search's, a list fetch's, a folder's
// listing), which reads folders on as many at once: up to `at_most`, its share at High priority
// while downloads run, given back when destroyed (review G191). Pass connections() to the walk
// (ssh::WalkOptions::connections).
class Listing {
public:
    Listing(Connections& connections, std::string server, std::stop_token stop, int at_most = 8);
    ~Listing();
    Listing(const Listing&) = delete;
    Listing& operator=(const Listing&) = delete;
    [[nodiscard]] int connections() const { return held_; } // 0: stopped while waiting

private:
    Connections& connections_;
    std::string server_;
    int id_;
    int held_ = 0;
};

struct Progress {
    std::uint64_t bytes = 0; // on disk, including what earlier runs fetched
    std::uint64_t total = 0;
    double speed = 0;        // bytes per second that came, recent average (speed::Meter)
    std::optional<double> eta;
    int connections = 0;     // streams open right now
};

// exists: a different file is at the target (another size, or older than the server's) and the
// download may not replace it; nothing was replaced, and a partial download is kept.
enum class Outcome { done, stopped, failed, exists };
struct Result {
    Outcome outcome = Outcome::failed;
    std::string error;
    std::string note; // e.g. "the file changed on the server; started over"
    bool present = false; // done because the target already held the file (up_to_date); nothing fetched
    std::uint64_t size = 0; // the server's file, once looked at
    std::string modtime = {};
    // Failed by its connection to the server (the network, a timeout, a proxy, a server that broke
    // it off or kept refusing it), never by the login, the host key, the file or the disk: a later
    // try may get through (the window's auto-retry, auto_retry.hpp).
    bool connection = false;
    // Failed because the server refuses the login (ssh::held), here or for another caller before:
    // nothing else of that server gets through either until someone acts (ADD-SERVER.md 5.9).
    std::optional<ssh::Refused> login_refused = {};
};

struct Download {
    Source source;
    std::string server; // grab.conf section: the connection pool
    int id = 0;         // the download's id in the pools
    std::filesystem::path target; // DEST\<name>
    Reserved reserved;            // names the partial files must not take (a folder's own files)
    // A different file at the target may be replaced (the user chose Replace); otherwise run()
    // ends with Outcome::exists, checked before fetching and again before the final rename.
    bool replace = false;
    // The caller already joined the pool under `id` and leaves it itself: a folder whose files
    // are fetched one after another (or several at once) as one pool user.
    bool joined = false;
    // A speed limit shared with other downloads; nullptr or rate 0 = unlimited.
    rate::RateLimiter* limiter = nullptr;
    // Bandwidth priority (high 4, normal 2, low 1), read at each stream start and limiter
    // request, so a change applies while running. nullptr = normal.
    const std::atomic<int>* weight = nullptr;
    // Its bytes' flow in the limiter: rate::flow_of(id, member). A folder's file is a member of
    // the folder's share (member > 0, `weight` the folder's), taking `flow_part` of the folder's
    // turns, asked at each limiter request while a limit is on: its priority, against the folder's
    // other files reading. Unset: member 0, a download of its own.
    std::uint32_t member = 0;
    std::function<double()> flow_part;
    // At most this many streams at once, asked as each starts and at each read: a folder's file
    // gets its part of the folder's connections beside its other files downloading (by their
    // priorities; 0 while higher ones, or the folder's small files, take all it has). A stream over
    // it gives its connection up and goes on later from its bytes. Unset: no cap.
    std::function<int()> streams_cap;
    // Told +1 as a stream starts reading on a connection it holds and -1 as it stops, with
    // `all_in` once every byte of the file is in (it is being put in place, not waiting): a folder
    // shows a running file that doesn't read as waiting (the limiter sees only the files that ask
    // it, FairQueue).
    // Called from several threads.
    std::function<void(int delta, bool all_in)> on_reading;
    // Told the bytes of each READ's reply as it comes, from the stream's thread: the window's
    // speeds count what arrives where it arrives (speed.hpp).
    std::function<void(std::uint64_t)> on_received;
    // Sees each step before it is taken (`grab -v`: "sftp stat <path>", "sftp read <path> --offset
    // N --count M"); called from several threads.
    std::function<void(const std::vector<std::string>&)> on_command;
    // The server's pool of grab's own SSH connections, which the size check and the byte ranges go
    // through. Needed: without one the download fails.
    std::shared_ptr<ssh::Pool> pool;
    // How many times in a row the size check or a range is tried again after its connection failed
    // ([grab] retries), the waits between growing (transfer::backoff); data coming starts a range's
    // count again. 0: the first such failure fails the download.
    int retries = default_retries;
    // Whether the folder it is part of had a connection in this run (its files share this): then it
    // waits for one to come free rather than fail when the server refuses another login (goes_on).
    // nullptr: a download of its own.
    Reached* reached = nullptr;
};

// Fetches `d.source` into `d.target`, continuing a partial download. A target that is already
// up_to_date with no partial download in progress is kept (Result::present); a different one is
// replaced only with `d.replace` (else Outcome::exists). Stopping keeps the partial file and its
// state (Outcome::stopped); a failure keeps them too, so a retry continues.
[[nodiscard]] Result run(const Download& d, Connections& connections,
                         const std::function<void(const Progress&)>& on_progress, std::stop_token stop);

} // namespace grab::fetch
