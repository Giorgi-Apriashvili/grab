#pragma once

// What grab does when the queue ends (AFTER-DOWNLOAD.md part B): Close grab, Sleep, Hibernate or Shut
// down, chosen once (decision 6: back to Do nothing after it acts, after Cancel, and at every start).
// Pure, with the time passed in, so grab_tests hold every rule without a clock or a PC to act on:
//
// - The queue ends when nothing is left for grab to do by itself (decision 5, 3.12): `busy` is the
//   window's own (App::busy: transfers queued or running, a Move waiting or running, a retry waiting,
//   a Browse change, an update), and `other_busy` another grab's (Local\grab-busy, asked only while
//   this one isn't busy). Paused rows, rows waiting for an answer and failures don't hold it.
// - Only a queue that ends by itself counts down (Fixed): after at least one row ended by itself since
//   the choice was made (done, failed, a Move ended), and only when the latest stop was such an end,
//   not the user's (Pause, Cancel, Clear finished). An end right after a user's
//   stop doesn't count down; the next end by itself does.
// - The countdown goes by the clock (State::length: Settings → Transfers' Countdown before grab acts,
//   10 s to 5 minutes, 60 s by default; one already going keeps its own), the wall clock that moves on
//   while the PC sleeps; with Keep the PC awake on, Windows' idle sleep is held off meanwhile
//   (power::awake_reason). The queue busy again (a download added, a Resume, a Retry, another grab)
//   stops it and keeps the choice: the next end counts down again. Cancel stops it and the choice
//   goes back to Do nothing.
// - It never acts late (3.15): a step more than `gap` after the one before (the PC slept by someone's
//   hand or by itself, grab stood still, the clock was set forward or back) drops the choice, with or
//   without a countdown running, back to Do nothing; so does Windows' own notice that the PC is going
//   to sleep (suspended). Rows that fail when the PC wakes (their sessions gone) then can't act.
// - At 0 it acts once: the choice is back to Do nothing first, so nothing is armed when the PC wakes.
//
// The words the tray and the notification use are here too, tested with the rest.

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::queue_end {

// The wall clock (not steady_clock): it moves on while the PC sleeps, so a sleep shows as a gap.
using Clock = std::chrono::system_clock;

inline constexpr std::chrono::seconds countdown_default{60};
// The countdown Settings takes (gui.json's queueEndCountdown): 10 s to 5 minutes.
inline constexpr std::chrono::seconds countdown_least{10};
inline constexpr std::chrono::seconds countdown_most{300};
// The most a step may come after the one before while a choice is armed (the tick is every second).
inline constexpr std::chrono::seconds gap{10};

enum class Action { none, close, sleep, hibernate, shutdown };

// "none", "close", "sleep", "hibernate", "shutdown": the page's and gui.json's words, and the log's.
[[nodiscard]] std::string_view name(Action a);
[[nodiscard]] std::optional<Action> parse(std::string_view word);
// "Do nothing", "Close grab", "Sleep", "Hibernate", "Shut down": the tray menu's.
[[nodiscard]] std::string_view label(Action a);

struct Countdown {
    Action action = Action::none;
    Clock::time_point started{};
    Clock::time_point ends{};
    // Its own length, which a change of State::length meanwhile leaves alone.
    [[nodiscard]] std::chrono::seconds length() const {
        return std::chrono::duration_cast<std::chrono::seconds>(ends - started);
    }
    bool operator==(const Countdown&) const = default;
};

struct State {
    Action action = Action::none;  // armed: chosen and not yet acted on
    Clock::time_point armed_at{};  // when it was chosen (the log's "chosen at 23:10")
    bool ended = false;            // a row ended by itself since it was chosen
    bool user_last = false;        // the latest stop or end was the user's
    std::optional<Countdown> countdown;
    std::optional<Clock::time_point> last_step;
    std::chrono::seconds length = countdown_default; // the next countdown's; one going keeps its own
    bool operator==(const State&) const = default;
};

// What happened since the last step, and how things stand now.
struct Inputs {
    bool busy = false;            // this grab has something to do by itself
    bool other_busy = false;      // another grab has (asked only while this one isn't busy)
    bool ended_by_itself = false; // a row or a Move ended by itself (done, failed) since the last step
    bool by_user = false;         // the user paused, cancelled or cleared something since the last step
};

enum class Did {
    nothing,
    started, // a countdown started (Step::action is its action)
    stopped, // the queue is busy again: the countdown stopped, the choice kept
    dropped, // a gap in the steps: the choice (and any countdown) dropped, back to Do nothing
    act,     // the countdown reached 0: act now (Step::action); the choice is back to Do nothing
};
struct Step {
    Did did = Did::nothing;
    Action action = Action::none;
    bool operator==(const Step&) const = default;
};

// One step, every second while grab runs (App::tick), with `in` as things stand and `now`.
[[nodiscard]] Step step(State& s, const Inputs& in, Clock::time_point now);
// The user's choice (`a`, Do nothing too). With a countdown running, another action takes its place
// and keeps its time; Do nothing stops it. Otherwise it is armed from now: only rows that end after
// this count.
void choose(State& s, Action a, Clock::time_point now);
// Cancel in the countdown: it stops, and the choice goes back to Do nothing (decision 6). Whether a
// countdown was running.
bool cancel(State& s);
// "Sleep now": the countdown's action, to act on at once, the choice back to Do nothing; none when no
// countdown runs.
[[nodiscard]] Action now(State& s);
// Windows says the PC is going to sleep (someone put it to sleep, or it slept by itself): the choice
// and any countdown are dropped, back to Do nothing. Whether a choice was armed.
bool suspended(State& s);
// The whole seconds left of a countdown, rounded up (0 at its end); nullopt when none runs.
[[nodiscard]] std::optional<int> seconds_left(const State& s, Clock::time_point now);

// ---- words ------------------------------------------------------------------------------------

// The time left as the window's countdown writes it: "0:45", "1:00", "59:59", "1:00:00" (an hour).
[[nodiscard]] std::string time_left(int seconds);
// The tray tip with the choice: "grab: 2 downloading, 43%; then sleep" ("grab: then sleep" from a
// bare "grab"); during a countdown "grab: going to sleep in 0:45". `base` is gui_state's tray_tip.
[[nodiscard]] std::string tip(const std::string& base, Action armed, std::optional<Action> counting, int seconds);
// The tray menu's entries during a countdown: "Cancel sleep", "Sleep now".
[[nodiscard]] std::string cancel_words(Action a);
[[nodiscard]] std::string now_words(Action a);
// "the PC goes to sleep in 1:00", "grab closes in 0:45", "the PC hibernates in 0:01", "the PC shuts
// down in 1:00:00".
[[nodiscard]] std::string going(Action a, int seconds);
// "Windows didn't let grab put the PC to sleep: <why>" (3.13), "... hibernate the PC: ...", "... shut
// down the PC: ...".
[[nodiscard]] std::string refused_words(Action a, std::string_view why);

// What the queue came to when its countdown starts: the rows in the list then.
struct Summary {
    int downloaded = 0;
    int uploaded = 0;
    int failed = 0;         // rows failed (downloads and uploads)
    bool streaming = false; // Play is still streaming (it doesn't hold the end)
    int waiting_answer = 0; // rows paused with a question for the user
    bool operator==(const Summary&) const = default;
};
// "The queue is done. 12 downloaded, 1 failed." ("The queue is done." with nothing to count).
[[nodiscard]] std::string summary_words(const Summary& s);
// The notes beside it: "Play is still streaming.", "1 download waits for your answer."
[[nodiscard]] std::vector<std::string> notes(const Summary& s);

} // namespace grab::queue_end
