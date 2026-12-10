#include "queue_end.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

using namespace grab;
using queue_end::Action;
using queue_end::Did;
using queue_end::Inputs;
using queue_end::State;
using queue_end::Step;
using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {

const queue_end::Clock::time_point t0 = queue_end::Clock::time_point{} + hours(24 * 365 * 56); // some day in 2026

// Things as they stand: busy or not, and what happened since the last step.
Inputs busy() { return Inputs{.busy = true, .other_busy = false, .ended_by_itself = false, .by_user = false}; }
Inputs idle() { return Inputs{.busy = false, .other_busy = false, .ended_by_itself = false, .by_user = false}; }
Inputs ended() { return Inputs{.busy = false, .other_busy = false, .ended_by_itself = true, .by_user = false}; }
Inputs stopped_by_user() { return Inputs{.busy = false, .other_busy = false, .ended_by_itself = false, .by_user = true}; }
Inputs other_grab() { return Inputs{.busy = false, .other_busy = true, .ended_by_itself = false, .by_user = false}; }

Step started(Action a) { return Step{.did = Did::started, .action = a}; }
Step acted(Action a) { return Step{.did = Did::act, .action = a}; }

// Steps every second from `from` to `to` (both included) with `in`; the steps that weren't nothing.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): from, then to, as every call reads
std::vector<Step> run(State& s, const Inputs& in, queue_end::Clock::time_point from, queue_end::Clock::time_point to) {
    std::vector<Step> out;
    for (auto t = from; t <= to; t += seconds(1)) {
        if (const auto st = queue_end::step(s, in, t); st.did != Did::nothing) out.push_back(st);
    }
    return out;
}

// Armed with `a` at t0 while busy, then a row ended by itself at t0 + 5 s with nothing left: the
// countdown runs from there.
State counting(Action a) {
    State s;
    queue_end::choose(s, a, t0);
    CHECK(queue_end::step(s, busy(), t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(s, ended(), t0 + seconds(5)) == started(a));
    return s;
}

} // namespace

TEST_CASE("queue end: names, words and labels") {
    for (const Action a : {Action::none, Action::close, Action::sleep, Action::hibernate, Action::shutdown}) {
        CAPTURE(queue_end::name(a));
        CHECK(queue_end::parse(queue_end::name(a)) == a);
    }
    CHECK(queue_end::name(Action::shutdown) == "shutdown");
    CHECK_FALSE(queue_end::parse("Sleep"));
    CHECK_FALSE(queue_end::parse("restart"));
    CHECK_FALSE(queue_end::parse(""));
    CHECK(queue_end::label(Action::none) == "Do nothing");
    CHECK(queue_end::label(Action::close) == "Close grab");
    CHECK(queue_end::label(Action::shutdown) == "Shut down");
}

TEST_CASE("queue end: a queue that ends by itself counts down 60 s by the clock, then acts once and is off") {
    State s;
    CHECK(s.action == Action::none); // Do nothing at every start (decision 6)
    queue_end::choose(s, Action::sleep, t0);
    // Busy: nothing.
    CHECK(run(s, busy(), t0 + seconds(1), t0 + seconds(30)).empty());
    // The last row ends by itself: the countdown starts, by the clock.
    CHECK(queue_end::step(s, ended(), t0 + seconds(31)) == started(Action::sleep));
    CHECK(s.countdown == queue_end::Countdown{.action = Action::sleep, .started = t0 + seconds(31), .ends = t0 + seconds(91)});
    CHECK(queue_end::seconds_left(s, t0 + seconds(31)) == 60);
    CHECK(queue_end::seconds_left(s, t0 + seconds(31) + milliseconds(1)) == 60); // rounded up
    CHECK(queue_end::seconds_left(s, t0 + seconds(90) + milliseconds(500)) == 1);
    // Steps that come late (a slow tick, 3 s) still count by the clock, not by their number.
    CHECK(queue_end::step(s, idle(), t0 + seconds(34)) == Step{});
    CHECK(queue_end::step(s, idle(), t0 + seconds(40)) == Step{});
    CHECK(run(s, idle(), t0 + seconds(41), t0 + seconds(90)).empty());
    CHECK(queue_end::step(s, idle(), t0 + seconds(91)) == acted(Action::sleep));
    // Once, then off: back to Do nothing before the act, and the next end does nothing.
    CHECK(s.action == Action::none);
    CHECK_FALSE(s.countdown);
    CHECK_FALSE(queue_end::seconds_left(s, t0 + seconds(91)));
    CHECK(queue_end::step(s, busy(), t0 + seconds(92)) == Step{});
    CHECK(run(s, ended(), t0 + seconds(93), t0 + seconds(400)).empty());
}

TEST_CASE("queue end: the queue busy again stops the countdown and keeps the choice; the next end counts down again") {
    State s = counting(Action::hibernate);
    // A download added (or a Resume, a Retry) 7 s into the countdown.
    CHECK(queue_end::step(s, busy(), t0 + seconds(12)) == Step{.did = Did::stopped, .action = Action::hibernate});
    CHECK(s.action == Action::hibernate);
    CHECK_FALSE(s.countdown);
    // Long past the first countdown's end: nothing acts while it runs.
    CHECK(run(s, busy(), t0 + seconds(13), t0 + seconds(200)).empty());
    // It ends by itself: a new countdown of its own 60 s.
    CHECK(queue_end::step(s, ended(), t0 + seconds(201)) == started(Action::hibernate));
    CHECK(s.countdown == queue_end::Countdown{.action = Action::hibernate, .started = t0 + seconds(201), .ends = t0 + seconds(261)});
    CHECK(run(s, idle(), t0 + seconds(202), t0 + seconds(260)).empty());
    CHECK(queue_end::step(s, idle(), t0 + seconds(261)) == acted(Action::hibernate));
    // Paused by the user meanwhile instead: no countdown until something ends by itself.
    State p = counting(Action::sleep);
    CHECK(queue_end::step(p, busy(), t0 + seconds(6)).did == Did::stopped);
    CHECK(queue_end::step(p, stopped_by_user(), t0 + seconds(7)) == Step{});
    CHECK(run(p, idle(), t0 + seconds(8), t0 + seconds(300)).empty());
    CHECK(p.action == Action::sleep);
}

TEST_CASE("queue end: Cancel stops the countdown and the choice goes back to Do nothing") {
    State s = counting(Action::shutdown);
    CHECK(queue_end::cancel(s));
    CHECK(s.action == Action::none);
    CHECK_FALSE(s.countdown);
    CHECK(run(s, idle(), t0 + seconds(6), t0 + seconds(200)).empty());
    CHECK(run(s, ended(), t0 + seconds(201), t0 + seconds(300)).empty());
    // Without a countdown, Cancel still leaves nothing armed (and says none ran).
    State armed;
    queue_end::choose(armed, Action::sleep, t0);
    CHECK_FALSE(queue_end::cancel(armed));
    CHECK(armed.action == Action::none);
}

TEST_CASE("queue end: Now acts at once and the choice goes back to Do nothing; without a countdown it does nothing") {
    State s = counting(Action::close);
    CHECK(queue_end::now(s) == Action::close);
    CHECK(s.action == Action::none);
    CHECK_FALSE(s.countdown);
    CHECK(run(s, ended(), t0 + seconds(6), t0 + seconds(200)).empty());
    State armed;
    queue_end::choose(armed, Action::sleep, t0);
    CHECK(queue_end::now(armed) == Action::none);
    CHECK(armed.action == Action::sleep); // still armed: Now is the countdown's
}

TEST_CASE("queue end: the user's stops never start it (Pause all, Cancel all, Cancel or Pause on the last row, Clear finished)") {
    State s;
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, busy(), t0 + seconds(1)) == Step{});
    // A row ended by itself earlier, then the user paused (or cancelled) the last one: the queue isn't
    // busy any more, but by the user's hand.
    CHECK(queue_end::step(s, Inputs{.busy = true, .other_busy = false, .ended_by_itself = true, .by_user = false},
                          t0 + seconds(2)) == Step{});
    CHECK(queue_end::step(s, Inputs{.busy = true, .other_busy = false, .ended_by_itself = false, .by_user = true},
                          t0 + seconds(3)) == Step{});
    // The pause lands a moment later (the row stops): still the user's.
    CHECK(run(s, idle(), t0 + seconds(4), t0 + seconds(300)).empty());
    CHECK(s.action == Action::sleep); // the choice stays for the next end
    // Clear finished taking away a failed row that waited for a retry: the same.
    CHECK(queue_end::step(s, stopped_by_user(), t0 + seconds(301)) == Step{});
    CHECK(run(s, idle(), t0 + seconds(302), t0 + seconds(400)).empty());
    // A stop and an end in one step: the user's counts.
    CHECK(queue_end::step(s, Inputs{.busy = false, .other_busy = false, .ended_by_itself = true, .by_user = true},
                          t0 + seconds(401)) == Step{});
    CHECK(run(s, idle(), t0 + seconds(402), t0 + seconds(500)).empty());
    // Resumed, then it ends by itself: the next natural end counts down.
    CHECK(queue_end::step(s, busy(), t0 + seconds(501)) == Step{});
    CHECK(queue_end::step(s, ended(), t0 + seconds(502)) == started(Action::sleep));
    // A user's stop of another row while one still runs: the end by itself after it counts.
    State t;
    queue_end::choose(t, Action::sleep, t0);
    CHECK(queue_end::step(t, Inputs{.busy = true, .other_busy = false, .ended_by_itself = false, .by_user = true},
                          t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(t, ended(), t0 + seconds(2)) == started(Action::sleep));
}

TEST_CASE("queue end: arming with nothing queued waits for a real end; ends from before the choice don't count") {
    State s;
    // Rows ended before anything was chosen: not armed, nothing.
    CHECK(queue_end::step(s, ended(), t0) == Step{});
    queue_end::choose(s, Action::sleep, t0 + seconds(1));
    CHECK_FALSE(s.ended);
    CHECK(run(s, idle(), t0 + seconds(2), t0 + seconds(600)).empty());
    // Downloads added later, ending by themselves.
    CHECK(queue_end::step(s, busy(), t0 + seconds(601)) == Step{});
    CHECK(queue_end::step(s, ended(), t0 + seconds(602)) == started(Action::sleep));
    // Choosing again while armed doesn't forget what ended; from Do nothing it does.
    State a;
    queue_end::choose(a, Action::sleep, t0);
    CHECK(queue_end::step(a, Inputs{.busy = true, .other_busy = false, .ended_by_itself = true, .by_user = false}, t0 + seconds(1)) ==
          Step{});
    queue_end::choose(a, Action::hibernate, t0 + seconds(2));
    CHECK(a.armed_at == t0 + seconds(2));
    CHECK(queue_end::step(a, idle(), t0 + seconds(3)) == started(Action::hibernate));
    State b;
    queue_end::choose(b, Action::sleep, t0);
    CHECK(queue_end::step(b, Inputs{.busy = true, .other_busy = false, .ended_by_itself = true, .by_user = false}, t0 + seconds(1)) ==
          Step{});
    queue_end::choose(b, Action::none, t0 + seconds(2));
    queue_end::choose(b, Action::sleep, t0 + seconds(3));
    CHECK(run(b, idle(), t0 + seconds(4), t0 + seconds(100)).empty());
}

TEST_CASE("queue end: an end seen a step after the queue went idle still counts down") {
    // The worker marks a row done before it says the row ended: one step sees the queue idle with no
    // end yet, the next one the end.
    State s;
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, busy(), t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(s, idle(), t0 + seconds(2)) == Step{});
    CHECK(queue_end::step(s, ended(), t0 + seconds(3)) == started(Action::sleep));
}

TEST_CASE("queue end: a failure still acts; a failure waiting to be tried again holds it while it waits") {
    State s;
    queue_end::choose(s, Action::shutdown, t0);
    // A failed row waiting for its retry: still busy (the window's busy counts the wait).
    CHECK(queue_end::step(s, Inputs{.busy = true, .other_busy = false, .ended_by_itself = true, .by_user = false}, t0 + seconds(1)) ==
          Step{});
    CHECK(run(s, busy(), t0 + seconds(2), t0 + seconds(300)).empty());
    // Its last try failed too: the queue ended by itself, with a failure.
    CHECK(queue_end::step(s, ended(), t0 + seconds(301)) == started(Action::shutdown));
    CHECK(run(s, idle(), t0 + seconds(302), t0 + seconds(361)) == std::vector<Step>{acted(Action::shutdown)});
}

TEST_CASE("queue end: another grab busy holds the end, and the countdown, until it isn't") {
    State s;
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, busy(), t0 + seconds(1)) == Step{});
    // This window's queue ended by itself while a `grab` command still downloads.
    CHECK(queue_end::step(s, Inputs{.busy = false, .other_busy = true, .ended_by_itself = true, .by_user = false}, t0 + seconds(2)) ==
          Step{});
    CHECK(run(s, other_grab(), t0 + seconds(3), t0 + seconds(500)).empty());
    // The command ends: the countdown starts.
    CHECK(queue_end::step(s, idle(), t0 + seconds(501)) == started(Action::sleep));
    // Another one starts during the countdown: stopped, the choice kept, and counted again after it.
    CHECK(queue_end::step(s, other_grab(), t0 + seconds(510)) == Step{.did = Did::stopped, .action = Action::sleep});
    CHECK(run(s, other_grab(), t0 + seconds(511), t0 + seconds(700)).empty());
    CHECK(queue_end::step(s, idle(), t0 + seconds(701)) == started(Action::sleep));
    CHECK(run(s, idle(), t0 + seconds(702), t0 + seconds(761)) == std::vector<Step>{acted(Action::sleep)});
}

TEST_CASE("queue end: never late: a step more than 10 s after the last drops the countdown and the choice") {
    for (const auto late : {seconds(11), seconds(60), std::chrono::duration_cast<seconds>(hours(8))}) {
        CAPTURE(late.count());
        State s = counting(Action::sleep);
        CHECK(queue_end::step(s, idle(), t0 + seconds(10)) == Step{});
        // The PC slept by someone's hand (or grab stood still), and woke `late` after the last step.
        CHECK(queue_end::step(s, idle(), t0 + seconds(10) + late) == Step{.did = Did::dropped, .action = Action::sleep});
        CHECK(s.action == Action::none);
        CHECK_FALSE(s.countdown);
        CHECK(run(s, idle(), t0 + seconds(11) + late, t0 + seconds(300) + late).empty());
        CHECK(run(s, ended(), t0 + seconds(301) + late, t0 + seconds(400) + late).empty());
    }
    // Busy on waking makes no difference: dropped, never stopped and counted again.
    State b = counting(Action::hibernate);
    CHECK(queue_end::step(b, busy(), t0 + seconds(30)) == Step{.did = Did::dropped, .action = Action::hibernate});
    CHECK(b.action == Action::none);
    // Exactly 10 s is a slow tick, not a sleep.
    State e = counting(Action::sleep);
    CHECK(queue_end::step(e, idle(), t0 + seconds(15)) == Step{});
    CHECK(e.countdown);
    // A clock set back by more than that drops it too: the safe side.
    State back = counting(Action::shutdown);
    CHECK(queue_end::step(back, idle(), t0 + seconds(5) - seconds(11)) == Step{.did = Did::dropped, .action = Action::shutdown});
    CHECK(back.action == Action::none);
    // Without a countdown a gap drops the choice too: armed at 23:00, the PC put to sleep by hand mid-
    // download, and the rows that fail on waking (their sessions gone) must not act.
    State armed;
    queue_end::choose(armed, Action::sleep, t0);
    CHECK(queue_end::step(armed, busy(), t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(armed, busy(), t0 + hours(8)) == Step{.did = Did::dropped, .action = Action::sleep});
    CHECK(armed.action == Action::none);
    CHECK_FALSE(armed.countdown);
    CHECK(run(armed, ended(), t0 + hours(8) + seconds(1), t0 + hours(8) + seconds(200)).empty());
    // Exactly 10 s while armed is still a slow tick.
    State slow;
    queue_end::choose(slow, Action::shutdown, t0);
    CHECK(queue_end::step(slow, busy(), t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(slow, busy(), t0 + seconds(11)) == Step{});
    CHECK(slow.action == Action::shutdown);
    // Nothing armed: a gap has nothing to drop.
    State none;
    CHECK(queue_end::step(none, idle(), t0) == Step{});
    CHECK(queue_end::step(none, idle(), t0 + hours(8)) == Step{});
}

TEST_CASE("queue end: Windows' notice that the PC is going to sleep drops a countdown and the choice") {
    State s = counting(Action::sleep);
    CHECK(queue_end::suspended(s));
    CHECK(s.action == Action::none);
    CHECK(run(s, idle(), t0 + seconds(6), t0 + seconds(200)).empty());
    // Armed with no countdown yet: dropped too, so rows failing after the wake don't act.
    State armed;
    queue_end::choose(armed, Action::sleep, t0);
    CHECK(queue_end::suspended(armed));
    CHECK(armed.action == Action::none);
    CHECK(run(armed, ended(), t0 + seconds(1), t0 + seconds(200)).empty());
    State none;
    CHECK_FALSE(queue_end::suspended(none)); // nothing armed: nothing to drop
}

TEST_CASE("queue end: another choice during the countdown takes its place; Do nothing stops it") {
    State s = counting(Action::sleep);
    queue_end::choose(s, Action::hibernate, t0 + seconds(20));
    CHECK(s.countdown == queue_end::Countdown{.action = Action::hibernate, .started = t0 + seconds(5), .ends = t0 + seconds(65)});
    CHECK(run(s, idle(), t0 + seconds(6), t0 + seconds(65)) == std::vector<Step>{acted(Action::hibernate)});
    State n = counting(Action::sleep);
    queue_end::choose(n, Action::none, t0 + seconds(20));
    CHECK(n.action == Action::none);
    CHECK_FALSE(n.countdown);
}

TEST_CASE("queue end: the countdown's length is the state's (GRAB_TEST_COUNTDOWN in debug builds)") {
    State s;
    s.length = seconds(5);
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, ended(), t0 + seconds(1)) == started(Action::sleep));
    CHECK(queue_end::seconds_left(s, t0 + seconds(1)) == 5);
    CHECK(run(s, idle(), t0 + seconds(2), t0 + seconds(6)) == std::vector<Step>{acted(Action::sleep)});
}

TEST_CASE("queue end: the time left in the window's style, at Settings' least and most countdown too") {
    CHECK(queue_end::countdown_least == seconds(10));
    CHECK(queue_end::countdown_most == seconds(300)); // 5 minutes (GRAB_TEST_COUNTDOWN goes to an hour)
    CHECK(queue_end::time_left(300) == "5:00");
    CHECK(queue_end::time_left(299) == "4:59");
    CHECK(queue_end::time_left(0) == "0:00");
    CHECK(queue_end::time_left(9) == "0:09");
    CHECK(queue_end::time_left(10) == "0:10");
    CHECK(queue_end::time_left(59) == "0:59");
    CHECK(queue_end::time_left(60) == "1:00");
    CHECK(queue_end::time_left(3599) == "59:59");
    CHECK(queue_end::time_left(3600) == "1:00:00");
    // The tray tip, the notification and the tray menu at a 10 s countdown, at 5 minutes and at an hour.
    CHECK(queue_end::tip("grab", Action::sleep, Action::sleep, 10) == "grab: going to sleep in 0:10");
    CHECK(queue_end::tip("grab", Action::sleep, Action::sleep, 300) == "grab: going to sleep in 5:00");
    CHECK(queue_end::going(Action::shutdown, 300) == "the PC shuts down in 5:00");
    CHECK(queue_end::tip("grab", Action::sleep, Action::sleep, 3600) == "grab: going to sleep in 1:00:00");
    CHECK(queue_end::tip("grab", Action::close, Action::close, 3600) == "grab: closing in 1:00:00");
    CHECK(queue_end::going(Action::shutdown, 10) == "the PC shuts down in 0:10");
    CHECK(queue_end::going(Action::hibernate, 3600) == "the PC hibernates in 1:00:00");
    CHECK(queue_end::going(Action::close, 3600) == "grab closes in 1:00:00");
    CHECK(queue_end::cancel_words(Action::sleep) == "Cancel sleep"); // the menu has no time in it
    CHECK(queue_end::now_words(Action::hibernate) == "Hibernate now");
}

TEST_CASE("queue end: a countdown going keeps its length when the next one's changes (Settings meanwhile)") {
    State s;
    s.length = seconds(3600);
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, ended(), t0 + seconds(1)) == started(Action::sleep));
    s.length = seconds(10); // Settings → Transfers changed during it
    CHECK((s.countdown && s.countdown->length() == seconds(3600))); // the window's "of"
    CHECK(queue_end::seconds_left(s, t0 + seconds(2)) == 3599);
    CHECK(run(s, idle(), t0 + seconds(2), t0 + seconds(30)).empty());
    CHECK(queue_end::seconds_left(s, t0 + seconds(30)) == 3571);
    // The next countdown is the new length.
    CHECK(queue_end::cancel(s));
    queue_end::choose(s, Action::sleep, t0 + seconds(31));
    CHECK(queue_end::step(s, ended(), t0 + seconds(32)) == started(Action::sleep));
    CHECK(queue_end::seconds_left(s, t0 + seconds(32)) == 10);
    CHECK((s.countdown && s.countdown->length() == seconds(10)));
}

TEST_CASE("queue end: the tray tip, the countdown's words and the summary") {
    CHECK(queue_end::tip("grab: 2 downloading, 43%", Action::sleep, std::nullopt, 0) == "grab: 2 downloading, 43%; then sleep");
    CHECK(queue_end::tip("grab", Action::shutdown, std::nullopt, 0) == "grab: then shut down");
    CHECK(queue_end::tip("grab: 1 moving", Action::none, std::nullopt, 0) == "grab: 1 moving");
    CHECK(queue_end::tip("grab", Action::close, std::nullopt, 0) == "grab: then close");
    CHECK(queue_end::tip("grab", Action::sleep, Action::sleep, 45) == "grab: going to sleep in 0:45");
    CHECK(queue_end::tip("grab: 1 paused", Action::hibernate, Action::hibernate, 3) == "grab: going to hibernate in 0:03");
    CHECK(queue_end::tip("grab", Action::shutdown, Action::shutdown, 60) == "grab: shutting down in 1:00");
    CHECK(queue_end::tip("grab", Action::close, Action::close, 1) == "grab: closing in 0:01");
    CHECK(queue_end::cancel_words(Action::sleep) == "Cancel sleep");
    CHECK(queue_end::now_words(Action::sleep) == "Sleep now");
    CHECK(queue_end::now_words(Action::shutdown) == "Shut down now");
    CHECK(queue_end::cancel_words(Action::close) == "Cancel closing");
    CHECK(queue_end::going(Action::sleep, 60) == "the PC goes to sleep in 1:00");
    CHECK(queue_end::going(Action::close, 5) == "grab closes in 0:05");
    CHECK(queue_end::going(Action::hibernate, 60) == "the PC hibernates in 1:00");
    CHECK(queue_end::going(Action::shutdown, 60) == "the PC shuts down in 1:00");
    CHECK(queue_end::refused_words(Action::sleep, "Access is denied.") == "Windows didn't let grab put the PC to sleep: Access is denied.");
    CHECK(queue_end::refused_words(Action::hibernate, "") == "Windows didn't let grab hibernate the PC.");
    CHECK(queue_end::refused_words(Action::shutdown, "x") == "Windows didn't let grab shut down the PC: x.");
    using queue_end::Summary;
    CHECK(queue_end::summary_words(Summary{.downloaded = 12, .uploaded = 0, .failed = 1, .streaming = false, .waiting_answer = 0}) ==
          "The queue is done. 12 downloaded, 1 failed.");
    CHECK(queue_end::summary_words(Summary{}) == "The queue is done.");
    CHECK(queue_end::summary_words(Summary{.downloaded = 0, .uploaded = 2, .failed = 0, .streaming = false, .waiting_answer = 0}) ==
          "The queue is done. 2 uploaded.");
    CHECK(queue_end::notes(Summary{}).empty());
    CHECK(queue_end::notes(Summary{.downloaded = 0, .uploaded = 0, .failed = 0, .streaming = true, .waiting_answer = 1}) ==
          std::vector<std::string>{"Play is still streaming.", "1 download waits for your answer."});
    CHECK(queue_end::notes(Summary{.downloaded = 0, .uploaded = 0, .failed = 0, .streaming = false, .waiting_answer = 3}) ==
          std::vector<std::string>{"3 downloads wait for your answer."});
}

TEST_CASE("queue end: a row that ends paused with a question counts as an end by itself (decision 5)") {
    // The worker and the mover feed a row paused with a question (a file there that differs, a Move's
    // name taken) as ended_by_itself: a question at 3 am doesn't keep the PC on, and the row waits
    // paused in the morning. The user's own Pause is a stop by the user, which doesn't count down.
    State s;
    queue_end::choose(s, Action::sleep, t0);
    CHECK(queue_end::step(s, busy(), t0 + seconds(1)) == Step{});
    CHECK(queue_end::step(s, ended(), t0 + seconds(2)) == started(Action::sleep));
    State p;
    queue_end::choose(p, Action::sleep, t0);
    CHECK(queue_end::step(p, busy(), t0 + seconds(1)) == Step{});
    CHECK(run(p, stopped_by_user(), t0 + seconds(2), t0 + seconds(100)).empty());
}
