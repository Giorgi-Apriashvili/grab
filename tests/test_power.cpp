#include "power.hpp"
#include "queue_end.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace grab;
using power::Caps;
using power::Offer;
using queue_end::Action;

namespace {

// This PC (2026-12-04): sleep (S3) and hibernate, the right to them, nobody else signed in.
Caps desktop() {
    return Caps{.sleep_states = true,
                .modern_standby = false,
                .hibernate_state = true,
                .hiber_file = true,
                .privilege = true,
                .others = false,
                .shutdown = true};
}

const Offer ready{.offered = true, .ready = true, .why = {}};

} // namespace

TEST_CASE("power: what the PC can do becomes the choices shown") {
    CHECK(power::offers(desktop()) == power::Offers{.sleep = ready, .hibernate = ready, .shutdown = ready});

    // Modern Standby, no S3: no Sleep, with the reason in its place.
    Caps standby = desktop();
    standby.sleep_states = false;
    standby.modern_standby = true;
    const auto s = power::offers(standby);
    CHECK(s.sleep == Offer{.offered = false, .ready = false, .why = std::string(power::standby_words)});
    CHECK(s.hibernate == ready);
    CHECK(s.shutdown == ready);
    // No sleep state at all (and not Modern Standby).
    Caps none = desktop();
    none.sleep_states = false;
    CHECK(power::offers(none).sleep.why == power::no_sleep_words);

    // A hibernate state but hibernation off (no file): no Hibernate.
    Caps off = desktop();
    off.hiber_file = false;
    CHECK(power::offers(off).hibernate == Offer{.offered = false, .ready = false, .why = std::string(power::hibernation_off_words)});
    Caps no_s4 = desktop();
    no_s4.hibernate_state = false;
    CHECK(power::offers(no_s4).hibernate.why == power::no_hibernate_words);
    CHECK_FALSE(power::offers(no_s4).hibernate.offered);

    // No right to it: only Do nothing and Close grab.
    Caps no_right = desktop();
    no_right.privilege = false;
    const auto r = power::offers(no_right);
    for (const Action a : {Action::sleep, Action::hibernate, Action::shutdown}) {
        CAPTURE(queue_end::name(a));
        CHECK(power::offer(r, a) == Offer{.offered = false, .ready = false, .why = std::string(power::no_right_words)});
    }
    CHECK(power::offer(r, Action::close) == ready);
    CHECK(power::offer(r, Action::none) == ready);

    // Someone else signed in: Shut down shown greyed, with why; Sleep and Hibernate stay.
    Caps others = desktop();
    others.others = true;
    const auto o = power::offers(others);
    CHECK(o.shutdown == Offer{.offered = true, .ready = false, .why = std::string(power::someone_else_words)});
    CHECK(o.sleep == ready);
    CHECK(o.hibernate == ready);
}

TEST_CASE("power: GRAB_TEST_POWER_CAPS's list fills the caps") {
    CHECK(power::test_caps("sleep,hibernate,shutdown") == desktop());
    const auto nothing = power::offers(power::test_caps(""));
    CHECK_FALSE(nothing.sleep.offered);
    CHECK_FALSE(nothing.hibernate.offered);
    CHECK_FALSE(nothing.shutdown.offered);
    CHECK(nothing.shutdown.why == power::no_shutdown_words);
    const auto sleep_only = power::offers(power::test_caps(" sleep "));
    CHECK(sleep_only.sleep == ready);
    CHECK_FALSE(sleep_only.hibernate.offered);
    CHECK_FALSE(sleep_only.shutdown.offered);
    CHECK(power::offers(power::test_caps("standby,hibernate,shutdown")).sleep.why == power::standby_words);
    CHECK(power::offers(power::test_caps("sleep,shutdown,others")).shutdown ==
          Offer{.offered = true, .ready = false, .why = std::string(power::someone_else_words)});
    CHECK(power::offers(power::test_caps("sleep,hibernate,shutdown,noright")).sleep.why == power::no_right_words);
    CHECK(power::test_caps("sleep,reboot,lock") == power::test_caps("sleep"));
}

TEST_CASE("power: a debug build never acts, and GRAB_NO_POWER stops any build") {
    using power::Way;
    using power::way;
    const std::optional<std::string> unset;
    // Debug builds: the test file when GRAB_TEST_POWER names one, else grab.log; never the act,
    // whatever GRAB_NO_POWER says.
    for (const auto& no_power : {unset, std::optional<std::string>("1"), std::optional<std::string>("0"),
                                 std::optional<std::string>("")}) {
        CHECK(way({.debug = true, .no_power = no_power, .test_power = std::string("C:\\t\\power.txt")}) == Way::test_file);
        CHECK(way({.debug = true, .no_power = no_power, .test_power = unset}) == Way::log_only);
        CHECK(way({.debug = true, .no_power = no_power, .test_power = std::string()}) == Way::log_only);
    }
    // Release builds: GRAB_NO_POWER (any value but "" and "0") writes the log's line instead; the test
    // file isn't theirs.
    CHECK(way({.debug = false, .no_power = std::string("1"), .test_power = unset}) == Way::log_only);
    CHECK(way({.debug = false, .no_power = std::string("yes"), .test_power = std::string("C:\\t\\power.txt")}) == Way::log_only);
    CHECK(way({.debug = false, .no_power = unset, .test_power = std::string("C:\\t\\power.txt")}) == Way::act);
    CHECK(way({.debug = false, .no_power = std::string("0"), .test_power = unset}) == Way::act);
    CHECK(way({.debug = false, .no_power = std::string(), .test_power = unset}) == Way::act);
    CHECK(power::no_power(std::string("1")));
    CHECK(power::no_power(std::string("true")));
    CHECK_FALSE(power::no_power(std::string("0")));
    CHECK_FALSE(power::no_power(std::string()));
    CHECK_FALSE(power::no_power(unset));
}

TEST_CASE("power: the test file's line names the action and the local time") {
    std::tm tm{};
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 11;
    tm.tm_mday = 4;
    tm.tm_hour = 23;
    tm.tm_min = 10;
    tm.tm_sec = 5;
    tm.tm_isdst = -1;
    const auto when = queue_end::Clock::from_time_t(std::mktime(&tm));
    CHECK(power::test_line(Action::sleep, when) == "sleep 2026-12-04T23:10:05");
    CHECK(power::test_line(Action::shutdown, when + std::chrono::milliseconds(999)) == "shutdown 2026-12-04T23:10:05");
}

#ifdef _WIN32
TEST_CASE("power: Local\\grab-busy shows another grab busy, and only while it is") {
    // A name of this test's own, never the real Local\grab-busy: a test run must not hold another
    // grab's queue end.
    static std::atomic<int> n{0};
    const std::wstring name = std::format(L"Local\\grab-busy-test-{}-{}", GetCurrentProcessId(), ++n);
    power::BusyMark window(name);
    power::BusyMark command(name);
    CHECK_FALSE(window.other());
    CHECK_FALSE(command.other());
    command.hold(true);
    CHECK(command.held());
    CHECK(window.other());
    CHECK_FALSE(command.other()); // its own isn't another's (and it is asked only while not held)
    command.hold(true);           // again: still one handle
    window.hold(true);            // both busy: neither asks
    command.hold(false);
    CHECK_FALSE(command.held());
    CHECK(command.other()); // the window still is
    window.hold(false);
    CHECK_FALSE(command.other());
    CHECK_FALSE(window.other());
    {
        // A grab that ends (or crashes) takes its handle with it.
        power::BusyMark gone(name);
        gone.hold(true);
        CHECK(window.other());
    }
    CHECK_FALSE(window.other());
}
#endif

TEST_CASE("power: keep-awake starts off, and turning it off again changes nothing") {
    power::KeepAwake k;
    CHECK_FALSE(k.on());
    CHECK_FALSE(k.set(false));
    CHECK_FALSE(k.on());
}

TEST_CASE("power: why grab keeps the PC awake: busy, or a queue-end countdown running, only with Keep the PC awake on") {
    using std::nullopt;
    CHECK(util::to_utf8(power::awake_reason(true, true, nullopt)) == "grab is downloading");
    CHECK(power::awake_reason(true, false, nullopt).empty());
    // A countdown: its action's words (Windows shows them in powercfg /requests).
    CHECK(util::to_utf8(power::awake_reason(true, false, Action::close)) == "grab is counting down to close");
    CHECK(util::to_utf8(power::awake_reason(true, false, Action::sleep)) == "grab is counting down to sleep");
    CHECK(util::to_utf8(power::awake_reason(true, false, Action::hibernate)) == "grab is counting down to hibernate");
    CHECK(util::to_utf8(power::awake_reason(true, false, Action::shutdown)) == "grab is counting down to shut down");
    CHECK(power::awake_reason(true, false, Action::none).empty());
    // Busy goes first (a countdown runs only while grab isn't busy anyway).
    CHECK(util::to_utf8(power::awake_reason(true, true, Action::sleep)) == "grab is downloading");
    // Keep the PC awake off: nothing, busy or counting down.
    for (const bool busy : {false, true}) {
        for (const auto counting : {std::optional<Action>(), std::optional(Action::close), std::optional(Action::sleep),
                                    std::optional(Action::hibernate), std::optional(Action::shutdown)}) {
            CHECK(power::awake_reason(false, busy, counting).empty());
        }
    }
    CHECK(util::to_utf8(power::busy_reason) == "grab is downloading");
}

TEST_CASE("power: the keep-awake request follows one reason at a time, the new one on before the old one off") {
    // What the requests were told, in order, and which are on after each.
    std::vector<std::pair<std::wstring, bool>> told;
    std::set<std::wstring> on;
    bool fail = false;
    std::vector<std::size_t> held_at_each; // how many were on right after each call
    const auto request = [&](const std::wstring& reason, bool turn_on, std::string* failed) {
        told.emplace_back(reason, turn_on);
        if (turn_on && fail) {
            if (failed != nullptr) *failed = "Access is denied.";
            return false;
        }
        const bool changed = turn_on ? on.insert(reason).second : on.erase(reason) > 0;
        held_at_each.push_back(on.size());
        return changed;
    };
    const std::wstring busy(power::busy_reason);
    const std::wstring sleep = power::awake_reason(true, false, Action::sleep);
    const std::wstring hibernate = power::awake_reason(true, false, Action::hibernate);
    {
        power::KeepAwakeFor k(request);
        CHECK(k.reason().empty());
        k.follow({}); // nothing to let go
        CHECK(told.empty());
        // The window: downloads, then the queue ends into its countdown, busy again, the countdown again,
        // another action chosen during it, Cancel.
        k.follow(busy);
        k.follow(busy); // the same reason: nothing told
        k.follow(sleep);
        k.follow(busy);
        k.follow(sleep);
        k.follow(hibernate);
        CHECK(k.reason() == hibernate);
        k.follow({});
        CHECK(k.reason().empty());
        CHECK(told == std::vector<std::pair<std::wstring, bool>>{{busy, true},  {sleep, true},     {busy, false}, {busy, true},
                                                                  {sleep, false}, {sleep, true},    {busy, false}, {hibernate, true},
                                                                  {sleep, false}, {hibernate, false}});
        // Never a moment with none between two reasons: only the last call let the PC go.
        REQUIRE_FALSE(held_at_each.empty());
        CHECK(held_at_each.back() == 0);
        CHECK(std::ranges::count(held_at_each, std::size_t{0}) == 1);
        CHECK(on.empty());

        // Turning one on fails: nothing is held (the old one goes anyway), and the next change tries again.
        told.clear();
        k.follow(busy);
        fail = true;
        k.follow(sleep);
        CHECK(on.empty());
        fail = false;
        k.follow(busy);
        CHECK(on == std::set<std::wstring>{busy});
        CHECK(told == std::vector<std::pair<std::wstring, bool>>{{busy, true}, {sleep, true}, {busy, false}, {busy, true}, {sleep, false}});
        told.clear();
        k.follow(sleep);
    }
    // Gone: it let go.
    CHECK(on.empty());
    CHECK(told == std::vector<std::pair<std::wstring, bool>>{{sleep, true}, {busy, false}, {sleep, false}});
}
