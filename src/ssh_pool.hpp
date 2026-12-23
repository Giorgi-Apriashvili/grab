#pragma once

// A server's SSH connections, kept open between uses: a download's thread borrows one (a Lease),
// reads through it and gives it back for the next. A login costs about 1 s on Main and 1-3.5 s
// on a Storage Box, which rclone paid for every byte range; here it is paid once per connection.
//
// At most `limit` connections are open (idle ones count: Storage Boxes count them against the
// account), at most `logins_at_once` log in at the same time (OpenSSH's MaxStartups; Main drops
// connections above 5 and runs fail2ban), a login the server turned away is tried again after a
// pause, and a connection idle for a minute is closed.
//
// A login turned away is weighed where it happens (LIMITS.md 3.3): how many of the pool's
// connections were open, whether it was alone, who turned it away, the server's hello and words. The
// pool's budget::Rule says what that teaches: a limit confirmed by a second refusal lowers the
// pool's own at once; a crowd or a login gate makes it log in one at a time; a refusal that taught
// nothing holds its new logins back a while (1, 2, 4 ... 60 s) while connections are open. Each
// refusal is reported once, to the pool's hook (set by its owner: Pools::on_refusal).
//
// libssh2 sessions aren't thread-safe; a Lease gives one thread a session until it's returned.

#include "conn_budget.hpp"
#include "sftp.hpp"
#include "ssh.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace grab::limit_mark {
class Marks;
} // namespace grab::limit_mark

namespace grab::ssh {

// Pauses before each new try of a login the server turned away (budget::Failure::refused), for
// one call of Pool::acquire; nullopt: the pool's own (Options::retry_refused).
using Retry = std::optional<std::span<const std::chrono::milliseconds>>;
// Those of a caller a person waits on are interactive_retry (ssh.hpp). Downloads take none: fetch backs
// off across all its streams and learns the server's limit (conn_budget).

// One pooled login and what borrowers use of it.
class Session {
public:
    virtual ~Session() = default;
    // Its SFTP session, started on the first call (open_session). Throws sftp::Broken when it can't
    // start, as when the link breaks later: a borrower drops the lease and, if it was reused, may
    // try another.
    [[nodiscard]] virtual sftp::Client& sftp() = 0;
    // Runs a command (find, md5sum) on this login: Connection::exec, or canned output in tests.
    // Where there is none, the server refuses it.
    [[nodiscard]] virtual std::expected<ExecResult, ExecError> exec(std::string_view command,
                                                                    const ExecOptions& options);
    // The login itself; nullptr where there is none (tests).
    [[nodiscard]] virtual Connection* connection() { return nullptr; }
    // Connection::keepalive, for a borrower keeping it idle (Play through a pause); true where
    // there is no login. false: the link failed, drop the lease as broken.
    virtual bool keepalive() { return connection() == nullptr || connection()->keepalive(); }
    // Whether the next borrower may have it: no SFTP reply still on its way, which would reach
    // a request the next one never made, no command cut short on it (Connection::dropped), and
    // no SFTP that failed to start.
    [[nodiscard]] virtual bool reusable() { return true; }
    // Why its SFTP couldn't start though the login worked (the server has none for the account), in words with
    // their hint: a pool keeps it for Pool::trouble, as a failed login's.
    [[nodiscard]] virtual std::optional<Problem> trouble() { return std::nullopt; }
    // The server's hello (Connection::hello); empty where there is none.
    [[nodiscard]] virtual std::string hello() { return connection() == nullptr ? std::string() : connection()->hello(); }
};

// A login turned away, as a pool reports it (LIMITS.md 3.3): what was known where it happened, what
// that taught the pool's rule, and the error's words.
struct Report {
    budget::Refusal refusal;
    budget::Verdict verdict;
    std::string what;
    // Another grab program, or another server of this one at its address, was connected to the
    // server as it came (Pool::others_connected): a limit it taught isn't remembered then (LIMITS.md
    // decision 5), and the pool's log line says so.
    bool others = false;
};

// The fields of a pool's "connections" line in grab.log for a refusal it reported (Pools::get): the
// server, "turned away: learned" (or gate, crowd, ...), what it did (budget::told; "not remembered"
// for a limit learned while others were connected there), the evidence and the error's words.
[[nodiscard]] std::vector<std::string> refusal_logged(std::string_view server, const Report& r);

// Logs in to `target`; SFTP starts when the session's sftp() is first called, so a login used only
// for commands (find) never pays for it. Throws Error.
[[nodiscard]] std::unique_ptr<Session> open_session(const Target& target);
// The same, with the login written to grab's log (log.hpp) as `server`'s: user@host:port, the
// route (directly, or through which proxy: never its password), what it agreed to and its time,
// or why it failed and the failure's kind. The pools of both programs log in through this one, so a login
// refused on one path of the program isn't made on another (Watch::once), and nothing is logged of it.
// `watch`: whoever waits for it. `logged`: the name in the log where the words don't say one, as a login test
// of a form's details, whose server isn't saved so (server_ops::try_login); empty: `server`.
[[nodiscard]] std::unique_ptr<Session> open_session(const Target& target, std::string_view server,
                                                    const Watch& watch = {}, std::string_view logged = {});

// What a server answered grab's find check (ssh_find.hpp): whether its GNU find works as grab
// needs it, and what it said, in a few words for -v and errors.
struct FindCheck {
    bool works = false;
    std::string answer;
    bool lasting = true;      // false: no answer in time, which may pass (Pool::find_check asks again)
    std::int64_t checked = 0; // when the server gave it (Unix seconds); 0: not known
    bool saved = false;       // kept by an earlier run (FindMemory, ssh_find.hpp), not asked in this one
    bool operator==(const FindCheck&) const = default;
};

// How long an answer that is lasting holds, in a pool and saved across runs: a server's find
// rarely comes or goes, and a "find works" gone stale is caught when find fails
// (engine::grab_find).
inline constexpr std::chrono::hours find_check_trust{24 * 7};
// How long an answer that isn't lasting holds in a pool, and how long any answer counts as just
// asked: find failing on one this fresh isn't worth asking again (engine::grab_find).
inline constexpr std::chrono::minutes find_check_fresh{5};

// The check's answers kept across runs (limits.json, engine::find_memory), so a command doesn't
// ask a server again each run: `load` gives the one saved for the server while it holds
// (find_check_trust; FindCheck::saved and `checked` set), `save` keeps a new lasting one or,
// with nullopt, drops the saved one. Either may be empty.
struct FindMemory {
    std::function<std::optional<FindCheck>()> load;
    std::function<void(const std::optional<FindCheck>&)> save;
};

// How a search or list goes on engine = grab (choose_lookup, ssh_find.hpp).
struct Lookup {
    bool find = false;        // find; else the walk
    std::string answer;       // what the check found, for -v; empty when it wasn't asked
    std::int64_t checked = 0; // when the server gave the answer (Unix seconds); 0: not known
    bool saved = false;       // the answer an earlier run kept
    bool asked = false;       // the check ran for this lookup (else its answer was known before)
    std::string redone = {};  // why it was asked again (find failing on the answer known before)
};

// Why grab's verification has no server sum for a file (ssh_hash.hpp). None of them says the file
// differs: a check that can't run keeps the copy.
enum class HashFailure {
    no_checksums, // the server can't compute them: no md5sum, a Windows shell, an SFTP-only account, a banner
    unsupported,  // grab can't ask for this one: rclone.conf's keys, a name the server's shell can't be given
    login,        // no login to the server
    refused,      // the server refused the command, also on a login with nothing else open
    deadline,     // the server took too long
    stopped,      // the stop token
    lost,         // the connection broke, or md5sum ended in a way that says nothing (a signal, too much output)
    unpaired,     // md5sum ran, but no record named the file: missing or unreadable there, or a record grab can't read
};

// What a server answered grab's hash check (ssh_hash.hpp): whether its md5sum works as grab needs
// it, and the folder its paths start from.
struct HashCheck {
    bool works = false;
    bool z = false;     // with -z: each record ends in a NUL and names the file exactly as it was given
    std::string home;   // the login folder (SFTP REALPATH of "."), raw bytes: files go to md5sum absolute from it
    std::string answer; // what it said, in a few words, for -v and "not verified"
    HashFailure failure = HashFailure::no_checksums; // why not, when it doesn't work
    // false: it may pass (no answer in time, a lost connection, a login that failed for now), so it
    // holds only find_check_fresh; else for the pool's life. A refusal (a channel refused even on
    // a new login) is never lasting.
    bool lasting = true;
    bool operator==(const HashCheck&) const = default;
};

class Pool {
public:
    using Clock = std::chrono::steady_clock;
    using Connect = std::function<std::unique_ptr<Session>()>; // throws Error
    // The same, given the stop of the caller it logs in for when that one may cut it short (acquire_new's
    // Test; else one that never stops): Watch::stop.
    using StoppableConnect = std::function<std::unique_ptr<Session>(const std::stop_token& stop)>;

    struct Options {
        int limit = 4;
        int logins_at_once = 4;
        // One logs in at a time unless one of its logins worked in the last `login_proof`
        // (ADD-SERVER.md 5.9): a wrong password, or one changed on the server while the window has
        // been open for hours, costs one failed login, not one per caller. A login refused (what the
        // pool remembers, Remembered) ends that proof at once, older connections open or not. The
        // program's pools do (Pools::download_options); without it logins go at once, always.
        bool one_until_worked = false;
        std::chrono::milliseconds login_proof{60'000};
        std::chrono::milliseconds idle_close{60'000};
        // The most recently used idle connection stays this long instead, when that is longer: a
        // Browse click a minute later needs no new login.
        std::chrono::milliseconds keep_newest{0};
        // Pauses before each new try of a login the server turned away (budget::Failure::refused).
        std::vector<std::chrono::milliseconds> retry_refused{std::chrono::milliseconds{500}, std::chrono::seconds{1},
                                                             std::chrono::seconds{2}, std::chrono::seconds{4},
                                                             std::chrono::seconds{8}};
        bool idle_timer = true; // the pool's own thread closes idle connections (tests call close_idle)
        // How long find_check keeps an answer that isn't lasting, and one that is. hash_check keeps
        // one that isn't lasting as long, one that is for the pool's life.
        std::chrono::milliseconds find_check_expiry{ssh::find_check_fresh};
        std::chrono::milliseconds find_check_trust{ssh::find_check_trust};
        int hashes_at_once = 1; // hash commands on this server at once (hash_turn)
        // How long acquire_remembered keeps a login failure that may pass by itself (no answer in
        // time, the server turned it away after the retries).
        std::chrono::milliseconds login_failure_holds{30'000};
        // The rule's clock (its candidate's minute, the pause, one at a time's 10 minutes), and
        // login_proof's; empty: Clock::now. Tests pass their own.
        std::function<Clock::time_point()> clock;
        // Called as a login starts, outside the lock, before its first try (a test seam: a login
        // held there has passed acquire's look at the limit); empty: none.
        std::function<void()> before_login;
    };
    // Told of each login turned away (Report), once, from the thread that logged in, outside the
    // pool's lock.
    using OnRefusal = std::function<void(const Report&)>;
    // Told when the pool's connections go from none to some (true: logging in, in use or idle) and
    // back to none (false), in that order, outside the pool's lock: the two programs' mark
    // (limit_mark.hpp).
    using OnBusy = std::function<void(bool)>;
    // Whether another grab program, or another server of this one at the server's address, is
    // connected there now (the two programs' mark, limit_mark::Marks::others). Asked outside the
    // pool's lock.
    using Others = std::function<bool()>;

    Pool(Connect connect, Options options);
    Pool(StoppableConnect connect, Options options);
    // Every Lease must be gone first.
    ~Pool();
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    class Lease {
    public:
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        ~Lease();
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Session& operator*() const { return *session_; }
        Session* operator->() const { return session_.get(); }
        // The session broke (sftp::Broken, a lost connection): it's closed instead of reused.
        void broken() { broken_ = true; }
        // It sat idle in the pool: the server may have closed it meanwhile (ClientAliveInterval, a
        // NAT timeout), so a read-only call that finds it broken is worth one more try.
        [[nodiscard]] bool reused() const { return reused_; }
        // Gives it back now.
        void release();

    private:
        friend class Pool;
        Lease(Pool* pool, std::unique_ptr<Session> session, bool reused)
            : pool_(pool), session_(std::move(session)), reused_(reused) {}
        Pool* pool_ = nullptr;
        std::unique_ptr<Session> session_;
        bool broken_ = false;
        bool reused_ = false;
    };

    // A login the pool remembers for every caller (ADD-SERVER.md 5.9): one the server refused (the
    // password, a key, the agent's keys, too many tries: what it may count toward a ban; or no way in
    // that grab has), a changed host key or one grab can't check (ssh::held), and when that was, for
    // the words that say so. While it is kept no login is made: every acquire throws it at once
    // (Error::remembered), an idle connection is still handed out. A Test that logs in (acquire_new's
    // `past_refusal`), a click that asks for one more (try_again), Trust or a save
    // (forget_login_failure) ends it, as does any login of the pool that works; another login is
    // another pool (Pools::get), which starts without one. A failure on this PC (the agent, a key
    // file, a passphrase) is never kept: the next acquire logs in.
    struct Remembered {
        Error error;
        std::chrono::system_clock::time_point at;
    };
    [[nodiscard]] std::optional<Remembered> remembered() const;
    // `kept`: the refusal this very login met outside the pool, in the login test before a Save anyway
    // (ADD-SERVER.md 5.5). Remembered as one of the pool's own: no login is made until someone acts.
    void remember(Remembered kept);
    // Why the last login couldn't be made, when `error` says so in its words: its hint and details, for
    // the window's searches and folders. nullopt: `error` is about something else.
    [[nodiscard]] std::optional<Problem> trouble(std::string_view error) const;
    // What the command prints under `error` ("hint: ..."), when that says why its last login couldn't be
    // made (ssh::Problem's `what` and `hint`): each hint once until a login works, however many picks
    // fail the same way. "": none.
    [[nodiscard]] std::string take_hint(std::string_view error);

    // A session: an idle one, else a new login once there is room under the limit and among the
    // logins at once, else waiting for one to come back. nullopt once `stop` is requested. Throws
    // Error: a fatal one at once, a refusal after the retries (`retry_refused`, else the pool's),
    // the login remembered as refused (Remembered) without one. With Options::one_until_worked, one
    // login at a time unless one of the pool's worked in the last minute; the callers that waited
    // behind one that failed take its outcome.
    // A refusal through a proxy (Error::proxied) is one only beside a working connection: another
    // of the pool's open (in use or idle), or another login under way that works (it waits for
    // those); with none it is its proxied kind at once (PROXIES.md 3.4).
    // `logins_at_once`: this caller's own cap on the pool's logins in progress (Play's burst on a
    // Storage Box, which accepted 8 at once); 0: Options::logins_at_once. Other callers keep theirs,
    // and all are 1 while the rule has the pool log in one at a time.
    // "Not now" (Error::not_now, a refusal that made no login): a caller that needs a new login
    // while the pool holds its logins back after a refusal (connections being open), or that waited
    // for room when the limit dropped below what is open, once its `retry_refused` pauses ran out
    // (at once for a download, which gives its seat back and asks again).
    // `seated`: drops() as the caller read it before it took its seat (fetch::Connections). A drop
    // since then counts as one it waited through: its seat may have been given while the owner's
    // budget was still above the limit the pool just learned, and it isn't held waiting for room
    // above that limit; "not now" instead. Without one, drops count from the call on.
    [[nodiscard]] std::optional<Lease> acquire(std::stop_token stop = {}, Retry retry_refused = std::nullopt,
                                               int logins_at_once = 0,
                                               std::optional<std::uint64_t> seated = std::nullopt);
    // A new login, never an idle connection, for a command the server refused beside the SFTP
    // session of a reused one (MaxSessions 1), or a server's Test: nothing else runs on it. When the
    // pool is full, its oldest idle connection is closed to make room (idle ones count toward the
    // limit); else as acquire. `past_refusal`: a Test the person asked for (5.9), which logs in past
    // a refusal the pool remembers (Remembered): one that works ends it, another refusal is kept
    // with its new time. Its `stop` also cuts the connection it is making (Watch::stop): nothing is
    // learned or remembered of that one, and callers waiting behind it log in themselves. Any other
    // caller's goes on, as the pool keeps it for the next.
    [[nodiscard]] std::optional<Lease> acquire_new(std::stop_token stop = {}, Retry retry_refused = std::nullopt,
                                                   bool past_refusal = false);
    // As acquire, for the window's previews and Play (ssh_read.hpp), which must not log in again
    // and again where logins fail: flipping through 10 images would make 20-30 failed logins in
    // seconds, a fail2ban ban on Main that stops rclone and the downloads too. A login that failed
    // is thrown again without logging in: one the pool remembers for every caller (Remembered)
    // until forget_login_failure; here also another that can't pass by itself (Failure::fatal: a
    // host key not trusted) until then, and one that may (no answer in time, turned away after the
    // retries) for Options::login_failure_holds. A failure on this PC (the agent, a key file) is
    // never kept. An idle connection is still handed out, and any caller's login that works
    // (downloads, Browse) clears it. Until a login worked, these log in one at a time, the others
    // waiting for its outcome. `logins_at_once` as acquire's.
    [[nodiscard]] std::optional<Lease> acquire_remembered(std::stop_token stop = {},
                                                          Retry retry_refused = std::nullopt, int logins_at_once = 0);
    // Every acquire logs in again: a Test that worked, Trust, a server saved.
    void forget_login_failure();
    // A click that asks for one more login (a Retry in the queue, Browse's refresh): the refusal
    // remembered goes, and the next login, made alone, decides for every caller the click covers
    // (20 rows, F5's listing and its account check). One under way already decides for them too: its
    // refusal is still kept, where after forget_login_failure it isn't. A hash check that failed by
    // a refused login goes too: Verify asks again. Once per click; no automatic
    // path calls it.
    void try_again();
    // The pool's hook (any thread); empty: none.
    void on_refusal(OnRefusal hook);
    // The pool's other hook, set before its first login (Pools::get); empty: none.
    void on_busy(OnBusy hook);
    // Who else is connected to the server (Pools::get sets it; empty: nobody, as without a mark): a
    // report says so (Report::others), and a refusal through a proxy with nothing of this pool's
    // open (PROXIES.md 3.4) fails saying another grab holds connections there, which may be what
    // the proxy or the server is full of.
    void others_connected(Others check);
    // The limit's drops by the rule whose report the pool's hook has returned from, so its owner's
    // seats follow them already (fetch::Connections::refused): acquire's `seated`.
    [[nodiscard]] std::uint64_t drops() const;

    // A turn to run a hash command (ssh_hash.hpp), held while it runs: at most
    // Options::hashes_at_once of them at once on this server, however many verifications share the
    // pool. nullopt once `stop` is requested.
    class Turn {
    public:
        Turn(Turn&& other) noexcept : pool_(std::exchange(other.pool_, nullptr)) {}
        Turn& operator=(Turn&& other) noexcept;
        ~Turn() { release(); }
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;

    private:
        friend class Pool;
        explicit Turn(Pool* pool) : pool_(pool) {}
        void release();
        Pool* pool_ = nullptr;
    };
    [[nodiscard]] std::optional<Turn> hash_turn(std::stop_token stop = {});
    [[nodiscard]] int hashes_at_once() const;

    // Lowering it closes idle connections over it; borrowed ones close when they come back. A
    // limit the rule confirmed lowers it the same way, by itself.
    void set_limit(int limit);
    [[nodiscard]] int limit() const;
    // A try at one more (LIMITS.md 3.4) on a pool whose limit is `from` + 1 now: it has worked once
    // from + 1 are logged in at once, and a refusal alone with `from` open sends the limit back to
    // `from` at once (budget::Rule::probe). probing() says how it stands.
    void probe(int from);
    // The try ends untold (the window's, unused: its limit back at `from`): probing() says none.
    void end_probe();
    [[nodiscard]] budget::Probe probing() const;
    // What the pool saw, for full use (LIMITS.md 3.4): logins turned away (each reported refusal),
    // and how often a connection was handed out with every one of its limit logged in. Compared
    // with the same taken earlier, it says whether the server took the whole limit meanwhile, and
    // without a refusal.
    struct Usage {
        std::uint64_t refusals = 0;
        std::uint64_t full = 0;
        // Whether the pool reached its whole limit since `before` (its usage then) with no refusal.
        [[nodiscard]] bool full_since(const Usage& before) const { return refusals == before.refusals && full > before.full; }
        bool operator==(const Usage&) const = default;
    };
    [[nodiscard]] Usage usage() const;
    // Connections logged in: borrowed or idle (what a refusal's `open` counts).
    [[nodiscard]] int logged_in() const;
    // The rule's clock now (Options::clock, else Clock::now): the callers' long waits on refusals
    // (fetch::refused_too_long) go by it too.
    [[nodiscard]] Clock::time_point time() const { return now(); }
    // Connections open: idle, borrowed and logging in.
    [[nodiscard]] int open() const;
    [[nodiscard]] int idle() const;
    // Callers of acquire and acquire_new waiting for room for a login or a connection back.
    [[nodiscard]] int waiting() const;
    // Closes connections idle longer than idle_close at `now` (the most recently used one: longer
    // than keep_newest, when that is longer).
    void close_idle(Clock::time_point now);
    // Closes idle connections but the `keep` most recently used, however long they sat: for an
    // engine = rclone server, whose rclone can't see them, once the seats that counted them went
    // back (the window's viewer).
    void trim_idle(int keep);
    // Closes idle connections until one more, made outside the pool on a seat of its server's (an Edit's login
    // test, ADD-SERVER.md 5.5), stays within the limit beside those in use and logging in.
    void leave_room();

    // The find check of this pool's server, asked once: `check` runs on the first call (one at a
    // time: a second caller waits for the first one's answer, or until its `stop`, then nullopt)
    // and its answer is kept for find_check_trust, counted from its `checked` when it has one (an
    // answer an earlier run saved), so a program asks each server once; one that isn't lasting
    // only for find_check_expiry. nullopt (stopped) isn't kept; an Error `check` throws goes to
    // the caller and isn't kept either, and a caller waiting runs its own check.
    [[nodiscard]] std::optional<FindCheck> find_check(std::stop_token stop,
                                                      const std::function<std::optional<FindCheck>()>& check);
    // Drops the answer kept, so the next find_check asks again: find failed where it said find
    // works (a saved answer gone stale, ssh::recheck_lookup).
    void forget_find_check();

    // The hash check of this pool's server (ssh::hash_check), asked as find_check is: once, a second
    // caller waiting for the first one's answer. An answer that is lasting holds for the pool's life
    // (it isn't saved across runs), one that isn't for find_check_expiry. A refusal is one that isn't
    // lasting: the check already asked again on a new login with nothing else open (a server that
    // allows one channel per login refuses a command beside a busy SFTP session), so asking for
    // every verification would only cost a login each time.
    [[nodiscard]] std::optional<HashCheck> hash_check(std::stop_token stop,
                                                      const std::function<std::optional<HashCheck>()>& check);
    // Keeps `answer` in place of the check's (a login that failed after it: later verifications get
    // its answer instead of trying again), or drops it (nullopt).
    void set_hash_check(std::optional<HashCheck> answer);

private:
    struct Idle {
        std::unique_ptr<Session> session;
        Clock::time_point since;
    };
    // A question about the server the pool asks once (find_check, hash_check).
    template <class Check>
    struct Asked {
        bool asking = false; // a caller is asking; the others wait for its answer
        std::optional<Check> answer;
        Clock::time_point since; // when the answer was given
    };
    template <class Check>
    [[nodiscard]] std::optional<Check> ask(Asked<Check>& asked, const std::stop_token& stop,
                                           const std::function<std::optional<Check>()>& check);
    // How long an answer holds, from when it was given.
    [[nodiscard]] Clock::duration holds(const FindCheck& check) const;
    [[nodiscard]] Clock::duration holds(const HashCheck& check) const;
    // A new login under the lock, which it gives up while logging in. None made, with `over` set,
    // when the limit dropped below what is open while it waited its turn (one at a time, or between
    // its tries): its caller looks again, for an idle connection or "not now". `cut`: `stop` ends the
    // connection being made too, not only the waits around it.
    [[nodiscard]] std::optional<Lease> log_in(std::unique_lock<std::mutex>& lock, const std::stop_token& stop,
                                              std::span<const std::chrono::milliseconds> pauses, bool& over,
                                              bool cut = false);
    void give_back(std::unique_ptr<Session> session, bool broken);
    // Tells on_busy's hook when the pool went from no connections to some, or back, since it last
    // did. Takes the lock; never called under it.
    void announce();
    [[nodiscard]] int open_locked() const { return leased_ + logging_in_ + static_cast<int>(idle_.size()); }
    // Logged in: in use or idle (the rule's `open`).
    [[nodiscard]] int logged_in_locked() const { return leased_ + static_cast<int>(idle_.size()); }
    // A connection handed out (leased_ counted already): full use's count when the whole limit is
    // logged in. Under the lock.
    void handed_out_locked() {
        if (logged_in_locked() >= options_.limit) ++usage_.full;
    }
    [[nodiscard]] Clock::time_point now() const { return options_.clock ? options_.clock() : Clock::now(); }
    // Nothing says the login works: with one_until_worked, none of the pool's worked in the last
    // login_proof, or one was refused since. Logins go one at a time then. Under the lock.
    [[nodiscard]] bool unproven() const {
        return options_.one_until_worked && !(worked_at_ && now() - *worked_at_ < options_.login_proof);
    }
    // A caller's logins at once now: 1 while the login is unproven, and while the rule has the pool
    // log in one at a time. Under the lock.
    [[nodiscard]] int at_once(int caller) const {
        return unproven() || rule_.one_at_a_time(now()) ? 1 : caller;
    }
    // The login remembered as refused, to throw (Remembered).
    [[nodiscard]] static Error remembered_error(const Remembered& kept);
    // The failed lone login a caller waited behind (`waited`: lone_failures_ when it began waiting),
    // while none of the pool's has worked since: it takes that outcome. Under the lock.
    [[nodiscard]] const Error* lone_failed(std::optional<std::uint64_t> waited) const;
    // Why a caller that needs a new login is told "not now", if it is (acquire): the pool holds its
    // logins back after a refusal while connections are open, or its limit dropped below what is
    // open since the caller started waiting (`drops`: drops_ then, or what drops() said before it
    // took its seat). Under the lock.
    [[nodiscard]] std::optional<std::string> held_back(std::uint64_t drops) const;
    // One connect of a login, for the rule's `alone`: when it started, and the other connects under
    // way at any time during it (`others`, counted as it ends).
    struct Try {
        Clock::time_point started;
        int others = 0;
        std::uint64_t mark = 0; // connects_ when it started
        bool held = false;      // not made: the pool holds its logins back (a try `again` only)
        bool over = false;      // not made: the limit dropped below what is open while it waited (held too)
    };
    // Starts one (one at a time: once no other connect is under way); not for a try `again` while
    // the pool holds its logins back (`held`), nor for any try once the limit dropped below what is
    // open (`over`: the login itself counted); nullopt once `stop` is requested first. Takes the lock.
    [[nodiscard]] std::optional<Try> begin_try(const std::stop_token& stop, bool again);
    void end_try(Try& t); // takes the lock
    // A login turned away: the evidence and the rule's verdict (a confirmed limit lowers the pool's
    // own at once), reported to the hook. Takes the lock. With `end`, the try ends under the same
    // lock (as end_try): no login waiting its turn starts in between, above a limit it lowers.
    void report(const Error& e, Try& t, bool end);
    // Whether a refusal through a proxy came beside a working connection, which makes it a cap
    // (log_in): another of the pool's connections open now (in use or idle), else one of the
    // logins under way beside it that works; waits for those (until `stop`), and with none of
    // them working it is the proxy's answer alone. Takes the lock.
    [[nodiscard]] bool beside_working(const std::stop_token& stop);
    // others_connected's answer now (false without one). Takes the lock to copy it; asks outside it.
    [[nodiscard]] bool others_there();

    StoppableConnect connect_;
    Options options_;
    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<Idle> idle_; // most recently used at the back
    int leased_ = 0;
    int logging_in_ = 0;
    int logins_worked_ = 0; // logins that worked, ever: beside_working's sign that one did
    // When the last login worked, unless one was refused since (unproven); a login under way since
    // before a refusal (refusals_met_ then) proves nothing when it works after it.
    std::optional<Clock::time_point> worked_at_;
    std::uint64_t refusals_met_ = 0;
    int deciding_ = 0;      // logins turned away through a proxy waiting in beside_working
    int hashing_ = 0; // hash turns out
    // What refusals taught (LIMITS.md 3.3), the connects under way and started (Try), the limit's
    // drops by the rule, and the server's hello as its last login that worked said it.
    budget::Rule rule_;
    int connecting_ = 0;
    std::uint64_t connects_ = 0;
    std::uint64_t drops_ = 0;
    std::uint64_t told_drops_ = 0; // drops whose report the hook has returned from (drops())
    Usage usage_;
    std::string hello_;
    OnRefusal on_refusal_;
    OnBusy on_busy_;
    Others others_;
    std::mutex announce_mutex_; // on_busy's calls one at a time, in order
    bool busy_said_ = false;    // what on_busy was last told
    Asked<FindCheck> find_asked_;
    Asked<HashCheck> hash_asked_;
    // Every acquire's: the login remembered as refused (Remembered); how many times one was kept
    // (acquire_new's `past_refusal` passes only the one it saw on entry); forget_login_failure's
    // count (a login begun before Trust or a save keeps no refusal after it).
    std::optional<Remembered> refused_;
    std::uint64_t refusals_kept_ = 0;
    std::uint64_t forgets_ = 0;
    // A login made alone (unproven) that failed and isn't held: the callers that waited behind it
    // take it instead of each dialing in turn (a server that doesn't answer, a failure on this PC);
    // how many there were. Callers that come after it log in.
    std::optional<Error> lone_failure_;
    std::uint64_t lone_failures_ = 0;
    // Why the last login failed, until one works, or what one that worked couldn't do (Session::trouble),
    // which the next login that works doesn't put right (take_hint).
    std::optional<Problem> trouble_;
    std::string hint_given_;
    int waiting_ = 0; // waiting()
    // acquire_remembered's: the login that failed, whether one of its logins worked since, and
    // whether one is logging in while none has.
    struct LoginFailure {
        Error error;
        Clock::time_point since;
    };
    std::optional<LoginFailure> login_failure_;
    bool login_works_ = false;
    bool login_trying_ = false;
    std::jthread timer_;
};

// Hash commands at once on a server (Pool::Options::hashes_at_once), as phase 5 measured them:
// 2 on a Storage Box (*.your-storagebox.de; 475 MiB/s with one, 900 with two, 953 with four),
// 1 elsewhere (Main's disks: 198 MiB/s with one, 167 with two, 158 with four).
[[nodiscard]] int hashes_at_once_for(std::string_view host);

// The pools of the servers on grab's engine, one per server, made on first use, for a program
// (the window, a command) to share among its downloads. A server whose login changed (a password
// edited in Settings, another proxy) gets a new pool; downloads on the old one keep it until they
// end.
// Thread-safe.
class Pools {
public:
    // How the program's users share their pools: refusals are left to the caller (fetch backs off
    // across all its streams; Browse, searches and lists pass interactive_retry) while the pool's
    // rule learns the server's limit; idle connections close after 15 s, as rclone's own folder
    // copies and listings still open theirs beside them (phase 2), but the most recently used one
    // stays for 60 s, so a Browse click or a search a minute later doesn't pay a login (phase 4).
    // Logins go one at a time unless one worked in the last minute (ADD-SERVER.md 5.9).
    [[nodiscard]] static Pool::Options download_options(int limit);

    // A login turned away at the pool of `server` (Pool::OnRefusal).
    using OnRefusal = std::function<void(const std::string& server, const Report& report)>;
    // The program's hook for every pool here, made before or after (any thread); returns the one it
    // replaces. Each pool also writes every refusal to grab's log ("connections": what it taught,
    // the evidence and the error), and once the line that logins have been turned away beside
    // working connections for 5 minutes (budget::Verdict::lasting).
    OnRefusal on_refusal(OnRefusal hook);
    // on_refusal for as long as it lives (a command's run, whose connections the hook uses); then
    // the hook before is back.
    class Hooked {
    public:
        Hooked(Pools& pools, OnRefusal hook) : pools_(pools), before_(pools.on_refusal(std::move(hook))) {}
        ~Hooked() { pools_.on_refusal(std::move(before_)); }
        Hooked(const Hooked&) = delete;
        Hooked& operator=(const Hooked&) = delete;

    private:
        Pools& pools_;
        OnRefusal before_;
    };

    // The two programs' marks (LIMITS.md 3.8): each pool made here holds its server's address there
    // while it has connections (Pool::on_busy). Set before the first get; null: none.
    void mark(std::shared_ptr<limit_mark::Marks> marks);
    [[nodiscard]] std::shared_ptr<limit_mark::Marks> marks();

    // `limit`: the server's connection budget now.
    [[nodiscard]] std::shared_ptr<Pool> get(const std::string& server, const Target& target, int limit);
    // Whether get would hand out the pool it has for the server (one for this very target).
    [[nodiscard]] bool has(const std::string& server, const Target& target);
    // The server's pool now, whatever its target; null: none yet.
    [[nodiscard]] std::shared_ptr<Pool> current(const std::string& server);
    // The usage of the server's pool now (Pool::usage; none yet: nothing seen).
    [[nodiscard]] Pool::Usage usage(const std::string& server);
    // The server's pool (if any) drops its find check's answer, so its next search loads the one
    // saved since (the window's server Test asked again) instead of keeping the old one for a week.
    void forget_find_check(const std::string& server);
    // The server's pool (if any) drops its hash check's answer, so its next verification asks
    // again: a login that failed for good (a host key not trusted yet, an agent without the key)
    // may work after Trust or a server Test.
    void forget_hash_check(const std::string& server);
    // The server's pool (if any) forgets the login it remembers as refused (Pool::Remembered) and the
    // one previews and Play keep (Pool::acquire_remembered): after a Test that logged in, Trust, or
    // the server saved.
    void forget_login_failure(const std::string& server);
    // A server saved although its login test was refused (Save anyway, ADD-SERVER.md 5.5): `kept`, in the pool of
    // `server` for the login `target` it was saved with, and for a login of it as a jump host, so that nothing of
    // the program makes that login again until someone acts. After the save, and all that a save has forgotten.
    void remember(const std::string& server, const Target& target, int limit, const Pool::Remembered& kept);
    // A click that asks for one more login to the server (Pool::try_again): its pool's remembered
    // refusal goes, and its jump host's kept one, wherever the program keeps it: the jump host's own pool, its
    // logins for other servers (jump::forget_failure).
    void try_again(const std::string& server);
    // The servers whose logins stopped at the host key of host:port, one that changed or that grab can't check:
    // those there by their own key, those going through a jump host there by its. One that stopped at another
    // host's key, or for another reason, isn't among them.
    [[nodiscard]] std::vector<std::string> stopped_by_key(const std::string& host, int port);
    // That key is settled (trusted, or the trusted one is back): those servers, whose next login goes on. Only
    // what stopped at it is forgotten; a refused password stays, the jump host's too. No login is made here.
    std::vector<std::string> key_settled(const std::string& host, int port);
    // The refused login remembered for the server's pool now: its own (Pool::remembered), else its
    // jump host's (jump::kept_failure); nullopt: none.
    [[nodiscard]] std::optional<Refused> refused(const std::string& server);
    // A server removed (or changed to another address): its pool's idle connections close, its
    // find and hash answers and a failed login go, and it leaves the program's pools, so that a
    // server added under the name later gets a pool of its own. Downloads still on it keep it
    // until they end.
    void forget(const std::string& server);

private:
    struct Entry {
        Target target;
        std::shared_ptr<Pool> pool;
    };
    std::vector<std::string> stopped_at(const std::string& host, int port, bool settled);
    // The program's hook, shared with each pool's (which may outlive this).
    struct Hook {
        std::mutex mutex;
        OnRefusal hook;
    };
    std::mutex mutex_;
    std::map<std::string, Entry> pools_;
    std::shared_ptr<Hook> hook_ = std::make_shared<Hook>();
    std::shared_ptr<limit_mark::Marks> marks_;
};

} // namespace grab::ssh
