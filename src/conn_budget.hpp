#pragma once

// How many SSH/SFTP connections grab may open to one server, and how the downloads running on
// that server share them. A server cannot be asked for its limit, so grab starts from a known
// value (see default_budget), staggers connection starts so logins don't pile up (OpenSSH's
// MaxStartups), and lowers the budget when the server turns connections away in a way that shows
// its limit (Rule, LIMITS.md 3.3).

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::budget {

// Hetzner Storage Box hosts (<user>.your-storagebox.de).
[[nodiscard]] bool is_storage_box(std::string_view host);

// 14 for Storage Boxes, 12 elsewhere. Hetzner documents 10 connections per Storage Box account,
// but boxes accepted 16 on one account and 28 across a main account and its sub-account at
// once (2026-09 and 2026-10). Walks of the server (searches, lists) take theirs from the same
// budget (fetch::Listing). A refusal can still lower it.
[[nodiscard]] int default_budget(std::string_view host);

// The ceiling: [server] max_connections when it is written (1 or more), else the default.
[[nodiscard]] int ceiling(std::optional<int> configured, int default_value);
// The lower of the ceiling and what grab learned (LIMITS.md decision 1): a learned limit only ever
// lowers.
[[nodiscard]] int effective_budget(std::optional<int> configured, int default_value, std::optional<int> learned);

// ---- what grab keeps of a learned limit (limits.json; LIMITS.md 3.2, 3.4, 3.5) ----------------

// A short digest of a login and its route, which a learned limit is kept with, so a change of
// either drops it (LIMITS.md 3.2): 8 hex digits of `text`, the login (user@host:port), a line
// break, and the route ("directly", "SOCKS5 host:port", "HTTP host:port", "jump NAME"). limits.json
// then names no proxy.
[[nodiscard]] std::string route_digest(std::string_view text);

// What a learned limit is kept with, as the server is set up now: its ceiling and route_digest.
struct Under {
    int ceiling = 12;
    std::string route;
    bool operator==(const Under&) const = default;
};

// The waits before a try at one more after one that failed (LIMITS.md 3.4): 1 h, then doubling,
// at most a week. A limit just learned from refusals is tried one more probe_first later.
inline constexpr std::chrono::seconds probe_first{3600};
inline constexpr std::chrono::seconds probe_longest{7 * 24 * 3600};

// One server's learned limit as limits.json keeps it (LIMITS.md 3.5); times in Unix seconds.
struct Learned {
    int limit = 1; // a number the server took: the file never holds a try's
    // Kept without its "limit details" (grab 0.28 and older wrote the number alone, and so did
    // gui.json's old serverLimits): taken as learned under the ceiling and route of now, and due
    // for a try at once (3.2's upgrade).
    bool adopted = false;
    Under under;
    std::int64_t since = 0;       // when it was learned (0: not known)
    std::int64_t full = 0;        // when a run last used the whole limit and wanted more (0: not since the last try)
    std::int64_t probe_after = 0; // a try at one more is due from then
    std::int64_t probe_every = 0; // the wait the last failed try set (0: none failed since it was learned or one worked)
    bool operator==(const Learned&) const = default;
};

// The entry as it applies under `under` (3.2): one learned under the same ceiling and route, or an
// adopted one (then taken as learned under those), while below the ceiling; nullopt otherwise:
// none, or one learned under another ceiling or route, which any save drops.
[[nodiscard]] std::optional<Learned> applies(const std::optional<Learned>& entry, const Under& under);
// An adopted entry tied to `under` at its first use (3.2's upgrade): its details written, with
// nothing else changed (`since` unknown, a try still due at its first full use), so a ceiling or
// route changed later drops it as any other. One that doesn't apply goes; one with details stays.
[[nodiscard]] std::optional<Learned> adopt(const std::optional<Learned>& entry, const Under& under);
// Whether a try at one more is due at `now` (3.4): below the ceiling and past `probe_after` (an
// adopted number and one after a try that worked: at once).
[[nodiscard]] bool probe_due(const Learned& learned, std::int64_t now);

// The merges of 3.5. Each takes the server's entry as the file holds it when saving, under the
// settings lock, and returns what the file keeps then (nullopt: none), so a program that read the
// file an hour ago can't put an old number back. An entry learned under another ceiling or route
// than `under` (the saver's: grab.conf's now) is dropped by every one of them.
// A limit learned from refusals: the lower of the file's number and `limit`. One that changes the
// number is new: its first try at one more comes probe_first later.
[[nodiscard]] std::optional<Learned> lowered(const std::optional<Learned>& entry, int limit, const Under& under,
                                             std::int64_t now);
// A run had the whole limit open, wanted more, and nothing was turned away: `full` moves on to
// `now`, never back.
[[nodiscard]] std::optional<Learned> used_fully(const std::optional<Learned>& entry, const Under& under, std::int64_t now);
// The claim of a try at one more from `from`, while the file holds `from` and one is due:
// `probe_after` pushed one wait on (probe_every, else probe_first) and `full` spent, so another
// program, or this one after a crash, doesn't start another at once. nullopt: not this program's
// to start.
[[nodiscard]] std::optional<Learned> probe_claim(const std::optional<Learned>& entry, int from, const Under& under,
                                                 std::int64_t now);
// A try from `from` that worked (from + 1 open at once): from + 1, the next try due at once; at
// the ceiling the entry goes. Only over `from`: over anything else (a lower number learned
// meanwhile, a Forget) the verdict is dropped.
[[nodiscard]] std::optional<Learned> probe_worked(const std::optional<Learned>& entry, int from, const Under& under,
                                                  std::int64_t now);
// A try from `from` turned away: the wait doubles (probe_first the first time, probe_longest at
// most) from `now`. Only over `from`, as probe_worked.
[[nodiscard]] std::optional<Learned> probe_failed(const std::optional<Learned>& entry, int from, const Under& under,
                                                  std::int64_t now);
// A try that never had from + 1 open (a small file) gives its claim back: `before` (the entry the
// claim found) and `claimed` (what it wrote) say what, while the file still holds that claim;
// a `full` saved since stays.
[[nodiscard]] std::optional<Learned> probe_unused(const std::optional<Learned>& entry, const Learned& before,
                                                  const Learned& claimed, const Under& under);

enum class Failure {
    refused, // the server turned the connection away: too many, reset during the handshake
    fatal,   // trying again can't help: the login was refused, the host key changed, no permission
    other    // anything else: network, missing file, ...
};

// Who turned a connection away: the server (directly, or through the tunnel its proxy or jump host
// opened, before or after its hello), or the proxy or the jump host itself (SOCKS 02, HTTP 403 or
// 405, a close before the proxy's answer, the jump host's "resource shortage").
enum class From { server, proxy, jump_host };

// What grab knows of a login turned away, taken where it happened (ssh::Pool, LIMITS.md 3.3).
struct Refusal {
    int open = 0;   // the program's logged-in connections to the server then, in use or idle
    int others = 0; // its other logins that were connecting at any time during this one's (0: alone)
    From from = From::server;
    bool before_hello = false; // the server sent no hello (its "SSH-" line) first
    std::string hello;         // the server's software, as its last login that worked said it
    std::string said;          // the server's words before it closed, plain text ("Not allowed at this time")
    bool ended = false;        // the server ended the handshake itself, with a message of SSH's own (`said`: its words)
    [[nodiscard]] bool alone() const { return others == 0; }
};

// What a refusal teaches, by LIMITS.md 3.3's rules in order.
enum class Lesson {
    gate,         // the server's login gate (its words; an OpenSSH server dropping before its hello; an end of its own
                  // to the handshake): never a cap
    crowd,        // other logins were connecting meanwhile: not a cap by itself
    nothing_open, // none of the program's connections were open: the server is full of others' (G10)
    candidate,    // alone with some open: a cap at that number if the next refusal confirms it
    confirmed,    // the second: the limit drops to the number the first had open
    try_failed,   // a try at one more (Rule::probe) turned away alone with the old limit open: back to it
};

struct Verdict {
    Lesson lesson = Lesson::nothing_open;
    int limit = 1;                      // the limit after it
    bool lowered = false;               // confirmed below the limit before: `limit` is what was learned
    std::chrono::milliseconds pause{0}; // the pool's new logins wait this long (0: none)
    bool one_at_a_time = false;         // the pool logs in one at a time now
    // Logins have been turned away for Rule::still_after beside open connections, none working
    // since: said once (still_text).
    bool lasting = false;
};

// A try at one more on a pool (Rule::probe, LIMITS.md 3.4): none, under way, worked (one more were
// open at once), or turned away (the limit went back).
enum class Probe { none, trying, worked, failed };

// Whether `said` holds an OpenSSH login gate's words: "Not allowed at this time" (MaxStartups or the
// per-address penalties, 9.8 on) or "Exceeded MaxStartups" (8.2 to 9.7).
[[nodiscard]] bool gate_words(std::string_view said);
// Whether a server's hello names OpenSSH ("SSH-2.0-OpenSSH_10.6p1 Debian-5").
[[nodiscard]] bool openssh(std::string_view hello);
// What a refusal did, for -v, stderr and the log (LIMITS.md 3.10), `server` named: "Box turned away a
// connection with 4 open, twice: using 4 from now on". A limit learned that isn't `remembered`
// (another grab is connected there, decision 5): "...: using 4 for now, not remembered (another grab
// is connected to it)".
[[nodiscard]] std::string told(std::string_view server, const Refusal& refusal, const Verdict& verdict,
                               bool remembered = true);
// The evidence in a few words, for the log: "4 open · alone · the server · before its hello".
[[nodiscard]] std::string evidence(const Refusal& refusal);
// Said once when logins were turned away beside `open` working connections for Rule::still_after
// (Verdict::lasting; LIMITS.md 3.10): "Main still drops new connections; 4 are open and working. If
// Main limits connections, write max_connections = 4 for it".
[[nodiscard]] std::string still_text(std::string_view server, int open);

// What one server's refusals have taught a pool (LIMITS.md 3.3): the candidate waiting for its
// confirming refusal, the pause after a refusal that taught nothing, and logins one at a time after
// a crowd or a gate. Not thread-safe; the pool locks. Times come from the caller (a clock seam).
class Rule {
public:
    using Clock = std::chrono::steady_clock;
    // A candidate lapses after this without its second refusal.
    static constexpr std::chrono::minutes candidate_holds{1};
    // One at a time lasts until this many logins in a row worked...
    static constexpr int single_logins = 4;
    // ...and this long after a second crowd or gate refusal within it.
    static constexpr std::chrono::minutes single_holds{10};
    // The pause's steps while refusals follow each other; the last one repeats.
    static constexpr std::array<std::chrono::seconds, 7> pauses{
        std::chrono::seconds{1},  std::chrono::seconds{2},  std::chrono::seconds{4}, std::chrono::seconds{8},
        std::chrono::seconds{15}, std::chrono::seconds{30}, std::chrono::seconds{60}};
    // Logins turned away this long beside open connections, none working since, is said once
    // (Verdict::lasting).
    static constexpr std::chrono::minutes still_after{5};

    // A login that started its connect at `started` and was turned away at `now`, while the pool's
    // limit was `limit`: what it taught, the limit after it (never below 1), the pause and one at a
    // time. The pause applies only with connections open; a refusal that lowered the limit has none.
    // It grows one step per round: a login started before the pause now was set leaves it (and
    // gives what is left of it).
    [[nodiscard]] Verdict refused(const Refusal& refusal, Clock::time_point started, int limit, Clock::time_point now);
    // A login that worked, with `open` logged in now: the candidate goes, the pause ends, one at a
    // time is a login nearer its end, and a try at one more with `from` + 1 open has worked.
    void worked(int open = 0);
    // A try at one more (LIMITS.md 3.4): the pool's limit is `from` + 1 for now. It works once
    // from + 1 are logged in at once (opened); a refusal alone with `from` open sends the limit
    // back to `from` at once, needing no second one (3.3 rule 5); a gate, a crowd, nothing open or
    // fewer than `from` open says nothing of it (fewer: a candidate as any other), and it goes on.
    void probe(int from);
    // The try ends untold (the window's, never one more open: its limit back at `from`).
    void end_probe() { probe_ = Probe::none; }
    // `open` logged in now: a try with one more than it started from open has worked.
    void opened(int open);
    [[nodiscard]] Probe probing() const { return probe_; }
    [[nodiscard]] bool one_at_a_time(Clock::time_point now) const;
    // Whether new logins wait now (only while connections are open: the pool asks with some).
    [[nodiscard]] bool paused(Clock::time_point now) const { return pause_until_ && now < *pause_until_; }
    // The candidate's number, while it holds.
    [[nodiscard]] std::optional<int> candidate(Clock::time_point now) const;

private:
    struct Candidate {
        int open = 0;
        Clock::time_point at;
    };
    std::optional<Candidate> candidate_;
    std::size_t streak_ = 0; // rounds of refusals in a row that didn't lower the limit: the pause's step
    std::optional<Clock::time_point> pause_until_;
    std::optional<Clock::time_point> paused_at_; // when the pause now was set: logins started before are its round
    int single_left_ = 0;                       // logins that must work before one at a time ends
    std::optional<Clock::time_point> single_until_; // a second crowd or gate refusal: one at a time until then
    std::optional<Clock::time_point> crowd_at_;     // the last crowd or gate refusal of a login started after the one before
    Probe probe_ = Probe::none;
    int probe_from_ = 0;
    std::optional<Clock::time_point> refusing_since_; // the first refusal since a login worked (or the limit dropped)
    bool still_said_ = false;                         // Verdict::lasting given for it
};

// One server's connections, shared fairly by the downloads using it. Not thread-safe; the
// owner locks. Users are download ids, oldest first.
class ServerPool {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds stagger{150};

    explicit ServerPool(int budget) : budget_(budget < 1 ? 1 : budget) {}

    [[nodiscard]] int budget() const { return budget_; }
    void set_budget(int budget) { budget_ = budget < 1 ? 1 : budget; }

    // `weight`: the download's bandwidth priority (high 4, normal 2, low 1). `play`: a Play stream's
    // seat (play_stream.hpp). While one waits holding none and the budget is full, one transfer
    // steps aside for it even at its share (should_yield), and nobody else starts ahead of it
    // (may_start): a player's start or far seek gets its bytes in seconds, not when a download's
    // range ends. A flag, not its weight: a High download weighs as much.
    void add_user(int id, int weight = 2, bool play = false);
    void set_weight(int id, int weight);
    void remove_user(int id);
    [[nodiscard]] int users() const { return static_cast<int>(users_.size()); }

    // A user's weighted share of the budget: budget × weight / total weight, rounded down,
    // the remainder going one each to the heaviest users (then the oldest), and at least 1.
    [[nodiscard]] int share(int id) const;
    [[nodiscard]] int active(int id) const;
    [[nodiscard]] int total_active() const;

    // Whether `id` may open another connection now: within the budget (a hard cap, also with more
    // users than connections), at least `stagger` after the previous start on this server, not
    // ahead of a waiting Play stream that has none (should_yield handed it one: no transfer takes
    // it back), nor of a waiting user that has none, and either below its share or borrowing
    // capacity no other download is waiting for (a small file that can only use one connection
    // leaves the rest of its share to the others).
    // `staggered`: kept `stagger` after the previous start (the first seat of a search, a list
    // fetch, a walk or Verify, fetch::Connections::reserve); a download's starts aren't, its
    // ssh::Pool pacing the logins itself.
    [[nodiscard]] bool may_start(int id, Clock::time_point now, bool staggered = true) const;
    // Whether `id` (a user) may take a connection that is free now without anyone handing one
    // back or waiting longer for it: below the budget, and no other user waiting for one.
    [[nodiscard]] bool free_for(int id) const;
    // Whether `id`, holding one already, may take one more at once without waiting its turn (the
    // rest of fetch::Connections::reserve's): below the budget, and no Play stream waiting with none
    // (the seat a transfer just handed over is the stream's).
    [[nodiscard]] bool may_add(int id) const;
    // Whether a Play user (add_user's `play`) waits for a connection while it holds none.
    [[nodiscard]] bool play_waits() const;
    // Downloads waiting for a connection, so borrowed ones are handed back.
    void waiting(int id, int delta);
    // Whether a user waits for a connection now.
    [[nodiscard]] bool waited_for() const;
    // Whether a user other than `id` holds or waits for a connection.
    [[nodiscard]] bool others_present(int id) const;
    // Whether `id` should hand a connection back: it holds more than its share while another
    // download waits below its own, and the free connections don't cover those waiting already
    // (several streams handing one back at once for one waiter would give back more than it needs).
    // Never with nobody waiting: a lone download over a lowered budget keeps its working streams
    // (LIMITS.md 3.1 point 5). Also, for a user that isn't Play holding one or more, even at its
    // share: Play streams wait holding none and the free connections don't cover them (add_user's
    // `play`); the first to ask hands one over, so one steps aside for each such stream.
    [[nodiscard]] bool should_yield(int id) const;
    // When the next start could happen, for waiting (now if nothing is in the way but the share).
    [[nodiscard]] Clock::time_point next_start(Clock::time_point now) const;
    void started(int id, Clock::time_point now);
    void finished(int id);

private:
    struct User {
        int id;
        int active;
        int waiting = 0;
        int weight = 2;
        bool play = false; // a Play stream's seat (add_user)
    };
    [[nodiscard]] const User* find(int id) const;
    [[nodiscard]] bool other_starved(int id) const;
    int budget_;
    std::vector<User> users_;
    std::optional<Clock::time_point> last_start_;
};

} // namespace grab::budget
