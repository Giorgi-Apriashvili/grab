// One refused login for one wrong password, whichever paths of the program log in with it (login_turn.hpp,
// ADD-SERVER.md 5.9, chunk 3b): who waits for whom, what is kept and until when. No network: the logins
// are the test's own.

#include "conn_budget.hpp"
#include "login_turn.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;

namespace {

constexpr ssh::About as_main{.server = "Main", .user = "u", .host = "turn.example", .port = 2222};
constexpr ssh::About as_typed{.server = "", .user = "u", .host = "turn.example", .port = 2222};
constexpr std::string_view refused_words = "Main (u@turn.example:2222) didn't accept this user name and password";

ssh::Target login_with(const std::string& password) {
    ssh::Target t;
    t.host = "turn.example";
    t.port = 2222;
    t.user = "u";
    t.password = password;
    return t;
}

// A login the server answered with `kind`.
ssh::Error ended(ssh::Kind kind = ssh::Kind::password_refused) {
    auto facts = std::make_shared<ssh::LoginFacts>();
    facts->ways.push_back({.kind = kind});
    facts->lost = kind == ssh::Kind::other;
    return ssh::login_error(as_typed, facts);
}

// What a login of `t` is told before it is made; nullopt: it goes.
std::optional<ssh::Error> told(const ssh::Target& t) {
    try {
        ssh::check_refused(t, as_main);
        const ssh::LoginTurn turn(t, as_main, {});
    } catch (const ssh::Error& e) {
        return e;
    }
    return std::nullopt;
}

// The clock of login_proof, moved by the test.
struct Clock {
    std::shared_ptr<std::atomic<int>> seconds = std::make_shared<std::atomic<int>>(0);
    Clock() {
        ssh::set_login_clock([s = seconds] { return std::chrono::steady_clock::time_point{} + 1h + std::chrono::seconds(s->load()); });
    }
    ~Clock() { ssh::set_login_clock({}); }
    Clock(const Clock&) = delete;
    Clock& operator=(const Clock&) = delete;
};

} // namespace

TEST_CASE("login turn: ten logins with one wrong password at once are one login; the others get its refusal, in their own words") {
    const auto t = login_with("fake-turn-1");
    std::atomic<int> logins{0};
    std::atomic<int> remembered{0};
    std::atomic<int> worded{0};
    {
        std::vector<std::jthread> all;
        for (int i = 0; i < 10; ++i) {
            all.emplace_back([&] {
                try {
                    ssh::LoginTurn turn(t, as_main, {});
                    ++logins;
                    std::this_thread::yield();
                    auto e = ended();
                    turn.failed(e);
                    CHECK(e.refused_at.has_value());
                } catch (const ssh::Error& e) {
                    if (e.remembered && e.refused_at) ++remembered;
                    if (e.what() == refused_words) ++worded;
                }
            });
        }
    }
    CHECK(logins == 1);
    CHECK(remembered == 9);
    CHECK(worded == 9);
    // Before anything connects too; and a login with anything else than these details is another one.
    CHECK(told(t));
    CHECK_FALSE(told(login_with("fake-turn-2")));
    auto other = t;
    other.user = "v";
    CHECK_FALSE(told(other));
    other = t;
    other.port = 22;
    CHECK_FALSE(told(other));
    other = t;
    other.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = login_with("x"), .server = "Box"});
    CHECK_FALSE(told(other));
    other = t;
    other.timeout = 7s; // not a detail of the login
    CHECK(told(other));
    // A click, a Test, Trust or a save: made again.
    ssh::forget_refusal(t);
    CHECK_FALSE(told(t));
}

TEST_CASE("login turn: only what the server counted is kept; a login that ended otherwise lets the next one go") {
    const auto t = login_with("fake-turn-3");
    for (const auto kind : {ssh::Kind::other, ssh::Kind::no_password_method}) {
        auto e = ended(kind);
        {
            ssh::LoginTurn turn(t, as_main, {});
            turn.failed(e);
        }
        CHECK_FALSE(e.refused_at.has_value());
        CHECK_FALSE(told(t));
    }
    // A jump host's refusal met on the way isn't this login's.
    {
        ssh::LoginTurn turn(t, as_main, {});
        ssh::Error e(budget::Failure::fatal, "the jump host Main: x didn't accept this user name and password");
        e.problem.kind = ssh::Kind::password_refused;
        turn.failed(e);
    }
    CHECK_FALSE(told(t));
}

TEST_CASE("login turn: one that worked lets the others go at once for a minute; after it the first goes alone, as a changed password asks for") {
    const Clock clock;
    const auto t = login_with("fake-turn-4");
    // Whether another login of `t` goes while one is under way: it is given up as soon as it would wait.
    const auto beside = [&] {
        std::stop_source stop;
        stop.request_stop();
        try {
            const ssh::LoginTurn turn(t, as_main, stop.get_token());
            return true;
        } catch (const ssh::Error& e) {
            CHECK(e.cancelled);
            return false;
        }
    };
    {
        ssh::LoginTurn first(t, as_main, {});
        CHECK_FALSE(beside());
        first.worked();
        CHECK(beside());
    }
    *clock.seconds = 59;
    {
        const ssh::LoginTurn under_way(t, as_main, {});
        CHECK(beside());
    }
    *clock.seconds = 61;
    {
        ssh::LoginTurn alone(t, as_main, {});
        CHECK_FALSE(beside());
        auto e = ended();
        alone.failed(e);
    }
    CHECK(told(t));
    ssh::forget_refusal(t);
    // One that began before a refusal says nothing after it.
    {
        ssh::LoginTurn first(t, as_main, {});
        first.worked();
        ssh::LoginTurn slow(t, as_main, {});
        ssh::LoginTurn refused(t, as_main, {});
        auto e = ended();
        refused.failed(e);
        slow.worked();
    }
    CHECK(told(t));
    ssh::forget_refusal(t);
}
