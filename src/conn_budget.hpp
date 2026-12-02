#pragma once

// How many SSH/SFTP connections grab may open to one server, and how the downloads running on
// that server share them. A server cannot be asked for its limit, so grab starts from a known
// value (see default_budget), staggers connection starts so logins don't pile up (OpenSSH's
// MaxStartups), and lowers the budget when the server turns connections away in a way that shows
// its limit (Rule, LIMITS.md 3.3).

#include <array>
#include <chrono>
#include <cstddef>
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

// The lower of the ceiling ([server] max_connections when set, else the default) and what grab
// learned (LIMITS.md decision 1): a learned limit only ever lowers.
[[nodiscard]] int effective_budget(std::optional<int> configured, int default_value, std::optional<int> learned);
// A learned limit after a download from its server finished without a refusal: one higher, so a
// drop that wasn't the server's real limit (a network blip, another program using the account for
// a while) wears off; nullopt once it's back at the default, which drops it (review G10).
[[nodiscard]] std::optional<int> raised(int learned, int default_value);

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
    [[nodiscard]] bool alone() const { return others == 0; }
};

// What a refusal teaches, by LIMITS.md 3.3's rules in order.
enum class Lesson {
    gate,         // the server's login gate (its words; an OpenSSH server dropping before its hello): never a cap
    crowd,        // other logins were connecting meanwhile: not a cap by itself
    nothing_open, // none of the program's connections were open: the server is full of others' (G10)
    candidate,    // alone with some open: a cap at that number if the next refusal confirms it
    confirmed,    // the second: the limit drops to the number the first had open
};

struct Verdict {
    Lesson lesson = Lesson::nothing_open;
    int limit = 1;                      // the limit after it
    bool lowered = false;               // confirmed below the limit before: `limit` is what was learned
    std::chrono::milliseconds pause{0}; // the pool's new logins wait this long (0: none)
    bool one_at_a_time = false;         // the pool logs in one at a time now
};

// Whether `said` holds an OpenSSH login gate's words: "Not allowed at this time" (MaxStartups or the
// per-address penalties, 9.8 on) or "Exceeded MaxStartups" (8.2 to 9.7).
[[nodiscard]] bool gate_words(std::string_view said);
// Whether a server's hello names OpenSSH ("SSH-2.0-OpenSSH_10.6p1 Debian-5").
[[nodiscard]] bool openssh(std::string_view hello);
// What a refusal did, for -v, stderr and the log (LIMITS.md 3.10), `server` named: "Box turned away a
// connection with 4 open, twice: using 4 from now on".
[[nodiscard]] std::string told(std::string_view server, const Refusal& refusal, const Verdict& verdict);
// The evidence in a few words, for the log: "4 open · alone · the server · before its hello".
[[nodiscard]] std::string evidence(const Refusal& refusal);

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

    // A login that started its connect at `started` and was turned away at `now`, while the pool's
    // limit was `limit`: what it taught, the limit after it (never below 1), the pause and one at a
    // time. The pause applies only with connections open; a refusal that lowered the limit has none.
    // It grows one step per round: a login started before the pause now was set leaves it (and
    // gives what is left of it).
    [[nodiscard]] Verdict refused(const Refusal& refusal, Clock::time_point started, int limit, Clock::time_point now);
    // A login that worked: the candidate goes, the pause ends, and one at a time is a login nearer
    // its end.
    void worked();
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

    // `weight`: the download's bandwidth priority (high 4, normal 2, low 1).
    void add_user(int id, int weight = 2);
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
    // ahead of a waiting user that has none, and either below its share or borrowing capacity no
    // other download is waiting for (a small file that can only use one connection leaves the
    // rest of its share to the others).
    // `staggered`: kept `stagger` after the previous start (the first seat of a search, a list
    // fetch, a walk or Verify, fetch::Connections::reserve); a download's starts aren't, its
    // ssh::Pool pacing the logins itself.
    [[nodiscard]] bool may_start(int id, Clock::time_point now, bool staggered = true) const;
    // Whether `id` (a user) may take a connection that is free now without anyone handing one
    // back or waiting longer for it: below the budget, and no other user waiting for one.
    [[nodiscard]] bool free_for(int id) const;
    // Downloads waiting for a connection, so borrowed ones are handed back.
    void waiting(int id, int delta);
    // Whether a user other than `id` holds or waits for a connection.
    [[nodiscard]] bool others_present(int id) const;
    // Whether `id` should hand a connection back: it holds more than its share while another
    // download waits below its own, and the free connections don't cover those waiting already
    // (several streams handing one back at once for one waiter would give back more than it needs).
    // Never with nobody waiting: a lone download over a lowered budget keeps its working streams
    // (LIMITS.md 3.1 point 5).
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
    };
    [[nodiscard]] const User* find(int id) const;
    [[nodiscard]] bool other_starved(int id) const;
    int budget_;
    std::vector<User> users_;
    std::optional<Clock::time_point> last_start_;
};

} // namespace grab::budget
