#pragma once

// The grab command's part in the queue's end (AFTER-DOWNLOAD.md 3.12, 3.16, 3.17):
// - Busy: while its picks transfer it holds Local\grab-busy, so the window's queue end
//   waits for it, and with gui.json's keepAwake it keeps the PC from sleeping for being idle; neither
//   while a question waits for the user (decision 5: a question at 3 am doesn't hold the end).
// - --then sleep|hibernate|shutdown: refused before any login when this PC can't (refused); after the
//   run's last pick, never after -n, Ctrl+C or a quit (goes_on); then it waits while
//   another grab is busy and counts down on stderr, as long as the window's Settings → Transfers says
//   (countdown_setting; 60 s by default), Ctrl+C cancelling (count_down); with the window's Keep the
//   PC awake (keep_awake_setting) the PC doesn't sleep for being idle meanwhile, and nothing is held
//   at the act. The clock,
//   the console and the other grab are passed in (World), so grab_tests hold every rule; main.cpp
//   makes the real ones and only it calls the act itself (src/power_act.hpp), at the end.

#include "power.hpp"
#include "queue_end.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace grab::cli_then {

// Local\grab-busy and the keep-awake request together, for the command's transfers.
class Busy {
public:
    // Turns the keep-awake request on or off: whether it changed, and why turning it on failed
    // (`failed`). By default a power::KeepAwake's; the tests pass their own.
    using Awake = std::function<bool(bool on, std::string* failed)>;
    // `keep_awake`: gui.json's keepAwake. `name`: the mark's (the tests use one of their own).
    explicit Busy(bool keep_awake, std::wstring name = std::wstring(power::busy_mark_name), Awake awake = {});
    ~Busy();
    Busy(const Busy&) = delete;
    Busy& operator=(const Busy&) = delete;
    // Busy or not: the mark held or let go, and with keepAwake the request on or off (grab.log's
    // "power keep awake on/off grab is downloading", as the window's).
    void hold(bool busy);
    [[nodiscard]] bool held() const { return mark_.held(); }

private:
    power::BusyMark mark_;
    power::KeepAwake request_;
    bool keep_awake_ = false;
    Awake awake_;
};

// While a question waits for the user's answer: `busy` let go when it is held, and held again when
// the question ends, however it ends (decision 5: a question at 3 am doesn't hold the window's queue
// end, nor keep the PC awake).
class Asking {
public:
    explicit Asking(Busy* busy);
    ~Asking();
    Asking(const Asking&) = delete;
    Asking& operator=(const Asking&) = delete;

private:
    Busy* busy_ = nullptr; // the one to hold again; nullptr when it wasn't held
};

// How the run before --then ended.
struct RunEnd {
    bool reached = false; // it got to its picks' transfers (with -n: it said what they would be)
    bool dry_run = false; // -n
    bool stopped = false; // Ctrl+C, also one pressed as the run ended by itself
    bool quit = false;    // [q]uit at a question
    bool slept = false;   // the PC slept during the run, or its clock moved (SleepWatch)
};
// Whether --then goes on after the run: after its transfers, with failures too (a failed download
// won't fix itself overnight); never after -n, Ctrl+C or a quit (someone is at the PC), nor when it
// never got to its transfers (a usage error, nothing found, a pick aborted), nor when the PC slept
// during it (whoever woke it is probably at it: 3.15's rule for the whole run).
[[nodiscard]] bool goes_on(const RunEnd& end);

// What follows the run (main.cpp's then_after): `dry_run_flag` is -n itself, whatever the run said.
enum class After {
    nothing,      // it didn't get to its transfers, or Ctrl+C or a quit ended it
    dry_run_line, // -n: "then: sleep"
    slept,        // the PC slept during the run: slept_words, and nothing more
    count_down,   // count_down, then the act
};
[[nodiscard]] After after(const RunEnd& end, bool dry_run_flag);

// The run's exit code: 130 when Ctrl+C stopped it, before an earlier pick's own failure; else the
// first failure's code (0 when none failed).
[[nodiscard]] int exit_code(int first_failure, bool stopped);

// Watches the clock while the run before --then goes on: steps (every second, main.cpp's) more than
// queue_end::gap apart mean the PC slept, or its clock moved, as the countdown's own rule (3.15).
class SleepWatch {
public:
    void step(queue_end::Clock::time_point now);
    [[nodiscard]] bool slept() const { return slept_; }

private:
    std::optional<queue_end::Clock::time_point> last_;
    bool slept_ = false;
};
// The line for After::slept: "the PC slept during the run: grab won't put it to sleep now".
[[nodiscard]] std::string slept_words(queue_end::Action a);

// The countdown Settings → Transfers sets for the window, which --then follows too: gui.json's
// queueEndCountdown at `gui_json` (gui_state.hpp, 10 to 300 s), read as each countdown starts
// (World::length), and quietly (the run said so when gui.json can't be used); 60 s when it has none or can't be read.
[[nodiscard]] std::chrono::seconds countdown_setting(const std::filesystem::path& gui_json);
// The window's Keep the PC awake (gui.json's keepAwake at `gui_json`), read as `countdown_setting` is
// (World::keep_awake); on when gui.json has none or can't be read, as the run took it.
[[nodiscard]] bool keep_awake_setting(const std::filesystem::path& gui_json);
// The countdown's length: `setting`, or GRAB_TEST_COUNTDOWN's (`test`; debug builds only, 3.18) over
// it: 1 to 3600 s (more is 3600). One unset, not a whole number, or 0 and less leaves the setting.
[[nodiscard]] std::chrono::seconds countdown_length(std::chrono::seconds setting, const std::optional<std::string>& test);

// Why `--then a` can't be done on this PC (`caps`), before any login: "--then hibernate: this PC
// can't hibernate (hibernation is off)"; nullopt when it can. Shut down with someone else signed in
// is refused too (it would end their session), as the window greys it.
[[nodiscard]] std::optional<std::string> refused(queue_end::Action a, const power::Caps& caps);

// -n's line: "then: sleep".
[[nodiscard]] std::string dry_run_words(queue_end::Action a);

// The world the countdown runs in: the command's real one (main.cpp), or the tests' fakes.
struct World {
    std::function<queue_end::Clock::time_point()> now;    // the wall clock: it moves on while the PC sleeps
    std::function<void(std::chrono::milliseconds)> pause; // waits that long, less when Ctrl+C comes
    std::function<bool()> stopped;                         // Ctrl+C was pressed
    std::function<bool()> other_busy;                      // another grab holds Local\grab-busy
    std::function<bool()> others_signed_in;                // someone else is signed in (Shut down only)
    std::function<void(const std::string&)> line;          // a whole line on stderr
    std::function<void(const std::string&)> live;          // the live line, redrawn (a console only)
    std::function<void(const std::string&)> finish;        // the live line's last words, kept
    std::function<void(const std::vector<std::string>&)> log; // a grab.log "queue" line
    // The countdown's length, asked as each countdown starts (once more after "busy again"), so a
    // change made in the window meanwhile counts.
    std::function<std::chrono::seconds()> length = [] { return queue_end::countdown_default; };
    // The window's Keep the PC awake, asked as `length` is.
    std::function<bool()> keep_awake = [] { return false; };
    // The keep-awake request to hold now (power::awake_reason: "grab is counting down to sleep" while a
    // countdown runs with keep_awake, "" for none): main.cpp's power::KeepAwakeFor::follow. Told only
    // of a change: on as a countdown starts; "" as it stops (another grab busy again: that one's own
    // request takes over), and before count_down returns, however it ends (before the act too).
    std::function<void(const std::wstring&)> awake = [](const std::wstring&) {};
};

enum class Ended {
    act,          // the countdown reached 0: act now
    cancelled,    // Ctrl+C
    dropped,      // the steps more than queue_end::gap apart: the PC slept, or the clock moved
    someone_else, // Shut down, and someone else is signed in
};
// After the run that ended with exit code `code`: the code logged first, then the wait while
// another grab is busy ("grab: waiting for grab's window to finish"), then the countdown, the
// window's queue_end::step every second: "grab: going to sleep in 1:00; Ctrl+C cancels", the live
// line counting, and how it ended. Another grab busy again during it stops it, and the next idle
// moment counts down again from the start. Never late (3.15): a gap in the steps drops it. The PC
// is kept awake while a countdown runs (World::awake), and let go before it returns.
[[nodiscard]] Ended count_down(queue_end::Action a, int code, const World& w);

// What the command says after the act (power::act), "" for nothing: Windows' refusal ("grab: error:
// Windows didn't let grab put the PC to sleep: <why>."), or that nothing was done (`seam`: a debug
// build, or GRAB_NO_POWER).
[[nodiscard]] std::string acted_words(queue_end::Action a, bool seam, bool debug, const std::string& refused);

} // namespace grab::cli_then
