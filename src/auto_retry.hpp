#pragma once

// The window's "try failed transfers again by themselves" (SETTINGS.md decision 2, the user's
// choice): a download or upload that failed by its connection to the server (fetch::Result::
// connection, folder::File::connection: the network, a timeout, a proxy, a server that broke it off
// or kept refusing it) is queued again after a while, a few times. Never one that failed for good:
// a refused login, a wrong password, a host key problem, a permission refused, a full disk, a file
// that is gone; nor one paused or cancelled. Off by default.
//
// It must not hammer a server (Main's fail2ban bans after about 4 failed logins): the waits are at
// least min_minutes apart; on each server one waiting transfer at a time is tried (the first due),
// and the others wait for its outcome: through, they all go at once; failed by its connection
// again, they wait another round with it, not counting it as a try of theirs; failed otherwise (a
// login refused, say), every wait on that server ends, so a refused login is never repeated by
// another of them. What is queued again goes through the window's queue like any other transfer:
// At once and the server's connection budget (with what grab learned of its limit) hold for it.
//
// The window's only: the grab command ends with its failures (a scheduled run is run again by its
// schedule). The waits live in the window's memory: after a restart a failed transfer waits for
// Retry, as before (the conservative choice, recorded in SETTINGS.md section 7).

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace grab::auto_retry {

using Clock = std::chrono::steady_clock;

inline constexpr int min_times = 1;
inline constexpr int max_times = 10;
inline constexpr int default_times = 3;
inline constexpr int min_minutes = 1;
inline constexpr int max_minutes = 60;
inline constexpr int default_minutes = 5;

// gui.json's "autoRetry": off, or so many tries this many minutes apart.
struct Settings {
    bool on = false;
    int times = default_times;     // min_times..max_times
    int minutes = default_minutes; // min_minutes..max_minutes
    bool operator==(const Settings&) const = default;
};
// `s` with its numbers brought into their ranges.
[[nodiscard]] Settings clamped(Settings s);

// How a transfer the schedule knows of ended.
enum class End {
    done,       // it got through
    connection, // failed by its connection
    other,      // failed otherwise: for good (a login refused, a file gone, a full disk...)
    reached,    // failed for good, but the server answered: a folder whose files that failed by
                // their connection came, its older failures (a file gone) left; as done for the
                // others waiting on its server, and not tried again itself
    stopped,    // paused or cancelled (by the user, or the window closing)
};

// A transfer waiting for its next try, as its row says it: "trying again in 4 min (2 of 3)".
struct Waiting {
    Clock::time_point at; // when it is tried again (later while another on its server is tried)
    int next = 0;         // the try that comes next, from 1
    int of = 0;           // of how many (Settings::times)
    bool operator==(const Waiting&) const = default;
};

// The transfers waiting to be tried again, by their ids in the window's queue. Not thread-safe:
// the window holds its lock.
class Schedule {
public:
    // New settings. Off: every wait ends (the rows say Failed, as before). The waits already set
    // keep their times; the number of tries counts from the next failure on.
    void set(Settings s);
    [[nodiscard]] const Settings& settings() const { return settings_; }

    // Transfer `id` of `server` ended (`end`) at `now`. A failure by its connection waits for its
    // next try while it has tries left; whether it waits now. A transfer tried again by this
    // schedule that ended also decides for the others waiting on its server (above).
    bool ended(int id, const std::string& server, End end, Clock::time_point now);
    // The transfers to queue again now, each counting a try: on each server whose try isn't
    // running, the one due first (the lowest id among equals), or all those due after a transfer
    // got through there.
    [[nodiscard]] std::vector<int> due(Clock::time_point now);
    // The user acted on it (Retry now, Stop, a cancel, a removal): it is forgotten.
    void forget(int id);

    // Its wait, while it waits (not while its try runs).
    [[nodiscard]] std::optional<Waiting> waiting(int id) const;
    [[nodiscard]] bool any() const { return !entries_.empty(); }
    // Every id the schedule knows (waiting or being tried), for the window's checks.
    [[nodiscard]] std::vector<int> ids() const;

private:
    struct Entry {
        int id = 0;
        std::string server;
        int tries = 0;                        // tries made by the schedule so far
        std::optional<Clock::time_point> at;  // waiting until then; unset: its try runs
        bool together = false;                // its server answered: it goes without waiting for a try
    };
    [[nodiscard]] Entry* find(int id);
    [[nodiscard]] const Entry* find(int id) const;
    Settings settings_;
    std::vector<Entry> entries_; // a handful at most: looked through
};

} // namespace grab::auto_retry
