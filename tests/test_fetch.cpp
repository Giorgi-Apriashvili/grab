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
    // A learned value creeps back up after clean downloads, and is dropped at the default (G10).
    CHECK(budget::raised(9, 14) == 10);
    CHECK_FALSE(budget::raised(13, 14).has_value());
    CHECK_FALSE(budget::raised(20, 14).has_value());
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
    budget::Verdict v{.lesson = budget::Lesson::confirmed, .limit = 4, .lowered = true, .pause = {}, .one_at_a_time = false};
    CHECK(budget::told("Box", r, v) == "Box turned away a connection with 4 open, twice: using 4 from now on");
    r.said = "Not allowed at this time";
    v = budget::Verdict{.lesson = budget::Lesson::gate, .limit = 12, .lowered = false, .pause = 4s, .one_at_a_time = true};
    CHECK(budget::told("Main", r, v) ==
          "Main turned a login away (\"Not allowed at this time\": busy, or holding back this PC for a while); trying again in 4 s");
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
