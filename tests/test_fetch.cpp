#include "conn_budget.hpp"
#include "fetch.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;

constexpr std::uint64_t MiB = std::uint64_t{1} << 20;

TEST_CASE("connection budgets: known limits, overrides, learned values") {
    CHECK(budget::is_storage_box("u443987-sub1.your-storagebox.de"));
    CHECK(budget::is_storage_box("U1.YOUR-STORAGEBOX.DE"));
    CHECK_FALSE(budget::is_storage_box("65.21.224.123"));
    CHECK(budget::default_budget("u1.your-storagebox.de") == 14);
    CHECK(budget::default_budget("example.com") == 12);
    CHECK(budget::effective_budget(std::nullopt, 12, std::nullopt) == 12);
    CHECK(budget::effective_budget(std::nullopt, 12, 7) == 7);
    CHECK(budget::effective_budget(std::nullopt, 8, 20) == 8); // learning only lowers
    // A written number is the ceiling, a lower learned limit applies under it (LIMITS.md decision 1).
    CHECK(budget::effective_budget(16, 8, std::nullopt) == 16);
    CHECK(budget::effective_budget(16, 8, 3) == 3);
    CHECK(budget::effective_budget(3, 12, 1) == 1); // the TODO case: written 3, the server takes 1
    CHECK(budget::effective_budget(3, 12, 9) == 3); // a learned limit above the ceiling is ignored
    CHECK(budget::effective_budget(0, 12, 5) == 5); // no written number: automatic
    CHECK(budget::ceiling(std::nullopt, 14) == 14);
    CHECK(budget::ceiling(3, 14) == 3);
    CHECK(budget::ceiling(0, 12) == 12);
}

TEST_CASE("a server pool shares its budget fairly and staggers starts") {
    budget::ServerPool pool(8);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    pool.add_user(1);
    CHECK(pool.share(1) == 8);
    // A lone download takes the whole budget, one start per stagger gap.
    for (int i = 0; i < 8; ++i) {
        REQUIRE(pool.may_start(1, t));
        pool.started(1, t);
        CHECK_FALSE(pool.may_start(1, t)); // too soon after the last start
        t += budget::ServerPool::stagger;
    }
    CHECK_FALSE(pool.may_start(1, t)); // budget used up
    CHECK(pool.total_active() == 8);

    // A second download halves the shares; the first gives connections back as chunks end.
    pool.add_user(2);
    CHECK(pool.share(1) == 4);
    CHECK(pool.share(2) == 4);
    CHECK_FALSE(pool.may_start(2, t)); // all 8 still open
    pool.finished(1);
    CHECK(pool.may_start(2, t));

    // Three users of 8: 3 + 3 + 2, the oldest getting the remainder.
    pool.add_user(3);
    CHECK(pool.share(1) == 3);
    CHECK(pool.share(2) == 3);
    CHECK(pool.share(3) == 2);
    pool.remove_user(1);
    CHECK(pool.share(2) == 4);
    CHECK(pool.share(3) == 4);
}

TEST_CASE("bandwidth priority weights the connection shares 4:2:1") {
    budget::ServerPool pool(8);
    pool.add_user(1, 1); // low, oldest
    pool.add_user(2, 4); // high
    CHECK(pool.share(2) == 7); // 6.4 -> 6, plus the remainder: the heaviest first
    CHECK(pool.share(1) == 1);
    pool.add_user(3, 2); // normal
    // 8 x 4/7 = 4.57, 8 x 2/7 = 2.29, 8 x 1/7 = 1.14 -> 4 + 2 + 1, remainder 1 to high
    CHECK(pool.share(2) == 5);
    CHECK(pool.share(3) == 2);
    CHECK(pool.share(1) == 1);
    pool.set_weight(1, 4); // low raised to high: two highs split evenly, the older first
    CHECK(pool.share(1) == 4);
    CHECK(pool.share(2) == 3);
    CHECK(pool.share(3) == 1);
}

TEST_CASE("more downloads than connections: never past the budget, and the one without waits first (G194)") {
    budget::ServerPool pool(2);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    for (int id = 1; id <= 3; ++id) pool.add_user(id);
    for (int id = 1; id <= 2; ++id) {
        REQUIRE(pool.may_start(id, t));
        pool.started(id, t);
        t += 1s;
    }
    CHECK_FALSE(pool.may_start(3, t)); // the budget is a hard cap
    pool.waiting(3, +1);
    CHECK(pool.total_active() == 2);
    pool.finished(1);
    CHECK_FALSE(pool.may_start(2, t)); // 2 has one, 3 has none and waits: 3 goes first
    CHECK(pool.may_start(3, t));
    pool.waiting(3, -1);
    pool.started(3, t);
    CHECK(pool.total_active() == 2);
}

namespace {

using RuleClock = budget::Rule::Clock;

// A login turned away alone (no other connecting meanwhile) with `open` of the program's open.
budget::Refusal turned_away(int open, budget::From from = budget::From::server) {
    return budget::Refusal{.open = open, .others = 0, .from = from, .before_hello = false, .hello = {}, .said = {}};
}

} // namespace

TEST_CASE("connection limits: a login gate teaches nothing, from its words or an OpenSSH drop before the hello (LIMITS.md 3.3, decision 6)") {
    const auto t0 = RuleClock::time_point{} + 1h;
    for (const char* words : {"Not allowed at this time", "Exceeded MaxStartups", "NOT ALLOWED AT THIS TIME"}) {
        CAPTURE(words);
        budget::Rule rule;
        auto r = turned_away(4);
        r.said = words;
        r.hello = "SSH-2.0-mod_sftp"; // any server's words
        for (int i = 0; i < 3; ++i) {
            const auto v = rule.refused(r, t0 + i * 20s, 12, t0 + i * 20s);
            CHECK(v.lesson == budget::Lesson::gate);
            CHECK(v.limit == 12);
            CHECK_FALSE(v.lowered);
            CHECK(v.one_at_a_time);
            CHECK(v.pause > 0ms); // connections are open: new logins wait
        }
    }
    // The server's own end to the handshake, whatever it says and whatever server it is: what is open here may be
    // idle connections it closed long ago (ADD-SERVER.md 5.6).
    for (const char* words : {"Go away", ""}) {
        CAPTURE(words);
        budget::Rule rule;
        auto r = turned_away(2);
        r.said = words;
        r.ended = true;
        for (int i = 0; i < 3; ++i) {
            const auto v = rule.refused(r, t0 + i * 20s, 12, t0 + i * 20s);
            CHECK(v.lesson == budget::Lesson::gate);
            CHECK(v.limit == 12);
        }
        CHECK_FALSE(rule.candidate(t0 + 41s).has_value());
        CHECK(budget::evidence(r).contains("ended by the server"));
        r.from = budget::From::jump_host; // not the server's word
        CHECK(rule.refused(r, t0 + 60s, 12, t0 + 60s).lesson == budget::Lesson::candidate);
    }
    // An OpenSSH server dropping a connection before its hello: its gate or its penalties, never a
    // cap, however often and however alone.
    {
        budget::Rule rule;
        auto r = turned_away(2);
        r.before_hello = true;
        r.hello = "SSH-2.0-OpenSSH_10.6p1 Debian-5";
        for (int i = 0; i < 3; ++i) CHECK(rule.refused(r, t0, 12, t0 + i * 10s).lesson == budget::Lesson::gate);
        CHECK_FALSE(rule.candidate(t0 + 30s).has_value());
    }
    // The same drop from another server's software sets a candidate, and the next confirms it.
    {
        budget::Rule rule;
        auto r = turned_away(2);
        r.before_hello = true;
        r.hello = "SSH-2.0-mod_sftp";
        CHECK(rule.refused(r, t0, 12, t0).lesson == budget::Lesson::candidate);
        CHECK(rule.candidate(t0 + 1s) == 2);
        const auto v = rule.refused(r, t0 + 2s, 12, t0 + 2s);
        CHECK(v.lesson == budget::Lesson::confirmed);
        CHECK(v.lowered);
        CHECK(v.limit == 2);
    }
    // ...as does a drop after an OpenSSH server's hello, and the proxy's or the jump host's own
    // answer (decision 6 is about the server speaking).
    for (const auto from : {budget::From::server, budget::From::proxy, budget::From::jump_host}) {
        budget::Rule rule;
        auto r = turned_away(3, from);
        r.hello = "SSH-2.0-OpenSSH_10.6";
        r.before_hello = from != budget::From::server;
        if (from != budget::From::server) r.said = "Not allowed at this time"; // not the server's words
        CHECK(rule.refused(r, t0, 12, t0).lesson == budget::Lesson::candidate);
    }
    CHECK(budget::openssh("SSH-2.0-OpenSSH_8.0"));
    CHECK(budget::openssh("SSH-1.99-OpenSSH_3.9p1"));
    CHECK_FALSE(budget::openssh("SSH-2.0-mod_sftp OpenSSH"));
    CHECK_FALSE(budget::openssh("OpenSSH_10.6"));
    CHECK_FALSE(budget::openssh(""));
}

TEST_CASE("connection limits: a crowd or nothing open teaches nothing; alone twice with k open learns k (LIMITS.md 3.3, decision 2)") {
    const auto t0 = RuleClock::time_point{} + 1h;
    SUBCASE("a refusal that wasn't alone: one at a time, nothing learned") {
        budget::Rule rule;
        auto r = turned_away(4);
        r.others = 3;
        for (int i = 0; i < 3; ++i) {
            const auto v = rule.refused(r, t0, 14, t0 + i * 1s);
            CHECK(v.lesson == budget::Lesson::crowd);
            CHECK(v.limit == 14);
            CHECK(v.one_at_a_time);
        }
        CHECK_FALSE(rule.candidate(t0 + 3s).has_value());
        // The next one, alone, decides.
        CHECK(rule.refused(turned_away(4), t0 + 5s, 14, t0 + 5s).lesson == budget::Lesson::candidate);
        const auto v = rule.refused(turned_away(4), t0 + 6s, 14, t0 + 6s);
        CHECK(v.lesson == budget::Lesson::confirmed);
        CHECK(v.limit == 4); // straight to the number open: one step, not ten
    }
    SUBCASE("nothing open: not a cap (G10), and no pause") {
        budget::Rule rule;
        for (int i = 0; i < 3; ++i) {
            const auto v = rule.refused(turned_away(0), t0, 12, t0 + i * 1s);
            CHECK(v.lesson == budget::Lesson::nothing_open);
            CHECK(v.limit == 12);
            CHECK(v.pause == 0ms);
            CHECK_FALSE(rule.paused(t0 + i * 1s));
        }
    }
    SUBCASE("a login that works in between, or a minute, drops the candidate") {
        budget::Rule rule;
        CHECK(rule.refused(turned_away(4), t0, 12, t0).lesson == budget::Lesson::candidate);
        rule.worked();
        CHECK(rule.refused(turned_away(4), t0 + 1s, 12, t0 + 1s).lesson == budget::Lesson::candidate);
        // The minute runs from the end of its pause (1 s): the confirming login can't start sooner.
        CHECK(rule.candidate(t0 + 2s + 59s) == 4);
        CHECK_FALSE(rule.candidate(t0 + 2s + 60s).has_value());
        CHECK(rule.refused(turned_away(4), t0 + 62s, 12, t0 + 62s).lesson == budget::Lesson::candidate);
    }
    SUBCASE("more open at the second: the server took more, a new candidate") {
        budget::Rule rule;
        CHECK(rule.refused(turned_away(3), t0, 12, t0).lesson == budget::Lesson::candidate);
        CHECK(rule.refused(turned_away(5), t0 + 1s, 12, t0 + 1s).lesson == budget::Lesson::candidate);
        CHECK(rule.candidate(t0 + 2s) == 5);
        const auto v = rule.refused(turned_away(2), t0 + 2s, 12, t0 + 2s); // fewer open: confirms the 5
        CHECK(v.lesson == budget::Lesson::confirmed);
        CHECK(v.limit == 5);
    }
    SUBCASE("the same however many refusals arrive, never below 1") {
        budget::Rule rule;
        int limit = 14;
        for (int i = 0; i < 8; ++i) {
            const auto v = rule.refused(turned_away(4), t0 + i * 1s, limit, t0 + i * 1s);
            CHECK(v.limit == 4 + (i == 0 ? 10 : 0)); // the first is the candidate, the limit 14 still
            CHECK(v.lowered == (i == 1));            // lowered once; the rest find it at 4 already
            limit = v.limit;
        }
        budget::Rule one;
        CHECK(one.refused(turned_away(1), t0, 0, t0).limit == 1);
        const auto v = one.refused(turned_away(1), t0 + 1s, 3, t0 + 1s);
        CHECK(v.limit == 1);
        CHECK(v.lowered);
    }
}

TEST_CASE("connection limits: the pause after a refusal that taught nothing grows, and a login that works ends it") {
    const auto t0 = RuleClock::time_point{} + 1h;
    budget::Rule rule;
    auto gate = turned_away(2);
    gate.said = "Not allowed at this time";
    auto now = t0;
    for (const int seconds : {1, 2, 4, 8, 15, 30, 60, 60}) {
        const auto v = rule.refused(gate, now, 12, now);
        CHECK(v.pause == std::chrono::seconds(seconds));
        CHECK(rule.paused(now + std::chrono::seconds(seconds) - 1ms));
        now += std::chrono::seconds(seconds);
        CHECK_FALSE(rule.paused(now));
    }
    rule.worked();
    CHECK_FALSE(rule.paused(now));
    CHECK(rule.refused(gate, now, 12, now).pause == 1s);
    // A refusal that lowered the limit has none: the logins above it are what stop.
    budget::Rule learning;
    CHECK(learning.refused(turned_away(4), t0, 12, t0).pause == 1s);
    const auto v = learning.refused(turned_away(4), t0 + 1s, 12, t0 + 1s);
    CHECK(v.lowered);
    CHECK(v.pause == 0ms);
    CHECK_FALSE(learning.paused(t0 + 1s));
}

TEST_CASE("connection limits: a crowd turned away together is one step of the pause, and a candidate outlives its own pause") {
    const auto t0 = RuleClock::time_point{} + 1h;
    SUBCASE("8 logins at once turned away with 4 open, then two alone one pause apart: 4, after a 1 s pause") {
        budget::Rule rule;
        auto crowd = turned_away(4);
        crowd.others = 7;
        for (int i = 0; i < 8; ++i) {
            const auto v = rule.refused(crowd, t0 - 2s, 12, t0);
            CHECK(v.lesson == budget::Lesson::crowd);
            CHECK(v.pause == 1s); // the first sets it; the rest are its round, not 2, 4 ... 60 s
        }
        CHECK_FALSE(rule.paused(t0 + 1s));
        const auto candidate = rule.refused(turned_away(4), t0 + 1s, 12, t0 + 1s + 500ms);
        CHECK(candidate.lesson == budget::Lesson::candidate);
        CHECK(candidate.pause == 2s);
        const auto at = t0 + 1s + 500ms + 2s;
        const auto v = rule.refused(turned_away(4), at, 12, at + 500ms);
        CHECK(v.lesson == budget::Lesson::confirmed);
        CHECK(v.limit == 4);
        CHECK(v.lowered);
    }
    SUBCASE("after a long streak the candidate's pause is 60 s, and the refusal after it still confirms") {
        budget::Rule rule;
        auto gate = turned_away(4);
        gate.said = "Not allowed at this time";
        auto now = t0;
        for (int i = 0; i < 7; ++i) {
            now += rule.refused(gate, now, 14, now).pause;
        }
        const auto candidate = rule.refused(turned_away(4), now, 14, now);
        CHECK(candidate.lesson == budget::Lesson::candidate);
        CHECK(candidate.pause == 60s);
        now += candidate.pause;
        CHECK(rule.candidate(now) == 4);
        const auto v = rule.refused(turned_away(4), now, 14, now + 1s);
        CHECK(v.lesson == budget::Lesson::confirmed);
        CHECK(v.limit == 4);
    }
}

TEST_CASE("connection limits: one at a time after a crowd, back after 4 logins that worked, kept 10 minutes after a second") {
    const auto t0 = RuleClock::time_point{} + 1h;
    auto crowd = turned_away(2);
    crowd.others = 2;
    budget::Rule rule;
    CHECK_FALSE(rule.one_at_a_time(t0));
    CHECK(rule.refused(crowd, t0, 12, t0).one_at_a_time);
    // Others of the same crowd (started before the first refusal came) aren't a second one.
    CHECK(rule.refused(crowd, t0 - 1s, 12, t0 + 1s).one_at_a_time);
    for (int i = 0; i < 3; ++i) {
        rule.worked();
        CHECK(rule.one_at_a_time(t0 + 2s));
    }
    rule.worked();
    CHECK_FALSE(rule.one_at_a_time(t0 + 2s));
    // A second crowd within 10 minutes, of a login that started after the first: 10 minutes more.
    CHECK(rule.refused(crowd, t0 + 3min, 12, t0 + 3min).one_at_a_time);
    for (int i = 0; i < 4; ++i) rule.worked();
    CHECK(rule.one_at_a_time(t0 + 3min + 9min));
    CHECK_FALSE(rule.one_at_a_time(t0 + 3min + 10min));
    // A gate's refusal counts as a crowd's.
    auto gate = turned_away(1);
    gate.said = "Not allowed at this time";
    budget::Rule gated;
    CHECK(gated.refused(gate, t0, 12, t0).one_at_a_time);
}

TEST_CASE("connection limits: what a refusal did, in words") {
    auto r = turned_away(4);
    budget::Verdict v{
        .lesson = budget::Lesson::confirmed, .limit = 4, .lowered = true, .pause = {}, .one_at_a_time = false, .lasting = false};
    CHECK(budget::told("Box", r, v) == "Box turned away a connection with 4 open, twice: using 4 from now on");
    // Not remembered, as another grab is connected there (decision 5): nothing about the future.
    CHECK(budget::told("Box", r, v, false) ==
          "Box turned away a connection with 4 open, twice: using 4 for now, not remembered (another grab is connected to it)");
    r.said = "Not allowed at this time";
    v = budget::Verdict{
        .lesson = budget::Lesson::gate, .limit = 12, .lowered = false, .pause = 4s, .one_at_a_time = true, .lasting = false};
    CHECK(budget::told("Main", r, v) ==
          "Main turned a login away (\"Not allowed at this time\": busy, or holding back this PC for a while); trying again in 4 s");
    CHECK(budget::told("Main", r, v, false) == budget::told("Main", r, v)); // only a limit learned is remembered or not
    r.said.clear();
    CHECK(budget::told("Main", r, v) ==
          "Main dropped a connection before the login (its login gate, not a connection limit); trying again in 4 s");
    r.others = 3;
    v.lesson = budget::Lesson::crowd;
    v.pause = {};
    CHECK(budget::told("Box", r, v) == "Box turned away a login while 3 others were logging in: logging in one at a time");
    r.before_hello = true;
    r.hello = "SSH-2.0-OpenSSH_10.6";
    CHECK(budget::evidence(r) == "4 open · 3 others connecting · the server · before its hello · SSH-2.0-OpenSSH_10.6");
}

TEST_CASE("connection limits: a try at one more goes back at once when turned away alone; a gate, a crowd or nothing open don't end it (LIMITS.md 3.3 rule 5, 3.4)") {
    const auto t0 = RuleClock::time_point{} + 1h;
    budget::Rule rule;
    rule.probe(4);
    CHECK(rule.probing() == budget::Probe::trying);
    // A login gate's words: nothing learned, the try goes on.
    auto gate = turned_away(4);
    gate.said = "Not allowed at this time";
    auto v = rule.refused(gate, t0, 5, t0);
    CHECK(v.lesson == budget::Lesson::gate);
    CHECK(v.limit == 5);
    CHECK_FALSE(v.lowered);
    CHECK(rule.probing() == budget::Probe::trying);
    // A crowd, and nothing open: the same.
    auto crowd = turned_away(4);
    crowd.others = 1;
    v = rule.refused(crowd, t0 + 10s, 5, t0 + 10s);
    CHECK(v.lesson == budget::Lesson::crowd);
    CHECK(rule.probing() == budget::Probe::trying);
    v = rule.refused(turned_away(0), t0 + 20s, 5, t0 + 20s);
    CHECK(v.lesson == budget::Lesson::nothing_open);
    CHECK(rule.probing() == budget::Probe::trying);
    // Alone with fewer than the old limit open: nothing about one more, a candidate as any, and the
    // try goes on (its candidate dropped by the next refusal of the try itself).
    v = rule.refused(turned_away(2), t0 + 25s, 5, t0 + 25s);
    CHECK(v.lesson == budget::Lesson::candidate);
    CHECK(v.limit == 5);
    CHECK_FALSE(v.lowered);
    CHECK(rule.probing() == budget::Probe::trying);
    // Alone with the old limit open: back to it at once, no candidate first, no pause.
    v = rule.refused(turned_away(4), t0 + 30s, 5, t0 + 30s);
    CHECK(v.lesson == budget::Lesson::try_failed);
    CHECK(v.limit == 4);
    CHECK(v.lowered);
    CHECK(v.pause == 0ms);
    CHECK(rule.probing() == budget::Probe::failed);
    CHECK_FALSE(rule.candidate(t0 + 30s).has_value());
    CHECK(budget::told("Box", turned_away(4), v) == "Box still takes 4 connections");
    // After it the rules are as before: alone again is a candidate, not a drop.
    v = rule.refused(turned_away(3), t0 + 40s, 4, t0 + 40s);
    CHECK(v.lesson == budget::Lesson::candidate);
    CHECK(v.limit == 4);

    // It works once one more than it started from is open.
    budget::Rule works;
    works.probe(4);
    works.worked(4);
    CHECK(works.probing() == budget::Probe::trying);
    works.worked(5);
    CHECK(works.probing() == budget::Probe::worked);
    // A refusal after that is no try's: a candidate, as any.
    v = works.refused(turned_away(5), t0, 5, t0);
    CHECK(v.lesson == budget::Lesson::candidate);
    // One more open already as it starts (an earlier user's connections): it has worked.
    budget::Rule open;
    open.probe(4);
    open.opened(5);
    CHECK(open.probing() == budget::Probe::worked);
}

TEST_CASE("connection limits: logins turned away beside working connections for 5 minutes, none working since, are said once (LIMITS.md 3.10)") {
    const auto t0 = RuleClock::time_point{} + 1h;
    auto gate = turned_away(4);
    gate.said = "Not allowed at this time";
    budget::Rule rule;
    for (int minute = 0; minute < 5; ++minute) {
        CAPTURE(minute);
        const auto t = t0 + std::chrono::minutes(minute);
        CHECK_FALSE(rule.refused(gate, t, 12, t).lasting);
    }
    CHECK(rule.refused(gate, t0 + 5min, 12, t0 + 5min).lasting);
    CHECK_FALSE(rule.refused(gate, t0 + 6min, 12, t0 + 6min).lasting); // once
    // A login that works starts the count again.
    rule.worked(5);
    CHECK_FALSE(rule.refused(gate, t0 + 7min, 12, t0 + 7min).lasting);
    CHECK_FALSE(rule.refused(gate, t0 + 11min, 12, t0 + 11min).lasting);
    CHECK(rule.refused(gate, t0 + 12min, 12, t0 + 12min).lasting);
    // With nothing open it is fetch's own give-up, not this line.
    budget::Rule none;
    CHECK_FALSE(none.refused(turned_away(0), t0, 12, t0).lasting);
    CHECK_FALSE(none.refused(turned_away(0), t0 + 6min, 12, t0 + 6min).lasting);
    CHECK(budget::still_text("Main", 4) ==
          "Main still drops new connections; 4 are open and working. If Main limits connections, write max_connections = 4 "
          "for it");
    CHECK(budget::still_text("Main", 1).contains("; 1 is open and working."));
}

TEST_CASE("full use: every connection of the budget taken while someone wants more (LIMITS.md 3.4)") {
    fetch::Connections c;
    c.configure("S", 2);
    c.join("S", 1);
    REQUIRE(c.acquire("S", 1, {}, false));
    c.wants("S", 1, 4);
    CHECK(c.full_uses("S") == 0); // one of two taken
    REQUIRE(c.acquire("S", 1, {}, false));
    CHECK(c.full_uses("S") == 1); // both, and it could use 4
    c.wants("S", 1, 2);
    CHECK(c.full_uses("S") == 1); // no more than it has
    // Another user waits for one.
    c.join("S", 2);
    {
        std::jthread waiter([&c](const std::stop_token& stop) { (void)c.acquire("S", 2, stop, false); });
        const auto until = std::chrono::steady_clock::now() + 5s;
        while (c.full_uses("S") < 2 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(5ms);
        CHECK(c.full_uses("S") == 2);
    } // stopped
    c.leave("S", 2);
    // One free: none, whatever it could use; and what a user that left could use is forgotten.
    c.release("S", 1);
    c.wants("S", 1, 4);
    CHECK(c.full_uses("S") == 2);
    c.leave("S", 1);
    c.join("S", 3);
    REQUIRE(c.acquire("S", 3, {}, false));
    REQUIRE(c.acquire("S", 3, {}, false));
    CHECK(c.full_uses("S") == 2);
}

namespace {

constexpr std::int64_t now_s = 1'800'000'000;
budget::Under box_under() { return budget::Under{.ceiling = 14, .route = "aaaa0001"}; }

// The entry, or one no check expects where there is none (a REQUIRE before says which).
budget::Learned or_none(const std::optional<budget::Learned>& l) {
    return l.value_or(budget::Learned{
        .limit = 0, .adopted = false, .under = {}, .since = -1, .full = -1, .probe_after = -1, .probe_every = -1});
}

budget::Learned learned_at(int limit, const budget::Under& under = box_under()) {
    return budget::Learned{.limit = limit,
                           .adopted = false,
                           .under = under,
                           .since = now_s - 3600,
                           .full = 0,
                           .probe_after = now_s + 600,
                           .probe_every = 0};
}

budget::Learned adopted_number(int limit) {
    return budget::Learned{
        .limit = limit, .adopted = true, .under = {}, .since = 0, .full = 0, .probe_after = 0, .probe_every = 0};
}

} // namespace

TEST_CASE("learned limits: one applies under the ceiling and route it was learned under; an old plain number under those of now (LIMITS.md 3.2)") {
    CHECK(budget::applies(learned_at(4), box_under()) == learned_at(4));
    CHECK_FALSE(budget::applies(learned_at(4), budget::Under{.ceiling = 14, .route = "bbbb0002"})); // another route
    CHECK_FALSE(budget::applies(learned_at(4), budget::Under{.ceiling = 6, .route = box_under().route})); // another ceiling
    CHECK_FALSE(budget::applies(learned_at(14), box_under())); // not below the ceiling
    CHECK_FALSE(budget::applies(std::nullopt, box_under()));
    // A plain number grab 0.28 or gui.json saved: under the ceiling and route of now, due at once.
    const auto adopted = budget::applies(adopted_number(3), box_under());
    REQUIRE(adopted);
    CHECK(or_none(adopted).adopted);
    CHECK(or_none(adopted).under == box_under());
    CHECK(budget::probe_due(*adopted, now_s));
    CHECK_FALSE(budget::applies(adopted_number(20), box_under()));
    CHECK_FALSE(budget::probe_due(learned_at(4), now_s));
    CHECK(budget::probe_due(learned_at(4), now_s + 600));
    // The route digest: 8 hex digits, the same in every build (limits.json keeps it), another for
    // another login or route.
    CHECK(budget::route_digest("dragon@65.21.224.123:39909\ndirectly") == "8fe38440");
    CHECK(budget::route_digest("dragon@main.invalid:39909\nSOCKS5 127.0.0.1:1080") == "b544a372");
    CHECK(budget::route_digest("dragon@65.21.224.123:39909\njump Main") != "8fe38440");
    CHECK(budget::route_digest("dragon@65.21.224.123:22\ndirectly") != "8fe38440");
}

TEST_CASE("learned limits: every save is a merge with the file's entry as it is then (LIMITS.md 3.5)") {
    const budget::Under other{.ceiling = 14, .route = "bbbb0002"};
    SUBCASE("a lowering keeps the lower number; a new one is tried an hour later") {
        const auto fresh = budget::lowered(std::nullopt, 4, box_under(), now_s);
        REQUIRE(fresh);
        CHECK(*fresh == budget::Learned{.limit = 4,
                                        .adopted = false,
                                        .under = box_under(),
                                        .since = now_s,
                                        .full = 0,
                                        .probe_after = now_s + 3600,
                                        .probe_every = 0});
        CHECK(budget::lowered(learned_at(3), 5, box_under(), now_s) == learned_at(3)); // lower already
        CHECK(budget::lowered(learned_at(3), 3, box_under(), now_s) == learned_at(3)); // the same: kept as it was
        CHECK(or_none(budget::lowered(learned_at(5), 3, box_under(), now_s)).limit == 3);
        CHECK(budget::lowered(adopted_number(3), 5, box_under(), now_s) == adopted_number(3));
        // One learned under another route is replaced by the saver's.
        const auto replaced = budget::lowered(learned_at(2, other), 5, box_under(), now_s);
        REQUIRE(replaced);
        CHECK(or_none(replaced).limit == 5);
        CHECK(or_none(replaced).under == box_under());
        CHECK_FALSE(budget::lowered(std::nullopt, 14, box_under(), now_s)); // nothing below the ceiling
    }
    SUBCASE("full use only moves on") {
        auto used = budget::used_fully(learned_at(4), box_under(), now_s);
        REQUIRE(used);
        CHECK(or_none(used).full == now_s);
        CHECK(or_none(budget::used_fully(used, box_under(), now_s - 100)).full == now_s); // never back
        CHECK(or_none(budget::used_fully(used, box_under(), now_s + 100)).full == now_s + 100);
        const auto adopted = budget::used_fully(adopted_number(3), box_under(), now_s);
        REQUIRE(adopted);
        CHECK_FALSE(or_none(adopted).adopted); // its details written now
        CHECK(or_none(adopted).under == box_under());
        CHECK(or_none(adopted).probe_after == 0); // still due at once
        CHECK_FALSE(budget::used_fully(learned_at(4, other), box_under(), now_s)); // another route: dropped
        CHECK_FALSE(budget::used_fully(std::nullopt, box_under(), now_s));
    }
    SUBCASE("a try's claim, only while the file holds its number and one is due") {
        auto due = learned_at(4);
        due.probe_after = now_s - 1;
        due.full = now_s - 50;
        const auto claim = budget::probe_claim(due, 4, box_under(), now_s);
        REQUIRE(claim);
        CHECK(or_none(claim).probe_after == now_s + 3600);
        CHECK(or_none(claim).full == 0);
        CHECK_FALSE(budget::probe_claim(claim, 4, box_under(), now_s)); // claimed already: not due
        CHECK_FALSE(budget::probe_claim(due, 3, box_under(), now_s));    // the file holds another number
        due.probe_every = 7200;
        CHECK(or_none(budget::probe_claim(due, 4, box_under(), now_s)).probe_after == now_s + 7200);
        CHECK_FALSE(budget::probe_claim(learned_at(4), 4, box_under(), now_s)); // not due yet
        CHECK(or_none(budget::probe_claim(adopted_number(4), 4, box_under(), now_s)).under == box_under());
    }
    SUBCASE("a try that worked: one more, only over the number it started from; at the ceiling the entry goes") {
        const auto worked = budget::probe_worked(learned_at(4), 4, box_under(), now_s);
        REQUIRE(worked);
        CHECK(*worked == budget::Learned{.limit = 5,
                                         .adopted = false,
                                         .under = box_under(),
                                         .since = now_s,
                                         .full = 0,
                                         .probe_after = now_s,
                                         .probe_every = 0});
        CHECK(budget::probe_due(*worked, now_s)); // the next at once
        CHECK(budget::probe_worked(learned_at(3), 4, box_under(), now_s) == learned_at(3)); // learned lower meanwhile
        CHECK_FALSE(budget::probe_worked(std::nullopt, 4, box_under(), now_s));             // after a Forget
        CHECK_FALSE(budget::probe_worked(learned_at(13), 13, box_under(), now_s));          // 14: the ceiling
    }
    SUBCASE("a try turned away: an hour, then doubling, a week at most; only over its number") {
        auto failed = budget::probe_failed(learned_at(4), 4, box_under(), now_s);
        REQUIRE(failed);
        CHECK(or_none(failed).limit == 4);
        CHECK(or_none(failed).probe_every == 3600);
        CHECK(or_none(failed).probe_after == now_s + 3600);
        failed = budget::probe_failed(failed, 4, box_under(), now_s + 3600);
        CHECK(or_none(failed).probe_every == 7200);
        CHECK(or_none(failed).probe_after == now_s + 3600 + 7200);
        for (int i = 0; i < 10; ++i) failed = budget::probe_failed(failed, 4, box_under(), now_s);
        CHECK(or_none(failed).probe_every == 7 * 24 * 3600);
        // Probe times never go back: a verdict from a run that started earlier keeps the later one.
        auto ahead = learned_at(4);
        ahead.probe_after = now_s + 999'999;
        CHECK(or_none(budget::probe_failed(ahead, 4, box_under(), now_s)).probe_after == now_s + 999'999);
        CHECK(budget::probe_failed(learned_at(3), 4, box_under(), now_s) == learned_at(3));
        CHECK_FALSE(budget::probe_failed(std::nullopt, 4, box_under(), now_s)); // a verdict after a Forget: dropped
    }
    SUBCASE("a try never used gives its claim back, while the file still holds it") {
        auto before = learned_at(4);
        before.probe_after = now_s - 10;
        before.full = now_s - 20;
        const auto claimed = or_none(budget::probe_claim(before, 4, box_under(), now_s));
        const auto back = budget::probe_unused(claimed, before, claimed, box_under());
        REQUIRE(back);
        CHECK(or_none(back).probe_after == now_s - 10);
        CHECK(or_none(back).full == now_s - 20);
        auto newer = claimed;
        newer.full = now_s + 5; // full use saved since by another run
        CHECK(or_none(budget::probe_unused(newer, before, claimed, box_under())).full == now_s + 5);
        auto other_claim = claimed;
        other_claim.probe_after += 1; // another program's claim since
        CHECK(budget::probe_unused(other_claim, before, claimed, box_under()) == other_claim);
        CHECK_FALSE(budget::probe_unused(std::nullopt, before, claimed, box_under()));
    }
}

TEST_CASE("a lone download over a lowered budget keeps its working streams; one that someone waits for gives one up") {
    budget::ServerPool pool(14);
    pool.add_user(1);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    for (int i = 0; i < 6; ++i) pool.started(1, t);
    pool.set_budget(4); // learned: 6 open over 4
    CHECK_FALSE(pool.should_yield(1));
    // Someone waiting below its share: then one goes.
    pool.add_user(2);
    pool.waiting(2, +1);
    CHECK(pool.should_yield(1));
}

TEST_CASE("unused share is borrowed, and handed back when its owner waits") {
    budget::ServerPool pool(8);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    pool.add_user(1); // a big file
    pool.add_user(2); // a small file that can only use one connection
    for (int i = 0; i < 4; ++i) {
        pool.started(1, t);
        t += 1s;
    }
    pool.started(2, t);
    t += 1s;
    // User 1 is at its share (4), but user 2 isn't asking for more: borrow the idle capacity.
    for (int i = 0; i < 3; ++i) {
        CHECK(pool.may_start(1, t));
        pool.started(1, t);
        t += 1s;
    }
    CHECK(pool.total_active() == 8);
    CHECK_FALSE(pool.should_yield(1));
    // Once user 2 waits below its share, user 1 stops borrowing and gives one back.
    pool.waiting(2, +1);
    CHECK_FALSE(pool.may_start(1, t));
    CHECK(pool.should_yield(1));
    pool.finished(1);
    // The free one is user 2's: no more given back for it (streams handing back at once would
    // give back more than it waits for).
    CHECK_FALSE(pool.should_yield(1));
    CHECK(pool.may_start(2, t));
    pool.waiting(2, +1); // two of its streams wait: one more
    CHECK(pool.should_yield(1));
}

TEST_CASE("a Play stream waiting with none makes one transfer step aside even at its share; the free one stays the stream's") {
    budget::ServerPool pool(2);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    pool.add_user(1); // two downloads at one connection each: their share of 1 (G194's minimum)
    pool.add_user(2);
    pool.started(1, t);
    pool.started(2, t);
    pool.add_user(-1, 4, true); // a Play stream (High) and its seat
    CHECK(pool.share(1) == 1);
    CHECK(pool.share(2) == 1);
    CHECK_FALSE(pool.should_yield(1)); // joined, not waiting yet
    CHECK_FALSE(pool.play_waits());
    pool.waiting(-1, +2); // both its connections wait (a far seek after they went back)
    CHECK(pool.play_waits());
    CHECK_FALSE(pool.may_start(-1, t, false)); // the budget is a hard cap
    // Whichever download's READ reply comes first steps aside; the other doesn't.
    REQUIRE(pool.should_yield(2));
    pool.finished(2);
    CHECK_FALSE(pool.should_yield(1));
    CHECK_FALSE(pool.should_yield(2)); // holds none now
    // Its own streams, waiting again, don't take the seat back (the next would step aside, and so
    // on); nor does anyone else, a listing's rest of its seats included.
    pool.waiting(2, +1);
    CHECK_FALSE(pool.may_start(2, t, false));
    pool.add_user(-9, 4); // a walk (fetch::Listing), not Play
    CHECK_FALSE(pool.may_add(-9));
    CHECK(pool.may_start(-1, t, false));
    pool.waiting(-1, -1);
    pool.started(-1, t);
    CHECK_FALSE(pool.play_waits());
    // Its second connection waits holding one: nobody steps aside for that one, Play included.
    CHECK_FALSE(pool.should_yield(1));
    CHECK_FALSE(pool.should_yield(-1));
    // The one that stepped aside is ahead of that second connection for the next free seat; the
    // stream holding one, a free seat is anyone's again.
    pool.finished(1);
    CHECK_FALSE(pool.may_start(-1, t, false));
    CHECK(pool.may_start(2, t, false));
    CHECK(pool.may_add(-9));
}

TEST_CASE("Play's seat: none step aside while seats are free or for others than Play; enough over a lowered budget") {
    {
        budget::ServerPool pool(3); // a seat free: the stream takes it, nobody steps aside
        auto t = budget::ServerPool::Clock::time_point{} + 10s;
        pool.add_user(1);
        pool.add_user(2);
        pool.started(1, t);
        pool.started(2, t);
        pool.add_user(-1, 4, true);
        pool.waiting(-1, +1);
        CHECK_FALSE(pool.should_yield(1));
        CHECK_FALSE(pool.should_yield(2));
        CHECK(pool.may_start(-1, t, false));
    }
    {
        budget::ServerPool pool(2); // a High download (Play's weight) waiting with none: no one at its share steps aside
        auto t = budget::ServerPool::Clock::time_point{} + 10s;
        pool.add_user(1);
        pool.add_user(2);
        pool.started(1, t);
        pool.started(2, t);
        pool.add_user(3, 4);
        pool.waiting(3, +1);
        CHECK_FALSE(pool.should_yield(1));
        CHECK_FALSE(pool.should_yield(2));
        pool.remove_user(3);
        pool.add_user(-1, 4, true); // Play in its place: one does
        pool.waiting(-1, +1);
        CHECK(pool.should_yield(1));
    }
    {
        budget::ServerPool pool(4); // a limit learned below what is open: as many go as the stream needs
        auto t = budget::ServerPool::Clock::time_point{} + 10s;
        pool.add_user(1);
        pool.add_user(2);
        pool.started(1, t);
        pool.started(2, t);
        pool.set_budget(1);
        pool.add_user(-1, 4, true);
        CHECK_FALSE(pool.should_yield(1)); // over the budget, but nobody waits: they keep their streams
        pool.waiting(-1, +1);
        REQUIRE(pool.should_yield(1));
        pool.finished(1);
        REQUIRE(pool.should_yield(2)); // still at the budget: the stream can't start
        pool.finished(2);
        CHECK(pool.may_start(-1, t, false));
        CHECK_FALSE(pool.should_yield(1));
    }
}

TEST_CASE("Play's seat over several seeks: one transfer steps aside each time, none while the stream holds one, no ping-pong") {
    budget::ServerPool pool(2);
    auto t = budget::ServerPool::Clock::time_point{} + 10s;
    pool.add_user(1);
    pool.add_user(2);
    pool.started(1, t);
    pool.started(2, t);
    pool.add_user(-1, 4, true);
    for (int round = 0; round < 5; ++round) {
        CAPTURE(round);
        pool.waiting(-1, +1); // a seek: the stream waits holding none
        int stepped = 0;
        // The downloads' READ replies, in turn: the first steps aside, the free seat stays the
        // stream's (no stream of theirs takes it back).
        for (int reply = 0; reply < 8; ++reply) {
            const int id = 1 + reply % 2;
            if (pool.should_yield(id)) {
                pool.finished(id);
                pool.waiting(id, +1); // its stream waits for the next seat
                ++stepped;
            }
            CHECK_FALSE(pool.may_start(id, t, false));
        }
        CHECK(stepped == 1);
        REQUIRE(pool.may_start(-1, t, false));
        pool.waiting(-1, -1);
        pool.started(-1, t);
        // While the stream holds one: more replies, Play's read-ahead too, and nobody steps aside.
        for (int reply = 0; reply < 8; ++reply) CHECK_FALSE(pool.should_yield(1 + reply % 2));
        CHECK_FALSE(pool.should_yield(-1));
        // release_after past its request: its seat back, taken by the download that stepped aside.
        pool.finished(-1);
        const int back = pool.active(1) == 0 ? 1 : 2;
        REQUIRE(pool.may_start(back, t, false));
        pool.waiting(back, -1);
        pool.started(back, t);
        CHECK(pool.total_active() == 2);
    }
}

TEST_CASE("Play's start: a download at its share steps aside at its next reply for the stream's first seat, the other keeps its own") {
    fetch::Connections conns;
    conns.configure("Main", 2);
    conns.join("Main", 1);
    conns.join("Main", 2);
    std::stop_source never;
    REQUIRE(conns.acquire("Main", 1, never.get_token(), false));
    REQUIRE(conns.acquire("Main", 2, never.get_token(), false));
    const int play = conns.new_id();
    conns.join("Main", play, 4, true);
    std::atomic<bool> seated{false};
    std::jthread starting([&](const std::stop_token& stop) { seated = conns.acquire("Main", play, stop, false); });
    // The downloads' READ replies until one steps aside (the stream waiting with none by then).
    int stepped = 0;
    int gave = 0;
    for (int i = 0; i < 1000 && stepped == 0; ++i) {
        for (const int id : {1, 2}) {
            if (stepped == 0 && conns.yield_if_over_share("Main", id)) {
                ++stepped;
                gave = id;
            }
        }
        if (stepped == 0) std::this_thread::sleep_for(10ms);
    }
    REQUIRE(stepped == 1);
    starting.join();
    CHECK(seated.load());
    CHECK(conns.active("Main", play) == 1);
    for (const int id : {1, 2}) CHECK_FALSE(conns.yield_if_over_share("Main", id)); // one was enough
    CHECK(conns.active("Main", gave == 1 ? 2 : 1) == 1);
    // The stream's seat back: the one that stepped aside takes it.
    conns.release("Main", play);
    conns.leave("Main", play);
    CHECK(conns.acquire("Main", gave, never.get_token(), false));
    CHECK(conns.in_use("Main") == 2);
}

TEST_CASE("Play's urgency: the server's downloads keep its depth while one of its streams is urgent, and urgent_hold after") {
    fetch::Connections conns;
    CHECK(conns.read_depth("box", 64) == 64);
    conns.urgent("box", -5, 8);
    conns.urgent("box", -6, 4);
    CHECK(conns.read_depth("box", 64) == 4); // the smallest
    CHECK(conns.read_depth("other", 64) == 64);
    conns.urgent("box", -6, 0);
    conns.urgent("box", -5, 0);
    CHECK(conns.read_depth("box", 64) == 4); // held a while
    const auto until = std::chrono::steady_clock::now() + fetch::urgent_hold + 2s;
    while (conns.read_depth("box", 64) != 64 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(50ms);
    CHECK(conns.read_depth("box", 64) == 64);
    conns.urgent("box", -7, 0); // never urgent: nothing held
    CHECK(conns.read_depth("box", 64) == 64);
}

TEST_CASE("a download over its share hands a connection to one that is waiting") {
    fetch::Connections conns;
    conns.configure("box", 4);
    conns.join("box", 1);
    std::stop_source never;
    for (int i = 0; i < 4; ++i) REQUIRE(conns.acquire("box", 1, never.get_token())); // staggered starts
    CHECK_FALSE(conns.yield_if_over_share("box", 1)); // alone: keeps them all
    conns.join("box", 2);
    CHECK_FALSE(conns.yield_if_over_share("box", 1)); // joined, but not asking yet
    std::atomic<bool> got{false};
    std::jthread waiter([&] { got = conns.acquire("box", 2, never.get_token()); });
    for (int i = 0; i < 100 && !conns.yield_if_over_share("box", 1); ++i) std::this_thread::sleep_for(10ms);
    waiter.join();
    CHECK(got.load());
    CHECK(conns.active("box", 1) == 3);
    CHECK(conns.active("box", 2) == 1);
    // A stop ends a wait for a connection that will never come.
    std::stop_source stop;
    stop.request_stop();
    CHECK_FALSE(conns.acquire("box", 2, stop.get_token()));
}

TEST_CASE("chunk sizes keep every stream busy within limits") {
    CHECK(fetch::chunk_size_for(10 * MiB, 8) == fetch::min_chunk);        // small file: one 16 MiB chunk
    CHECK(fetch::chunk_size_for(400 * MiB, 8) == 50 * MiB);               // 8 chunks for 8 streams
    CHECK(fetch::chunk_size_for(20000 * MiB, 8) == fetch::max_chunk);     // big file: capped
    CHECK(fetch::chunk_size_for(400 * MiB, 0) == fetch::max_chunk);       // treated as one stream
}

TEST_CASE("download state: ranges, progress and JSON round trip") {
    auto s = fetch::new_state("hetzner", "/home/x/movie.mkv", 100 * MiB + 5, "2023-10-15T11:22:33Z", 32 * MiB);
    REQUIRE(s.ranges.size() == 4);
    CHECK(s.ranges[3] == fetch::Range{96 * MiB, 4 * MiB + 5, 0});
    CHECK_FALSE(s.complete());
    s.ranges[0].done = 32 * MiB;
    s.ranges[1].done = 7;
    s.ranges[3].done = 4 * MiB + 5;
    CHECK(s.bytes_done() == 36 * MiB + 12);
    auto back = fetch::state_from_json(fetch::state_to_json(s));
    REQUIRE(back.has_value());
    CHECK(*back == s);
    for (auto& r : s.ranges) r.done = r.length;
    CHECK(s.complete());

    // Inconsistent state is refused rather than trusted.
    CHECK_FALSE(fetch::state_from_json("{}").has_value());
    CHECK_FALSE(fetch::state_from_json("not json").has_value());
    auto gap = s;
    gap.ranges.erase(gap.ranges.begin() + 1); // the file is no longer covered
    CHECK_FALSE(fetch::state_from_json(fetch::state_to_json(gap)).has_value());
    auto over = s;
    over.ranges[3].done = over.ranges[3].length + 1; // more than the range holds
    CHECK_FALSE(fetch::state_from_json(fetch::state_to_json(over)).has_value());
}

TEST_CASE("splitting a busy range hands its second half to an idle stream") {
    auto s = fetch::new_state("box", "/m.mkv", 64 * MiB, "2025-01-01T00:00:00Z", 64 * MiB);
    s.ranges[0].done = 10 * MiB;
    auto tail = fetch::split(s, 0);
    REQUIRE(tail.has_value());
    REQUIRE(s.ranges.size() == 2);
    const auto& a = s.ranges[0];
    const auto& b = s.ranges[*tail];
    CHECK(a.start + a.length == b.start); // adjacent, nothing lost or doubled
    CHECK(a.length + b.length == 64 * MiB);
    CHECK(b.done == 0);
    CHECK(b.length == 27 * MiB); // half of the 54 MiB still to fetch
    CHECK(b.start % (64 * 1024) == 0);
    // The split state still tiles the file and survives saving.
    auto back = fetch::state_from_json(fetch::state_to_json(s));
    REQUIRE(back.has_value());
    CHECK(*back == s);
    // Too little left to be worth another connection.
    auto small = fetch::new_state("box", "/m.mkv", 6 * MiB, "2025-01-01T00:00:00Z", 6 * MiB);
    CHECK_FALSE(fetch::split(small, 0).has_value());
    CHECK(small.ranges.size() == 1);
}

namespace {

void write(const std::filesystem::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

std::string read(const std::filesystem::path& p) { return util::read_file(p).value_or("<missing>"); }

void sized(const std::filesystem::path& p, std::uint64_t size) {
    std::ofstream(p, std::ios::binary).close();
    std::filesystem::resize_file(p, size);
}

} // namespace

TEST_CASE("partial download names: slot 1 is the plain one") {
    const std::filesystem::path target = util::path_from_utf8("D:\\dl\\movie.mkv");
    CHECK(fetch::partial_files(target, 1).part == util::path_from_utf8("D:\\dl\\movie.mkv.grabpart"));
    CHECK(fetch::partial_files(target, 1).record == util::path_from_utf8("D:\\dl\\movie.mkv.grabpart.json"));
    CHECK(fetch::partial_files(target, 2).part == util::path_from_utf8("D:\\dl\\movie.mkv.2.grabpart"));
    CHECK(fetch::partial_files(target, 9).record == util::path_from_utf8("D:\\dl\\movie.mkv.9.grabpart.json"));
}

TEST_CASE("grab's partial download: found by its record, discarded with nothing else") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-fetch";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto target = dir / "movie.mkv";
    CHECK_FALSE(fetch::saved_progress(target, "/m.mkv").has_value());
    auto s = fetch::new_state("box", "/m.mkv", 40 * MiB, "2025-01-01T00:00:00Z", 16 * MiB);
    s.ranges[0].done = 16 * MiB;
    s.ranges[1].done = 3;
    const auto one = fetch::partial_files(target, 1);
    write(one.record, fetch::state_to_json(s)); // a record as 0.15 wrote it: still grab's
    sized(one.part, 40 * MiB);
    auto p = fetch::saved_progress(target, "/m.mkv");
    REQUIRE(p.has_value());
    CHECK(p->first == 16 * MiB + 3);
    CHECK(p->second == 40 * MiB);
    CHECK_FALSE(fetch::saved_progress(target, "/other.mkv").has_value()); // another server file's
    fetch::discard(target, "/other.mkv");
    CHECK(std::filesystem::exists(one.record));
    fetch::discard(target, "/m.mkv");
    CHECK_FALSE(std::filesystem::exists(one.record));
    CHECK_FALSE(std::filesystem::exists(one.part));

    // The data file isn't grab's size any more: only the record goes.
    write(one.record, fetch::state_to_json(s));
    write(one.part, "the user's own file");
    fetch::discard(target, "/m.mkv");
    CHECK_FALSE(std::filesystem::exists(one.record));
    CHECK(read(one.part) == "the user's own file");
    std::filesystem::remove_all(dir);
}

TEST_CASE("files at grab's partial names that aren't grab's are never touched") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-fetch-foreign";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto target = dir / "normal.bin";
    const auto one = fetch::partial_files(target, 1);
    // The user's two files: no record, and a "record" that isn't one.
    write(one.part, "photos");
    write(one.record, "{\"notes\": true}");
    CHECK_FALSE(fetch::find_partial(target, "/normal.bin").has_value());
    fetch::discard(target, "/normal.bin");
    CHECK(read(one.part) == "photos");
    CHECK(read(one.record) == "{\"notes\": true}");
    // A new download takes the next free names.
    auto free = fetch::free_partial(target);
    REQUIRE(free.has_value());
    CHECK(*free == fetch::partial_files(target, 2));
    // A real record in slot 2 is found there, past the user's files.
    const auto s = fetch::new_state("main", "/normal.bin", 10, "2025-01-01T00:00:00Z", 16 * MiB);
    write(free->record, fetch::state_to_json(s));
    const auto found = fetch::find_partial(target, "/normal.bin");
    REQUIRE(found.has_value());
    CHECK(found->files == fetch::partial_files(target, 2));
    CHECK(*fetch::free_partial(target) == fetch::partial_files(target, 3));
    // Only the data file there is enough to make a slot taken.
    write(fetch::partial_files(target, 3).part, "x");
    CHECK(*fetch::free_partial(target) == fetch::partial_files(target, 4));
    // Every slot taken: none left.
    for (int slot = 4; slot <= fetch::max_slot; ++slot) write(fetch::partial_files(target, slot).part, "x");
    CHECK_FALSE(fetch::free_partial(target).has_value());
    std::filesystem::remove_all(dir);
}

TEST_CASE("reserved names: a folder's own files are never taken or read as grab's") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-fetch-reserved";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto target = dir / "a.bin";
    // The server folder holds "a.bin.grabpart.json", with a record naming a.bin in it.
    const auto one = fetch::partial_files(target, 1);
    const auto s = fetch::new_state("main", "/f/a.bin", 10, "2025-01-01T00:00:00Z", 16 * MiB);
    write(one.record, fetch::state_to_json(s));
    const fetch::Reserved reserved = [&](const std::filesystem::path& p) { return p == one.record; };
    CHECK(fetch::find_partial(target, "/f/a.bin").has_value());
    CHECK_FALSE(fetch::find_partial(target, "/f/a.bin", reserved).has_value());
    fetch::discard(target, "/f/a.bin", reserved);
    CHECK(std::filesystem::exists(one.record));
    std::filesystem::remove(one.record);
    CHECK(*fetch::free_partial(target, reserved) == fetch::partial_files(target, 2)); // even with nothing there
    std::filesystem::remove_all(dir);
}

TEST_CASE("a local copy is up to date with the same size and a time not older than the server's") {
    constexpr std::int64_t sec = 1'000'000'000;
    const std::int64_t server = std::int64_t{1'700'000'000} * sec;
    CHECK(fetch::up_to_date(100, server, 100, server));                // what grab and rclone leave
    CHECK(fetch::up_to_date(100, server + 3600 * sec, 100, server));   // copied after the server's last change
    CHECK(fetch::up_to_date(100, server - 1 * sec, 100, server));      // within the slack of coarse file systems
    CHECK_FALSE(fetch::up_to_date(100, server - 60 * sec, 100, server)); // the server's file changed since
    CHECK_FALSE(fetch::up_to_date(99, server, 100, server));
    CHECK(fetch::up_to_date(100, 0, 100, std::nullopt)); // no server time: the size decides

    const auto dir = std::filesystem::temp_directory_path() / "grab-test-uptodate";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.bin";
    std::ofstream(file, std::ios::binary) << "12345"; // written now
    CHECK(fetch::up_to_date(file, 5, "2000-01-01T00:00:00Z"));
    CHECK_FALSE(fetch::up_to_date(file, 5, "2100-01-01T00:00:00Z")); // older than the server's copy
    CHECK_FALSE(fetch::up_to_date(file, 6, "2000-01-01T00:00:00Z"));
    CHECK(fetch::up_to_date(file, 5, "")); // unknown server time
    CHECK_FALSE(fetch::up_to_date(dir / "missing.bin", 5, ""));
    CHECK_FALSE(fetch::up_to_date(dir, 0, "")); // a directory is not a copy of a file
    std::filesystem::remove_all(dir);
}

TEST_CASE("a listing takes its connections from the pool: up to 8 alone, what's free next to a download (G191)") {
    fetch::Connections c;
    c.configure("box", 14);
    {
        const fetch::Listing alone(c, "box", {});
        CHECK(alone.connections() == 8);
    }
    // A download holds 12 of 14 and doesn't give any back here: the listing takes the 2 left
    // (after waiting a moment for more), never going past the budget.
    c.join("box", 1);
    for (int i = 0; i < 12; ++i) REQUIRE(c.acquire("box", 1, {}));
    const fetch::Listing busy(c, "box", {});
    CHECK(busy.connections() == 2);
    CHECK(c.active("box", 1) == 12);
}
TEST_CASE("a partial download belongs to its server: the same path from another is left alone (G20)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-fetch-servers";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto target = dir / "big.bin";
    const auto one = fetch::partial_files(target, 1);
    auto s = fetch::new_state("Main", "/tmp/big.bin", 40 * MiB, "2025-01-01T00:00:00Z", 16 * MiB);
    s.ranges[0].done = 16 * MiB;
    write(one.record, fetch::state_to_json(s));
    sized(one.part, 40 * MiB);
    CHECK(fetch::saved_progress(target, "/tmp/big.bin", {}, "Main").has_value());
    CHECK_FALSE(fetch::saved_progress(target, "/tmp/big.bin", {}, "Main2").has_value());
    fetch::discard(target, "/tmp/big.bin", {}, "Main2"); // Main2's: there is none
    CHECK(std::filesystem::exists(one.record));
    CHECK(std::filesystem::exists(one.part));
    // Without a server it is anyone's, as before.
    CHECK(fetch::saved_progress(target, "/tmp/big.bin").has_value());
    std::filesystem::remove_all(dir);
}

TEST_CASE("a partial download moves with Keep both to the second copy's name (G74)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-fetch-move";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto target = dir / "big.bin";
    const auto second = dir / "big (2).bin";
    const auto one = fetch::partial_files(target, 1);
    auto s = fetch::new_state("Main", "/tmp/big.bin", 40 * MiB, "2025-01-01T00:00:00Z", 16 * MiB);
    s.ranges[0].done = 16 * MiB;
    write(one.record, fetch::state_to_json(s));
    sized(one.part, 40 * MiB);
    CHECK_FALSE(fetch::move_partial(target, second, "/tmp/big.bin", "Main2")); // another server's
    REQUIRE(fetch::move_partial(target, second, "/tmp/big.bin", "Main"));
    CHECK_FALSE(std::filesystem::exists(one.part));
    CHECK_FALSE(std::filesystem::exists(one.record));
    const auto p = fetch::saved_progress(second, "/tmp/big.bin", {}, "Main");
    CHECK(p.value_or(std::pair<std::uint64_t, std::uint64_t>{}).first == 16 * MiB);
    CHECK_FALSE(fetch::move_partial(target, second, "/tmp/big.bin", "Main")); // moved already
    std::filesystem::remove_all(dir);
}
