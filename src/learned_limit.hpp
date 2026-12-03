#pragma once

// The connection limits grab learned, as the programs use them (LIMITS.md 3.2-3.5, 3.8-3.10): the
// ceiling and route a server's learned limit is kept with, the texts that show one, a command's run
// on a server (its budget, a try at one more when one is due, the saves its refusals make, and what
// its end teaches), and the window's limits across its uses of a server. limits.json itself is
// gui_state's (load_limit_entry, change_limit_entry), the merges conn_budget's (budget::lowered and
// the rest), the two programs' mark limit_mark's.

#include "conn_budget.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::engine {
struct Context;
} // namespace grab::engine

namespace grab::limit_mark {
class Marks;
} // namespace grab::limit_mark

namespace grab::learned {

// Unix seconds now: limits.json's times.
[[nodiscard]] std::int64_t now();

// What a server's learned limit is kept with now (budget::Under): its ceiling ([server]
// max_connections `configured` when written, else automatic for `host`) and `route`
// (server_conf::limit_route).
[[nodiscard]] budget::Under under(std::optional<int> configured, std::string_view host, std::string route);
// The same for a server's Context, as grab.conf has it now.
[[nodiscard]] budget::Under under(const engine::Context& ctx);

// When it was learned, for messages: "2026-11-28" (Interface's date format in the window), or
// "earlier" for a number an older grab saved.
[[nodiscard]] std::string when(const budget::Learned& learned);
// The ceiling in a few words: "automatic 14", or "max_connections 6" when written.
[[nodiscard]] std::string ceiling_text(const budget::Under& under, bool written);
// `grab server list`'s part, only while a learned limit applies: ", up to 4 connections (learned
// 2026-11-28)".
[[nodiscard]] std::string list_text(const budget::Learned& learned);
// `grab server test`'s line after the result, only while one applies: "Connections: up to 4,
// learned 2026-11-28 from refusals (automatic 14). grab server forget-limit Box tries 14 again."
[[nodiscard]] std::string test_text(std::string_view server, const budget::Learned& learned, bool written);
// `grab server forget-limit`'s line: "Forgot what grab learned about Box's connections: up to 14
// again", or that there was nothing to forget.
[[nodiscard]] std::string forgot_text(std::string_view server, int ceiling, bool had);
// What a refusal taught that isn't saved while another grab is connected there (decision 5,
// LIMITS.md 3.10), for -v and the log: "Box turned away a connection with 2 open while another grab
// is connected to it: using 2 for now, not remembered"; a try turned away: "Box still takes 4
// connections for now (another grab is connected to it: not remembered)".
[[nodiscard]] std::string unsaved_text(std::string_view server, const budget::Verdict& verdict);

// One command's run on a server (LIMITS.md 3.4, 3.8): the learned limit that applies (an entry
// learned under another ceiling or route is dropped), and a try at one more at the run's start when
// one is due and an earlier run used the whole limit and wanted more since the last try. The try
// lives in the run's memory: limits.json keeps the number that worked, with the try's claim pushed
// on, until finish() says how it went.
class Run {
public:
    struct Setup {
        std::filesystem::path file; // limits.json
        std::string server;
        budget::Under under;
        bool written = false;  // the ceiling is a written max_connections
        std::int64_t now = 0;  // Unix seconds
        // A try may start: false when the search before it was turned away on the server's pool,
        // which may still pause its logins or log in one at a time.
        bool may_try = true;
        bool dry_run = false; // -n: nothing is started or saved
        // Whether another grab program, or another server of this one at the same address, is
        // connected there now (limit_mark::Marks::others; empty: never): then a limit learned isn't
        // saved, and no try at one more starts or is judged, as the other's connections would make
        // it fail or pass for the wrong reason (decision 5, LIMITS.md 3.8).
        std::function<bool()> shared;
    };
    // `before`: gui.json's old serverLimits, while limits.json doesn't exist.
    explicit Run(Setup setup, std::map<std::string, int> before = {});
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    // The connections the run goes by: the learned limit, one more while trying, else the ceiling.
    [[nodiscard]] int budget() const { return budget_; }
    [[nodiscard]] const std::optional<budget::Learned>& learned() const { return learned_; }
    // The number a try at one more started from (the pool's limit is one more: ssh::Pool::probe).
    [[nodiscard]] std::optional<int> trying() const { return trying_; }
    // -v's line at the start, after "grab: ": "up to 4 connections to Box (learned 2026-11-28;
    // automatic 14)", "trying 5 connections to Box (4 worked at once last time)", or "up to 12
    // connections to Box".
    [[nodiscard]] std::string start_text() const;
    // A refusal the server's pool reported (any thread): a limit confirmed is saved
    // (budget::lowered), a try turned away too (budget::probe_failed: its wait doubles), at once.
    // false: one of them wasn't, as another grab is connected there (Setup::shared): the run goes by
    // it, unsaved (unsaved_text says so).
    bool refused(const budget::Verdict& verdict, std::int64_t now);
    // The run's end. `probe`: how the try stood on the pool (ssh::Pool::probing); `full`: the run had
    // every connection of its budget in use and wanted more, and nothing was turned away. A try that
    // worked is saved one higher, one that never had one more open gives its claim back, and full
    // use is saved for the next run's try. Returns what to say with -v (the log has it too).
    [[nodiscard]] std::vector<std::string> finish(budget::Probe probe, bool full, std::int64_t now);
    // The saves that failed, in words, for "grab: " lines; taken once.
    [[nodiscard]] std::vector<std::string> take_errors();

private:
    // Changes the server's entry in limits.json (change_limit_entry); false, with the error kept
    // for take_errors, when it couldn't be written.
    [[nodiscard]] bool save(
        const std::function<std::optional<budget::Learned>(const std::optional<budget::Learned>&)>& change);
    [[nodiscard]] bool shared() const { return setup_.shared && setup_.shared(); }

    Setup setup_;
    std::map<std::string, int> before_limits_;
    std::optional<budget::Learned> learned_;
    int budget_ = 1;
    std::optional<int> trying_;
    budget::Learned before_;  // the entry the try's claim found
    budget::Learned claimed_; // and what it wrote
    bool judged_ = false;     // the try's verdict saved already
    bool turned_away_ = false; // a refusal came while trying: an unused try keeps its claim
    std::vector<std::string> errors_;
    std::mutex mutex_; // refusals come from the threads that logged in
};

// The window's learned limits (LIMITS.md 3.2, 3.4, 3.8): limits.json's, read again at every use of a
// server, and the window's own beside them, kept across uses: a limit learned that couldn't be saved
// (kept for the session) or shouldn't be (another grab connected there, decision 5: kept until that
// one is gone), and its tries at one more, after try_after of full use (next_after after a try that
// worked). Thread-safe.
class Window {
public:
    static constexpr std::chrono::seconds try_after{600};
    static constexpr std::chrono::seconds next_after{60};

    // `marks`: the two programs' marks (null: none, as if alone).
    Window(std::filesystem::path file, std::shared_ptr<limit_mark::Marks> marks);
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // A use of `server` (App::connection_budget): the connections it goes by now, the lower of
    // limits.json's learned limit (while it applies under `under`; an adopted number is tied to it
    // here) and the window's own, one more while a try is under way; else the ceiling. `address`:
    // limit_mark::address of its host and port. Under another ceiling or route than its use before,
    // what the window kept of it goes.
    [[nodiscard]] int budget(const std::string& server, const budget::Under& under, const std::string& address);
    // A limit the server's pool confirmed (fetch::Connections' OnLearned): saved merged with the
    // file's; the window's own instead while another grab is connected there, or when it couldn't be
    // written.
    void lowered(const std::string& server, int limit, std::int64_t now);
    // A refusal the server's pool reported, before the connections count it: full use counts from
    // nothing again; a try turned away (Lesson::try_failed) is judged, its wait doubled; a cap
    // confirmed during one is its verdict (lowered saves it).
    void refused(const std::string& server, const budget::Verdict& verdict, std::int64_t now);

    // How the server's connections stood at a look (App's tick, about once a second).
    struct Seen {
        bool full = false;                          // every seat taken with more wanted, the pool's whole limit logged in
        bool busy = false;                          // a user holds or waits for a seat
        budget::Probe probe = budget::Probe::none; // the pool's try (ssh::Pool::probing)
    };
    // What the server's connections change to: its seats and the pool's limit to `budget` (0: as
    // they are), and the pool's try at one more from `probe` (ssh::Pool::probe; nullopt: none, end
    // one under way).
    struct Retune {
        int budget = 1;
        std::optional<int> probe;
        bool operator==(const Retune&) const = default;
    };
    // A look, `elapsed` after the one before: a try that worked is judged, one never used (nothing
    // more wanted) gives its claim back; a try starts after full use, when one is due and no other
    // grab is connected there.
    [[nodiscard]] std::optional<Retune> tick(const std::string& server, const Seen& seen, std::chrono::seconds elapsed,
                                             std::int64_t now);
    // A transfer that ended with full use and nothing turned away (App::download_went_well): saved,
    // for the next command's try.
    void used_fully(const std::string& server, std::int64_t now);
    // The servers used so far: tick's looks.
    [[nodiscard]] std::vector<std::string> servers();

    // What the window shows of a server (its card, the form's hint, the list JSON), set up as `under`
    // now; nothing is saved.
    struct Shown {
        int connections = 1;                    // what a use goes by now
        std::optional<budget::Learned> learned; // limits.json's, while it applies
        std::optional<int> live;                // the window's own, below that
        bool live_shared = false;               // ...as another grab was connected there (else it couldn't be saved)
        std::optional<int> trying;              // a try at one more from this
    };
    [[nodiscard]] Shown shown(const std::string& server, const budget::Under& under);
    // The server saved (Add, Edit), set up as `before` until then (nullopt: a new one) and as `after`
    // now: when the ceiling or route changed, what was learned goes, in limits.json (whatever it was
    // learned under, an older grab's number included) and here (decision 1: another number, or
    // another route); one saved unchanged keeps it.
    void saved(const std::string& server, const std::optional<budget::Under>& before, const budget::Under& after);
    // Forget: the server's learned limit goes, limits.json's (whatever it was learned under) and
    // the window's own, and a try under way. Whether there was one.
    [[nodiscard]] std::expected<bool, std::string> forget(const std::string& server);
    // The server removed, or at another login: what the window kept of it goes.
    void drop(const std::string& server);
    // How the last save of limits.json went since this was asked (the error in words); nullopt: none
    // made. Taken once.
    [[nodiscard]] std::optional<std::expected<void, std::string>> take_saved();

private:
    struct State {
        std::optional<budget::Under> under; // as its last use worked it out
        std::string address;
        std::optional<int> live;
        bool live_shared = false;
        std::chrono::seconds full_for{0}; // full use since the last try, or since a refusal
        bool last_worked = false;         // the last try worked: the next one sooner
        std::optional<int> trying;        // a try at one more from this
        budget::Learned before;           // the entry its claim found
        budget::Learned claimed;          // and what it wrote
        bool turned_away = false;         // a refusal came during it: unused, it keeps its claim
        std::int64_t look_after = 0;      // no look at the file for a try before then (none was due)
    };
    // Under the lock.
    [[nodiscard]] bool shared(const State& s, const std::string& server);
    [[nodiscard]] bool save(const std::string& server,
                            const std::function<std::optional<budget::Learned>(const std::optional<budget::Learned>&)>& change);
    // The window's own limit while it holds: one kept as another grab was connected goes once none is.
    [[nodiscard]] std::optional<int> live(State& s, const std::string& server);

    std::filesystem::path file_;
    std::shared_ptr<limit_mark::Marks> marks_;
    std::mutex mutex_;
    std::map<std::string, State> states_;
    std::optional<std::expected<void, std::string>> saved_;
};

} // namespace grab::learned
