#include "auto_retry.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <vector>

using namespace grab;
using auto_retry::End;
using std::chrono::minutes;
using std::chrono::seconds;

namespace {

// Its wait, or a blank one when it has none (CHECK(s.waiting(id)) says which).
auto_retry::Waiting wait_of(const auto_retry::Schedule& s, int id) {
    return s.waiting(id).value_or(auto_retry::Waiting{});
}

auto_retry::Schedule on(int times = 3, int gap = 5) {
    auto_retry::Schedule s;
    s.set(auto_retry::Settings{.on = true, .times = times, .minutes = gap});
    return s;
}

} // namespace

TEST_CASE("auto-retry: off by default, and only a failure by the connection waits") {
    const auto t0 = auto_retry::Clock::now();
    auto_retry::Schedule off;
    CHECK_FALSE(off.settings().on);
    CHECK_FALSE(off.ended(1, "Main", End::connection, t0)); // off: nothing waits
    CHECK_FALSE(off.any());

    auto s = on();
    // Never a failure for good (a refused login, a host key, a full disk, a file gone), a stop
    // (paused, cancelled) or one that got through.
    for (const End end : {End::other, End::stopped, End::done}) {
        CHECK_FALSE(s.ended(1, "Main", end, t0));
        CHECK_FALSE(s.waiting(1));
    }
    REQUIRE(s.ended(1, "Main", End::connection, t0));
    REQUIRE(s.waiting(1));
    CHECK(wait_of(s, 1) == auto_retry::Waiting{.at = t0 + minutes(5), .next = 1, .of = 3});
}

TEST_CASE("auto-retry: the gap, the number of tries, and the end after them") {
    const auto t0 = auto_retry::Clock::now();
    auto s = on(2, 1);
    REQUIRE(s.ended(7, "Main", End::connection, t0));
    CHECK(s.due(t0 + seconds(59)).empty()); // not before the gap
    CHECK(s.due(t0 + minutes(1)) == std::vector<int>{7});
    CHECK_FALSE(s.waiting(7)); // its try runs
    CHECK(s.due(t0 + minutes(1)).empty()); // taken once
    // Out of reach again: the 2nd and last try a minute later.
    REQUIRE(s.ended(7, "Main", End::connection, t0 + minutes(2)));
    CHECK(wait_of(s, 7).next == 2);
    CHECK(wait_of(s, 7).at == t0 + minutes(3));
    CHECK(s.due(t0 + minutes(3)) == std::vector<int>{7});
    // Never more than the tries set: the row stays Failed.
    CHECK_FALSE(s.ended(7, "Main", End::connection, t0 + minutes(4)));
    CHECK_FALSE(s.any());
}

TEST_CASE("auto-retry: settings are kept in range, at least a minute apart") {
    const auto low = auto_retry::clamped(auto_retry::Settings{.on = true, .times = 0, .minutes = 0});
    CHECK(low.times == auto_retry::min_times);
    CHECK(low.minutes == auto_retry::min_minutes);
    CHECK(auto_retry::min_minutes >= 1);
    const auto high = auto_retry::clamped(auto_retry::Settings{.on = true, .times = 99, .minutes = 999});
    CHECK(high.times == auto_retry::max_times);
    CHECK(high.minutes == auto_retry::max_minutes);
    // A gap of 0 asked for still waits a minute.
    const auto t0 = auto_retry::Clock::now();
    auto s = on(3, 0);
    REQUIRE(s.ended(1, "Main", End::connection, t0));
    CHECK(wait_of(s, 1).at == t0 + minutes(1));
}

TEST_CASE("auto-retry: one try at a time on a server; the others wait for its outcome") {
    const auto t0 = auto_retry::Clock::now();
    auto s = on(3, 5);
    for (const int id : {3, 1, 2}) REQUIRE(s.ended(id, "Main", End::connection, t0));
    REQUIRE(s.ended(9, "Box", End::connection, t0));
    // One per server, the lowest id among those due together.
    CHECK(s.due(t0 + minutes(5)) == std::vector<int>{1, 9});
    CHECK(s.due(t0 + minutes(6)).empty()); // Main's try runs: 2 and 3 wait
    // Main still out of reach: 2 and 3 wait another round with it, not counted as tries of theirs.
    REQUIRE(s.ended(1, "Main", End::connection, t0 + minutes(7)));
    CHECK(wait_of(s, 2).at == t0 + minutes(12));
    CHECK(wait_of(s, 2).next == 1);
    CHECK(wait_of(s, 1).next == 2);
    CHECK(s.due(t0 + minutes(11)).empty());
    CHECK(s.due(t0 + minutes(12)) == std::vector<int>{1});
    // Through: those waiting on Main go at once, together, each counting a try.
    CHECK_FALSE(s.ended(1, "Main", End::done, t0 + minutes(13)));
    CHECK(s.due(t0 + minutes(13)) == std::vector<int>{2, 3});
    CHECK_FALSE(s.waiting(2));
}

TEST_CASE("auto-retry: a try answered otherwise (a refused login) ends every wait on its server") {
    const auto t0 = auto_retry::Clock::now();
    auto s = on(3, 1);
    for (const int id : {1, 2, 3}) REQUIRE(s.ended(id, "Main", End::connection, t0));
    REQUIRE(s.ended(4, "Box", End::connection, t0));
    CHECK(s.due(t0 + minutes(1)) == std::vector<int>{1, 4});
    // Main refused the login: no other transfer there tries again by itself, so a wrong password
    // is never repeated (fail2ban).
    CHECK_FALSE(s.ended(1, "Main", End::other, t0 + minutes(2)));
    CHECK_FALSE(s.waiting(2));
    CHECK_FALSE(s.waiting(3));
    CHECK(s.due(t0 + minutes(30)).empty());
    // Box's own try is untouched.
    REQUIRE(s.ended(4, "Box", End::connection, t0 + minutes(2)));
    CHECK(s.waiting(4));
}

TEST_CASE("auto-retry: a folder's try that got through, failing only on older files, releases the others") {
    const auto t0 = auto_retry::Clock::now();
    auto s = on(3, 5);
    for (const int id : {1, 2, 3}) REQUIRE(s.ended(id, "Main", End::connection, t0));
    CHECK(s.due(t0 + minutes(5)) == std::vector<int>{1});
    // Folder 1's files that failed by their connection came; one gone before still fails it.
    CHECK_FALSE(s.ended(1, "Main", End::reached, t0 + minutes(6)));
    CHECK_FALSE(s.waiting(1)); // not tried again itself
    CHECK(s.due(t0 + minutes(6)) == std::vector<int>{2, 3}); // the server answered: at once
}

TEST_CASE("auto-retry: a stop, Stop and switching it off end the waits; fewer tries end those spent") {
    const auto t0 = auto_retry::Clock::now();
    auto s = on(3, 1);
    REQUIRE(s.ended(1, "Main", End::connection, t0));
    REQUIRE(s.ended(2, "Main", End::connection, t0));
    CHECK(s.due(t0 + minutes(1)) == std::vector<int>{1});
    // Paused or cancelled while its try ran: forgotten; the next due one goes as a new try.
    CHECK_FALSE(s.ended(1, "Main", End::stopped, t0 + minutes(1)));
    CHECK(s.due(t0 + minutes(1)) == std::vector<int>{2});
    REQUIRE(s.ended(2, "Main", End::connection, t0 + minutes(2)));
    s.forget(2); // Stop on its row
    CHECK_FALSE(s.any());

    REQUIRE(s.ended(5, "Main", End::connection, t0));
    CHECK(s.due(t0 + minutes(1)) == std::vector<int>{5});
    REQUIRE(s.ended(5, "Main", End::connection, t0 + minutes(1)));
    CHECK(wait_of(s, 5).next == 2);
    s.set(auto_retry::Settings{.on = true, .times = 1, .minutes = 1}); // it had its one try already
    CHECK_FALSE(s.waiting(5));

    REQUIRE(s.ended(6, "Main", End::connection, t0));
    s.set(auto_retry::Settings{.on = false, .times = 3, .minutes = 1});
    CHECK_FALSE(s.any());
}
