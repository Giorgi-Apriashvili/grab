#pragma once

// The connection limits grab learned, as the programs use them (LIMITS.md 3.2-3.5, 3.9, 3.10): the
// ceiling and route a server's learned limit is kept with, the texts that show one, and a command's
// run on a server: its budget, a try at one more when one is due, the saves its refusals make, and
// what its end teaches. limits.json itself is gui_state's (load_limit_entry, change_limit_entry),
// the merges conn_budget's (budget::lowered and the rest).

#include "conn_budget.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::engine {
struct Context;
} // namespace grab::engine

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
        // A try may start: false while another grab program is connected to the server, whose
        // connections would make it fail or pass for the wrong reason (decision 5, LIMITS.md 3.8:
        // chunk 2's mark says so; until then always true).
        bool may_try = true;
        bool dry_run = false; // -n: nothing is started or saved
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
    void refused(const budget::Verdict& verdict, std::int64_t now);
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

} // namespace grab::learned
