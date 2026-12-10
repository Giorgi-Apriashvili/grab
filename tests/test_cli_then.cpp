#include "cli_then.hpp"
#include "gui_state.hpp"
#include "power.hpp"
#include "queue_end.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The grab command's part in the queue's end (cli_then.hpp; AFTER-DOWNLOAD.md 3.12, 3.16, 3.17): --then
// refused by what the PC can do, whether it goes on after a run, and its countdown in a world of the
// test's own (a clock that moves only when the countdown pauses, Ctrl+C at a given moment, another
// grab busy for a while). Nothing here sleeps, and nothing can act: the act isn't in grab_tests.

using namespace grab;
using cli_then::Ended;
using cli_then::RunEnd;
using queue_end::Action;
using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {

using Time = queue_end::Clock::time_point;
const Time t0 = Time{} + hours(24 * 365 * 56); // some day in 2026

// This PC (2026-12-04): sleep (S3) and hibernate, the right to them, nobody else signed in.
power::Caps desktop() {
    return power::Caps{.sleep_states = true,
                       .modern_standby = false,
                       .hibernate_state = true,
                       .hiber_file = true,
                       .privilege = true,
                       .others = false,
                       .shutdown = true};
}

// The world the countdown runs in: the clock moves only by its pauses (and a jump, as when the PC
// slept), Ctrl+C comes at a moment, another grab is busy while `other` says so, someone else is
// signed in while `others` says so. What it says and logs is kept.
struct Fake {
    Time t = t0;
    std::optional<Time> ctrl_c_at;
    std::function<bool(Time)> other = [](Time) { return false; };
    std::function<bool(Time)> others = [](Time) { return false; };
    std::optional<std::pair<Time, std::chrono::seconds>> jump; // from that moment the clock is off by this
    std::vector<std::string> said;
    std::vector<std::vector<std::string>> logged;
    int pauses = 0;
    seconds length{60};
    std::function<seconds(Time)> length_at; // the setting at that moment, over `length`
    int length_reads = 0;
    bool keep = false;                      // the window's Keep the PC awake
    std::function<bool(Time)> keep_at;      // at that moment, over `keep`
    // What the keep-awake request was told: when (from t0) and the reason ("" none).
    std::vector<std::pair<seconds, std::string>> awake;

    cli_then::World world() {
        return cli_then::World{.now = [this] { return t; },
                               .pause =
                                   [this](milliseconds wait) {
                                       ++pauses;
                                       CHECK(wait > milliseconds(0));
                                       CHECK(wait <= milliseconds(1000));
                                       t += wait;
                                       if (jump && t >= jump->first) {
                                           t += jump->second;
                                           jump.reset();
                                       }
                                   },
                               .stopped = [this] { return ctrl_c_at && t >= *ctrl_c_at; },
                               .other_busy = [this] { return other(t); },
                               .others_signed_in = [this] { return others(t); },
                               .line = [this](const std::string& s) { said.push_back("line: " + s); },
                               .live = [this](const std::string& s) { said.push_back("live: " + s); },
                               .finish = [this](const std::string& s) { said.push_back("finish: " + s); },
                               .log = [this](const std::vector<std::string>& f) { logged.push_back(f); },
                               .length =
                                   [this] {
                                       ++length_reads;
                                       return length_at ? length_at(t) : length;
                                   },
                               .keep_awake = [this] { return keep_at ? keep_at(t) : keep; },
                               .awake =
                                   [this](const std::wstring& reason) {
                                       awake.emplace_back(std::chrono::duration_cast<seconds>(t - t0), util::to_utf8(reason));
                                   }};
    }
    [[nodiscard]] bool has(std::string_view s) const { return std::ranges::find(said, s) != said.end(); }
    [[nodiscard]] long long count(std::string_view s) const { return std::ranges::count(said, s); }
    [[nodiscard]] bool logged_with(std::string_view first) const {
        return std::ranges::any_of(logged, [&](const auto& f) { return !f.empty() && f.front() == first; });
    }
};

// A Local\grab-busy name of the test's own: a test run must never hold another grab's queue end.
std::wstring own_mark() {
    static std::atomic<int> n{0};
    static const unsigned run = std::random_device{}();
    return std::format(L"Local\\grab-busy-test-then-{}-{}", run, ++n);
}

} // namespace

TEST_CASE("--then: a value this PC can't do is refused in plain words; one it can isn't") {
    CHECK_FALSE(cli_then::refused(Action::sleep, desktop()));
    CHECK_FALSE(cli_then::refused(Action::hibernate, desktop()));
    CHECK_FALSE(cli_then::refused(Action::shutdown, desktop()));

    auto off = desktop();
    off.hiber_file = false;
    CHECK(cli_then::refused(Action::hibernate, off) == "--then hibernate: this PC can't hibernate (hibernation is off)");
    CHECK_FALSE(cli_then::refused(Action::sleep, off));
    auto no_s4 = desktop();
    no_s4.hibernate_state = false;
    no_s4.hiber_file = false;
    CHECK(cli_then::refused(Action::hibernate, no_s4) == "--then hibernate: this PC can't hibernate");
    auto standby = desktop();
    standby.sleep_states = false;
    standby.modern_standby = true;
    CHECK(cli_then::refused(Action::sleep, standby) == "--then sleep: this PC uses Modern Standby; grab can't put it to sleep");
    auto no_sleep = desktop();
    no_sleep.sleep_states = false;
    CHECK(cli_then::refused(Action::sleep, no_sleep) == "--then sleep: this PC can't sleep");
    auto no_right = desktop();
    no_right.privilege = false;
    for (const Action a : {Action::sleep, Action::hibernate, Action::shutdown}) {
        CAPTURE(queue_end::name(a));
        CHECK(cli_then::refused(a, no_right) ==
              std::format("--then {}: Windows doesn't let this account shut down or sleep the PC", queue_end::name(a)));
    }
    // Someone else signed in: Shut down would end their session (the window greys it); Sleep stays.
    auto others = desktop();
    others.others = true;
    CHECK(cli_then::refused(Action::shutdown, others) ==
          "--then shutdown: someone else is signed in to this PC, so grab won't shut it down");
    CHECK_FALSE(cli_then::refused(Action::sleep, others));
    CHECK_FALSE(cli_then::refused(Action::hibernate, others));
    // GRAB_TEST_POWER_CAPS's list, as a debug build's live checks pass it.
    CHECK(cli_then::refused(Action::hibernate, power::test_caps("sleep,shutdown")) == "--then hibernate: this PC can't hibernate");
    CHECK_FALSE(cli_then::refused(Action::sleep, power::test_caps("sleep,shutdown")));
    CHECK(cli_then::refused(Action::shutdown, power::test_caps("sleep")) == "--then shutdown: this PC can't shut down");
}

TEST_CASE("--then goes on after a run's transfers, failures too; never after -n, Ctrl+C, a quit, or a run that never got to them") {
    CHECK(cli_then::goes_on(RunEnd{.reached = true, .dry_run = false, .stopped = false, .quit = false, .slept = false}));
    CHECK_FALSE(cli_then::goes_on(RunEnd{.reached = true, .dry_run = true, .stopped = false, .quit = false, .slept = false}));
    CHECK_FALSE(cli_then::goes_on(RunEnd{.reached = true, .dry_run = false, .stopped = true, .quit = false, .slept = false}));
    CHECK_FALSE(cli_then::goes_on(RunEnd{.reached = true, .dry_run = false, .stopped = false, .quit = true, .slept = false}));
    // A usage error, nothing found, a pick aborted, no room for the picks: nothing was transferred.
    CHECK_FALSE(cli_then::goes_on(RunEnd{.reached = false, .dry_run = false, .stopped = false, .quit = false, .slept = false}));
    CHECK_FALSE(cli_then::goes_on(RunEnd{}));
    // The PC slept during the run: whoever woke it is probably at it.
    CHECK_FALSE(cli_then::goes_on(RunEnd{.reached = true, .dry_run = false, .stopped = false, .quit = false, .slept = true}));
    // -n's line.
    CHECK(cli_then::dry_run_words(Action::sleep) == "then: sleep");
    CHECK(cli_then::dry_run_words(Action::hibernate) == "then: hibernate");
    CHECK(cli_then::dry_run_words(Action::shutdown) == "then: shutdown");
}

TEST_CASE("the run's exit code: 130 (Ctrl+C) before an earlier pick's failure, else the first failure's") {
    CHECK(cli_then::exit_code(0, false) == 0);
    CHECK(cli_then::exit_code(6, false) == 6);
    CHECK(cli_then::exit_code(3, false) == 3);
    CHECK(cli_then::exit_code(6, true) == 130);
    CHECK(cli_then::exit_code(0, true) == 130);
}

TEST_CASE("--then: the run's exit code is logged first, then 60 s by the clock, then it acts, once") {
    for (const auto& [a, doing] : {std::pair{Action::sleep, "going to sleep"}, std::pair{Action::hibernate, "going to hibernate"},
                                   std::pair{Action::shutdown, "shutting down"}}) {
        CAPTURE(queue_end::name(a));
        Fake f;
        CHECK(cli_then::count_down(a, 6, f.world()) == Ended::act);
        CHECK(f.t - t0 == seconds(60)); // by the clock: 60 pauses of a second
        CHECK(f.pauses == 60);
        REQUIRE_FALSE(f.logged.empty());
        CHECK(f.logged.front() == std::vector<std::string>{"run ended", "exit code 6", std::format("then {}", queue_end::name(a))});
        REQUIRE_FALSE(f.said.empty());
        CHECK(f.said.front() == std::format("line: grab: {} in 1:00; Ctrl+C cancels", doing));
        CHECK(f.has(std::format("live: {} in 0:59", doing)));
        CHECK(f.has(std::format("live: {} in 0:01", doing)));
        CHECK(f.count(std::format("live: {} in 0:30", doing)) == 1);
        CHECK(f.said.back() == std::format("finish: {} now", doing));
        CHECK_FALSE(f.has("line: grab: waiting for grab's window to finish"));
        CHECK(f.logged_with("counting down"));
        CHECK(f.logged.back() == std::vector<std::string>{"ended", std::string(queue_end::name(a))});
    }
}

TEST_CASE("--then: the countdown's length is the world's (Settings → Transfers', or a debug build's GRAB_TEST_COUNTDOWN)") {
    Fake f;
    f.length = seconds(5);
    CHECK(cli_then::count_down(Action::sleep, 0, f.world()) == Ended::act);
    CHECK(f.t - t0 == seconds(5));
    CHECK(f.said.front() == "line: grab: going to sleep in 0:05; Ctrl+C cancels");
}

TEST_CASE("--then: the length is read as each countdown starts: a change while grab's window is busy counts") {
    Fake f;
    // The window busy for 3 s; the setting changed to 20 s at 2 s.
    f.other = [](Time t) { return t < t0 + seconds(3); };
    f.length_at = [](Time t) { return t < t0 + seconds(2) ? seconds(60) : seconds(20); };
    CHECK(cli_then::count_down(Action::sleep, 0, f.world()) == Ended::act);
    CHECK(f.has("line: grab: going to sleep in 0:20; Ctrl+C cancels"));
    CHECK(f.t - t0 == seconds(23));
    CHECK(f.length_reads == 1);

    // Busy again during a countdown: the next one takes the setting as it is then.
    Fake g;
    g.other = [](Time t) { return t >= t0 + seconds(5) && t < t0 + seconds(7); };
    g.length_at = [](Time t) { return t < t0 + seconds(6) ? seconds(30) : seconds(10); };
    CHECK(cli_then::count_down(Action::hibernate, 0, g.world()) == Ended::act);
    CHECK(g.has("line: grab: going to hibernate in 0:30; Ctrl+C cancels"));
    CHECK(g.has("line: grab: going to hibernate in 0:10; Ctrl+C cancels"));
    CHECK(g.t - t0 == seconds(17));
    CHECK(g.length_reads == 2);
}

TEST_CASE("--then: Settings' least and most countdown, 10 s and 5 minutes, in the window's time style") {
    Fake least;
    least.length = queue_end::countdown_least;
    CHECK(cli_then::count_down(Action::shutdown, 0, least.world()) == Ended::act);
    CHECK(least.t - t0 == seconds(10));
    CHECK(least.said.front() == "line: grab: shutting down in 0:10; Ctrl+C cancels");
    CHECK(least.has("live: shutting down in 0:09"));
    CHECK(least.logged_with("counting down"));
    CHECK(std::ranges::contains(least.logged, std::vector<std::string>{"counting down", "10 s", "shutdown"}));

    Fake most;
    most.length = queue_end::countdown_most;
    most.ctrl_c_at = t0 + seconds(61);
    CHECK(cli_then::count_down(Action::hibernate, 0, most.world()) == Ended::cancelled);
    CHECK(most.said.front() == "line: grab: going to hibernate in 5:00; Ctrl+C cancels");
    CHECK(most.has("live: going to hibernate in 4:59"));
    CHECK(most.has("live: going to hibernate in 4:00"));
    CHECK(std::ranges::contains(most.logged, std::vector<std::string>{"counting down", "300 s", "hibernate"}));
    // The whole 5 minutes, by the clock.
    Fake whole;
    whole.length = queue_end::countdown_most;
    CHECK(cli_then::count_down(Action::sleep, 0, whole.world()) == Ended::act);
    CHECK(whole.t - t0 == seconds(300));
}

TEST_CASE("--then: Ctrl+C cancels the countdown at any moment; nothing acts, and the run's code stays") {
    for (const int at : {0, 1, 30, 59}) {
        CAPTURE(at);
        Fake f;
        f.ctrl_c_at = t0 + seconds(at);
        CHECK(cli_then::count_down(Action::sleep, 6, f.world()) == Ended::cancelled);
        CHECK(f.t - t0 == seconds(at));
        CHECK(f.logged.front() == std::vector<std::string>{"run ended", "exit code 6", "then sleep"});
        CHECK(f.logged.back() == std::vector<std::string>{"countdown cancelled", "Ctrl+C"});
        CHECK(f.said.back() == (at == 0 ? "line: grab: cancelled: the PC stays on" : "finish: cancelled: the PC stays on"));
        CHECK_FALSE(f.has("finish: going to sleep now"));
    }
}

TEST_CASE("--then: never late: steps more than 10 s apart (the PC slept, the clock moved) drop it, at 11 s and at 8 hours") {
    for (const auto& [jump, why] : {std::pair{seconds(10), "11 s between two steps"}, std::pair{seconds(8 * 3600), "8 hours"},
                                    std::pair{seconds(-15), "the clock set back"}}) {
        CAPTURE(why);
        Fake f;
        f.jump = std::pair{t0 + seconds(20), jump};
        CHECK(cli_then::count_down(Action::sleep, 0, f.world()) == Ended::dropped);
        CHECK(f.said.back() == "finish: the PC slept meanwhile, or its clock moved: grab won't put it to sleep now");
        CHECK_FALSE(f.has("finish: going to sleep now"));
        CHECK(f.logged_with("dropped"));
    }
    // Exactly 10 s isn't a gap: it acts, by the clock.
    Fake f;
    f.jump = std::pair{t0 + seconds(20), seconds(9)};
    CHECK(cli_then::count_down(Action::sleep, 0, f.world()) == Ended::act);
    CHECK(f.t - t0 == seconds(60));
    // The PC slept while it waited for another grab: dropped too, before any countdown.
    Fake waited;
    waited.other = [](Time t) { return t < t0 + seconds(100); };
    waited.jump = std::pair{t0 + seconds(50), seconds(3600)};
    CHECK(cli_then::count_down(Action::hibernate, 0, waited.world()) == Ended::dropped);
    CHECK(waited.said.back() == "line: grab: the PC slept meanwhile, or its clock moved: grab won't hibernate it now");
}

TEST_CASE("--then waits while another grab is busy; busy again during the countdown stops it, and the next idle moment counts 60 s again") {
    Fake f;
    // The window busy for the first 100 s, and again from 120 s to 125 s.
    f.other = [](Time t) { return t < t0 + seconds(100) || (t >= t0 + seconds(120) && t < t0 + seconds(125)); };
    CHECK(cli_then::count_down(Action::sleep, 0, f.world()) == Ended::act);
    CHECK(f.t - t0 == seconds(185));
    CHECK(f.count("line: grab: waiting for grab's window to finish") == 2);
    CHECK(f.said.front() == "line: grab: waiting for grab's window to finish");
    CHECK(f.count("line: grab: going to sleep in 1:00; Ctrl+C cancels") == 2);
    CHECK(f.has("finish: stopped: another grab is busy again"));
    CHECK(f.logged_with("waiting for another grab"));
    CHECK(f.logged_with("countdown stopped"));
    CHECK(f.said.back() == "finish: going to sleep now");

    // Ctrl+C while it waits: cancelled, nothing counted down.
    Fake pressed;
    pressed.other = [](Time) { return true; };
    pressed.ctrl_c_at = t0 + seconds(30);
    CHECK(cli_then::count_down(Action::sleep, 0, pressed.world()) == Ended::cancelled);
    CHECK(pressed.said == std::vector<std::string>{"line: grab: waiting for grab's window to finish", "line: grab: cancelled: the PC stays on"});
}

TEST_CASE("--then shutdown is dropped when someone else is signed in, when it would count down or when it would act") {
    Fake at_start;
    at_start.others = [](Time) { return true; };
    CHECK(cli_then::count_down(Action::shutdown, 0, at_start.world()) == Ended::someone_else);
    CHECK(at_start.said.back() == "line: grab: someone else is signed in to this PC, so grab won't shut it down");
    CHECK_FALSE(at_start.has("line: grab: shutting down in 1:00; Ctrl+C cancels"));
    CHECK(at_start.logged.back() == std::vector<std::string>{"dropped", "someone else is signed in"});

    Fake meanwhile;
    meanwhile.others = [](Time t) { return t >= t0 + seconds(30); };
    CHECK(cli_then::count_down(Action::shutdown, 0, meanwhile.world()) == Ended::someone_else);
    CHECK(meanwhile.t - t0 == seconds(60));
    CHECK(meanwhile.said.back() == "finish: someone else is signed in to this PC, so grab won't shut it down");

    // Sleep and hibernate don't end anyone's session: they go ahead.
    Fake sleeping;
    sleeping.others = [](Time) { return true; };
    CHECK(cli_then::count_down(Action::sleep, 0, sleeping.world()) == Ended::act);
}

TEST_CASE("--then: what the command says after the act") {
    CHECK(cli_then::acted_words(Action::sleep, false, false, {}).empty()); // it slept, and woke up
    CHECK(cli_then::acted_words(Action::shutdown, false, false, {}).empty());
    CHECK(cli_then::acted_words(Action::sleep, false, false, "Access is denied.") ==
          "grab: error: Windows didn't let grab put the PC to sleep: Access is denied.");
    CHECK(cli_then::acted_words(Action::hibernate, true, false, {}) == "grab: hibernate not done: GRAB_NO_POWER is set");
    CHECK(cli_then::acted_words(Action::sleep, true, true, {}) == "grab: sleep not done: a debug build never does it");
}

TEST_CASE("the command's Busy: keep-awake with the window's Keep awake only, and let go while a question waits") {
    std::vector<bool> asked; // what the keep-awake request was told
    const auto awake = [&asked](bool on, std::string*) {
        const bool changed = asked.empty() || asked.back() != on;
        asked.push_back(on);
        return changed;
    };
    const std::wstring name = own_mark();
    {
        cli_then::Busy busy(true, name, awake);
        CHECK_FALSE(busy.held());
        busy.hold(true);
        CHECK(busy.held());
        CHECK(asked == std::vector<bool>{true});
#ifdef _WIN32
        CHECK(power::BusyMark(name).other()); // the window sees it busy
#endif
        {
            const cli_then::Asking question(&busy);
            CHECK_FALSE(busy.held());
            CHECK(asked == std::vector<bool>{true, false});
#ifdef _WIN32
            CHECK_FALSE(power::BusyMark(name).other()); // a question doesn't hold the window's end
#endif
        }
        CHECK(busy.held());
        CHECK(asked == std::vector<bool>{true, false, true});
        busy.hold(false);
        CHECK(asked.back() == false);
        {
            // A question while it isn't held leaves it so.
            const cli_then::Asking question(&busy);
            CHECK_FALSE(busy.held());
        }
        CHECK_FALSE(busy.held());
        const cli_then::Asking nobody(nullptr);
    }
#ifdef _WIN32
    CHECK_FALSE(power::BusyMark(name).other()); // gone with it
#endif
    // Keep awake off: the request is never asked for.
    asked.clear();
    {
        cli_then::Busy busy(false, name, awake);
        busy.hold(true);
        CHECK(busy.held());
        busy.hold(false);
    }
    CHECK(asked.empty());
}

TEST_CASE("--then after the run: -n's line only once it described its picks, -n never acts, a sleep during the run drops it") {
    using cli_then::After;
    const auto end = [](bool reached, bool dry_run, bool stopped, bool quit, bool slept) {
        return RunEnd{.reached = reached, .dry_run = dry_run, .stopped = stopped, .quit = quit, .slept = slept};
    };
    CHECK(cli_then::after(end(true, false, false, false, false), false) == After::count_down);
    // -n: the line once the run said what its picks would be; -n itself wins over what the run said.
    CHECK(cli_then::after(end(true, true, false, false, false), false) == After::dry_run_line);
    CHECK(cli_then::after(end(true, false, false, false, false), true) == After::dry_run_line);
    CHECK(cli_then::after(end(false, true, false, false, false), false) == After::nothing);
    CHECK(cli_then::after(end(false, false, false, false, false), true) == After::nothing);
    // Ctrl+C, a quit, or a run that never got to its transfers: nothing, not even the slept line.
    CHECK(cli_then::after(end(true, false, true, false, false), false) == After::nothing);
    CHECK(cli_then::after(end(true, false, false, true, false), false) == After::nothing);
    CHECK(cli_then::after(end(false, false, false, false, false), false) == After::nothing);
    CHECK(cli_then::after(end(true, false, true, false, true), false) == After::nothing);
    CHECK(cli_then::after(end(false, false, false, false, true), false) == After::nothing);
    // The PC slept during the run: said, and nothing more.
    CHECK(cli_then::after(end(true, false, false, false, true), false) == After::slept);
    CHECK(cli_then::after(end(true, false, false, false, true), true) == After::dry_run_line);
    CHECK(cli_then::slept_words(Action::sleep) == "grab: the PC slept during the run, or its clock moved: grab won't put it to sleep now");
    CHECK(cli_then::slept_words(Action::hibernate) ==
          "grab: the PC slept during the run, or its clock moved: grab won't hibernate it now");
    CHECK(cli_then::slept_words(Action::shutdown) == "grab: the PC slept during the run, or its clock moved: grab won't shut it down now");
}

TEST_CASE("--then: the clock watched during the run: steps more than 10 s apart, either way, mean the PC slept") {
    {
        cli_then::SleepWatch w;
        w.step(t0);
        CHECK_FALSE(w.slept());
        for (int i = 1; i <= 100; ++i) w.step(t0 + seconds(i));
        CHECK_FALSE(w.slept());
        w.step(t0 + seconds(110)); // exactly 10 s: not a gap
        CHECK_FALSE(w.slept());
        w.step(t0 + seconds(121)); // 11 s
        CHECK(w.slept());
        w.step(t0 + seconds(122)); // and it stays so
        CHECK(w.slept());
    }
    {
        cli_then::SleepWatch w;
        w.step(t0);
        w.step(t0 + seconds(10) + milliseconds(1));
        CHECK(w.slept());
    }
    {
        // The clock set back.
        cli_then::SleepWatch w;
        w.step(t0);
        w.step(t0 - seconds(10));
        CHECK_FALSE(w.slept());
        w.step(t0 - seconds(21));
        CHECK(w.slept());
    }
    CHECK_FALSE(cli_then::SleepWatch{}.slept()); // never stepped
}

TEST_CASE("--then: GRAB_TEST_COUNTDOWN's length over the setting: 1 to 3600 s, else the setting's") {
    for (const auto setting : {seconds(60), seconds(10), seconds(300)}) {
        CAPTURE(setting.count());
        CHECK(cli_then::countdown_length(setting, std::nullopt) == setting);
        CHECK(cli_then::countdown_length(setting, "5") == seconds(5));
        CHECK(cli_then::countdown_length(setting, "1") == seconds(1));
        CHECK(cli_then::countdown_length(setting, "3600") == seconds(3600));
        CHECK(cli_then::countdown_length(setting, "3601") == seconds(3600));
        CHECK(cli_then::countdown_length(setting, "99999999999") == setting); // out of range: not a number it takes
        for (const char* bad : {"", "0", "-5", "5s", " 5", "five", "5.5"}) {
            CAPTURE(bad);
            CHECK(cli_then::countdown_length(setting, std::string(bad)) == setting);
        }
    }
}

TEST_CASE("--then reads Settings → Transfers' countdown from the configuration's gui.json, as Keep the PC awake") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-then-countdown";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto gui = dir / "gui.json";
    CHECK(cli_then::countdown_setting(gui) == seconds(60)); // no gui.json: the default
    GuiState s;
    s.queue_end_countdown = seconds(15);
    REQUIRE(save_gui_state(gui, s));
    CHECK(cli_then::countdown_setting(gui) == seconds(15)); // as the window saves it
    CHECK(cli_then::countdown_length(cli_then::countdown_setting(gui), std::nullopt) == seconds(15));
    CHECK(cli_then::countdown_length(cli_then::countdown_setting(gui), "3") == seconds(3)); // a debug build's override
    for (const auto& [text, want] : {std::pair{R"({"queueEndCountdown":300})", 300}, std::pair{R"({"queueEndCountdown":10})", 10},
                                     std::pair{R"({"queueEndCountdown":9})", 60}, std::pair{R"({"queueEndCountdown":301})", 60},
                                     std::pair{R"({"queueEndCountdown":3600})", 60}, std::pair{R"({"queueEndCountdown":3601})", 60},
                                     std::pair{R"({"queueEndCountdown":"15"})", 60}, std::pair{R"({"queueEndCountdown":15.5})", 60},
                                     std::pair{R"({"keepAwake":false})", 60}, std::pair{R"({"queueEndCountdown":)", 60},
                                     std::pair{"[15]", 60}}) {
        CAPTURE(text);
        REQUIRE(util::write_file_atomic(gui, text));
        CHECK(cli_then::countdown_setting(gui) == seconds(want)); // can't be read or used: 60 s, quietly
    }
    // Keep the PC awake, read the same way: on unless gui.json says off, and on when it can't be
    // read (as the run took it).
    std::filesystem::remove(gui);
    CHECK(cli_then::keep_awake_setting(gui));
    GuiState off;
    off.keep_awake = false;
    REQUIRE(save_gui_state(gui, off));
    CHECK_FALSE(cli_then::keep_awake_setting(gui)); // as the window saves it
    for (const auto& [text, want] : {std::pair{R"({"keepAwake":false})", false}, std::pair{R"({"keepAwake":true})", true},
                                     std::pair{R"({"queueEndCountdown":300})", true}, std::pair{R"({"keepAwake":)", true},
                                     std::pair{"[false]", true}}) {
        CAPTURE(text);
        REQUIRE(util::write_file_atomic(gui, text));
        CHECK(cli_then::keep_awake_setting(gui) == want);
    }
    std::filesystem::remove_all(dir);
}

TEST_CASE("--then keeps the PC awake while its countdown runs, with the window's Keep the PC awake, and lets go before the act") {
    using Told = std::vector<std::pair<seconds, std::string>>;
    for (const auto& [a, reason] : {std::pair{Action::sleep, "grab is counting down to sleep"},
                                    std::pair{Action::hibernate, "grab is counting down to hibernate"},
                                    std::pair{Action::shutdown, "grab is counting down to shut down"}}) {
        CAPTURE(queue_end::name(a));
        Fake f;
        f.keep = true;
        CHECK(cli_then::count_down(a, 0, f.world()) == Ended::act);
        // On as it starts, off at its end: before count_down returns, so before main.cpp acts.
        CHECK(f.awake == Told{{seconds(0), reason}, {seconds(60), ""}});
    }
    // Keep the PC awake off: nothing held, ever.
    Fake off;
    CHECK(cli_then::count_down(Action::sleep, 0, off.world()) == Ended::act);
    CHECK(off.awake.empty());
    // At 5 minutes, Settings' most: held the whole time.
    Fake most;
    most.keep = true;
    most.length = queue_end::countdown_most;
    CHECK(cli_then::count_down(Action::shutdown, 0, most.world()) == Ended::act);
    CHECK(most.awake == Told{{seconds(0), "grab is counting down to shut down"}, {seconds(300), ""}});
}

TEST_CASE("--then lets the keep-awake request go on Ctrl+C, a drop, someone else signed in, and while another grab is busy") {
    using Told = std::vector<std::pair<seconds, std::string>>;
    const std::string sleep = "grab is counting down to sleep";
    Fake cancelled;
    cancelled.keep = true;
    cancelled.ctrl_c_at = t0 + seconds(30);
    CHECK(cli_then::count_down(Action::sleep, 0, cancelled.world()) == Ended::cancelled);
    CHECK(cancelled.awake == Told{{seconds(0), sleep}, {seconds(30), ""}});

    Fake dropped;
    dropped.keep = true;
    dropped.jump = std::pair{t0 + seconds(20), seconds(3600)}; // the PC slept anyway (the lid, Start)
    CHECK(cli_then::count_down(Action::sleep, 0, dropped.world()) == Ended::dropped);
    CHECK(dropped.awake == Told{{seconds(0), sleep}, {seconds(3620), ""}});

    Fake someone;
    someone.keep = true;
    someone.others = [](Time t) { return t >= t0 + seconds(30); };
    CHECK(cli_then::count_down(Action::shutdown, 0, someone.world()) == Ended::someone_else);
    CHECK(someone.awake == Told{{seconds(0), "grab is counting down to shut down"}, {seconds(60), ""}});
    // Someone else signed in as it would start: it never starts, nothing is held.
    Fake at_start;
    at_start.keep = true;
    at_start.others = [](Time) { return true; };
    CHECK(cli_then::count_down(Action::shutdown, 0, at_start.world()) == Ended::someone_else);
    CHECK(at_start.awake.empty());

    // Waiting for grab's window holds nothing (the window's own request does, while it is busy); busy
    // again during the countdown lets go too; the next countdown holds again.
    Fake waits;
    waits.keep = true;
    waits.other = [](Time t) { return t < t0 + seconds(100) || (t >= t0 + seconds(120) && t < t0 + seconds(125)); };
    CHECK(cli_then::count_down(Action::sleep, 0, waits.world()) == Ended::act);
    CHECK(waits.awake == Told{{seconds(100), sleep}, {seconds(120), ""}, {seconds(125), sleep}, {seconds(185), ""}});
    // Ctrl+C while it waits: nothing was held.
    Fake pressed;
    pressed.keep = true;
    pressed.other = [](Time) { return true; };
    pressed.ctrl_c_at = t0 + seconds(30);
    CHECK(cli_then::count_down(Action::sleep, 0, pressed.world()) == Ended::cancelled);
    CHECK(pressed.awake.empty());
}

TEST_CASE("--then reads Keep the PC awake as each countdown starts, as the length: a change in the window meanwhile counts") {
    using Told = std::vector<std::pair<seconds, std::string>>;
    // Off for the first countdown, switched on in the window while it was busy again.
    Fake f;
    f.keep_at = [](Time t) { return t >= t0 + seconds(110); };
    f.other = [](Time t) { return t >= t0 + seconds(20) && t < t0 + seconds(120); };
    CHECK(cli_then::count_down(Action::hibernate, 0, f.world()) == Ended::act);
    CHECK(f.awake == Told{{seconds(120), "grab is counting down to hibernate"}, {seconds(180), ""}});
    // Switched off during a countdown: that one keeps what it started with.
    Fake g;
    g.keep_at = [](Time t) { return t < t0 + seconds(10); };
    CHECK(cli_then::count_down(Action::sleep, 0, g.world()) == Ended::act);
    CHECK(g.awake == Told{{seconds(0), "grab is counting down to sleep"}, {seconds(60), ""}});
}
