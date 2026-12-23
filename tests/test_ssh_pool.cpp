#include <doctest/doctest.h>

#include "conn_budget.hpp"
#include "proxy.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;

namespace {

// Logins without a server: counts them, can be slow, can be turned away or fail for good.
struct Logins {
    std::atomic<int> made{0}, now{0}, most_at_once{0}, alive{0};
    std::atomic<int> refuse_first{0};
    // A refusal through a proxy (PROXIES.md 3.4), and the kind it is when nothing else is open.
    std::optional<budget::Failure> proxied;
    bool fatal = false;
    std::chrono::milliseconds takes{0};
    // A server that takes `cap` connections (0: any): a login past them is turned away. A login gate:
    // a login that started while `gate` others were logging in is turned away (0: none). What the
    // server says as it turns one away, whether that comes before its hello, and who turns it away;
    // the hello of the logins that work (LIMITS.md 3.12).
    int cap = 0;
    int gate = 0;
    std::string said;
    bool before_hello = false;
    bool ended = false; // it ends the handshake itself (ssh::Error::ended)
    budget::From from = budget::From::server;
    std::string hello;
    std::mutex mutex; // the cap's check and the login's place among the alive, together
    // Called with a login's number as it starts (before `takes`), and as its session's hello is read
    // once it worked (the pool's look at a login that worked): a test holds a login at either. Empty:
    // none. Set before the logins start.
    std::function<void(int)> starting;
    std::function<void(int)> hello_read;

    struct Fake : ssh::Session {
        explicit Fake(Logins& l, int id) : logins(l), id(id) { ++logins.alive; }
        ~Fake() override { --logins.alive; }
        Fake(const Fake&) = delete;
        Fake& operator=(const Fake&) = delete;
        sftp::Client& sftp() override { throw std::logic_error("no SFTP in this test"); }
        std::string hello() override {
            if (logins.hello_read) logins.hello_read(id);
            return logins.hello;
        }
        Logins& logins;
        int id;
    };

    [[nodiscard]] ssh::Error turned_away(const std::string& what) const {
        ssh::Error e(budget::Failure::refused, what, proxied);
        e.from = from;
        e.before_hello = before_hello;
        e.said = said;
        e.ended = ended;
        return e;
    }

    ssh::Pool::Connect connect() {
        return [this]() -> std::unique_ptr<ssh::Session> {
            int id = ++made;
            int at_once = ++now;
            int seen = most_at_once.load();
            while (at_once > seen && !most_at_once.compare_exchange_weak(seen, at_once)) {
            }
            if (starting) starting(id);
            std::this_thread::sleep_for(takes);
            --now;
            if (refuse_first-- > 0) {
                throw turned_away(proxied ? "the proxy 127.0.0.1:1080 closed the connection before it answered"
                                          : "Failed getting banner");
            }
            if (gate > 0 && at_once > gate) throw turned_away("SSH handshake with x failed");
            if (fatal) throw ssh::Error(budget::Failure::fatal, "the password was refused");
            std::scoped_lock lock(mutex);
            if (cap > 0 && alive >= cap) throw turned_away("SSH handshake with x failed: too many");
            return std::make_unique<Fake>(*this, id);
        };
    }
};

ssh::Pool::Options options(int limit, int logins_at_once = 4) {
    ssh::Pool::Options o;
    o.limit = limit;
    o.logins_at_once = logins_at_once;
    o.retry_refused = {1ms, 1ms, 1ms};
    o.idle_timer = false;
    return o;
}

int id_of(const ssh::Pool::Lease& lease) { return dynamic_cast<const Logins::Fake&>(*lease).id; }

// The pool rule's clock, moved by hand (Pool::Options::clock).
struct Hands {
    std::shared_ptr<std::atomic<std::int64_t>> ms = std::make_shared<std::atomic<std::int64_t>>(0);
    [[nodiscard]] std::function<ssh::Pool::Clock::time_point()> clock() const {
        return [ms = ms] { return ssh::Pool::Clock::time_point{} + 1h + std::chrono::milliseconds(ms->load()); };
    }
    void move(std::chrono::milliseconds by) const { *ms += by.count(); }
};

// A point a test holds a thread at (here) until it lets go, and sees the thread got there (reached).
// Neither waits more than 10 s: a test that fails leaves no thread held for good.
struct Hold {
    std::atomic<bool> got_there{false};
    std::atomic<bool> go{false};
    void here() {
        got_there = true;
        const auto end = std::chrono::steady_clock::now() + 10s;
        while (!go && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
    }
    [[nodiscard]] bool reached() const {
        const auto end = std::chrono::steady_clock::now() + 10s;
        while (!got_there && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(1ms);
        return got_there;
    }
    void let_go() { go = true; }
};

// A rule's clock 100 s further on at each look: no candidate and no pause lasts from one look to the
// next (tests of what the pool did before the rule).
std::function<ssh::Pool::Clock::time_point()> racing() {
    auto s = std::make_shared<std::atomic<std::int64_t>>(0);
    return [s] { return ssh::Pool::Clock::time_point{} + std::chrono::seconds(s->fetch_add(100)); };
}

// What one acquire came to: a lease, or the error it threw.
struct Outcome {
    bool leased = false;
    bool thrown = false;
    bool not_now = false; // Error::not_now
};
template <class Acquire>
Outcome outcome_of(Acquire&& acquire) {
    Outcome o;
    try {
        o.leased = std::forward<Acquire>(acquire)().has_value();
    } catch (const ssh::Error& e) {
        o.thrown = true;
        o.not_now = e.not_now;
    }
    return o;
}

// What a pool reported (Pool::on_refusal).
struct Heard {
    std::mutex mutex;
    std::vector<ssh::Report> reports;
    ssh::Pool::OnRefusal hook() {
        return [this](const ssh::Report& r) {
            std::scoped_lock lock(mutex);
            reports.push_back(r);
        };
    }
    std::size_t count() {
        std::scoped_lock lock(mutex);
        return reports.size();
    }
    ssh::Report last() {
        std::scoped_lock lock(mutex);
        return reports.empty() ? ssh::Report{} : reports.back();
    }
};

} // namespace

TEST_CASE("ssh pool: Cancel cuts only a Test's own login; the caller waiting behind it then logs in itself, and nothing is learned (ADD-SERVER.md 5.3)") {
    Logins logins;
    std::atomic<int> connects{0};
    std::atomic<bool> stoppable{false}; // the last connect was given a stop that can come
    std::atomic<bool> held{false};      // a connect that never answers is under way
    std::atomic<bool> answers{false};   // the server answers
    const auto connect = [&, make = logins.connect()](const std::stop_token& stop) -> std::unique_ptr<ssh::Session> {
        ++connects;
        stoppable = stop.stop_possible();
        const auto end = std::chrono::steady_clock::now() + 20s;
        while (!answers) {
            held = true;
            if (stop.stop_requested()) throw ssh::cancelled_error();
            if (std::chrono::steady_clock::now() > end) throw ssh::Error(budget::Failure::other, "no answer");
            std::this_thread::sleep_for(1ms);
        }
        return make();
    };
    auto o = options(4);
    o.one_until_worked = true;
    ssh::Pool pool(ssh::Pool::StoppableConnect(connect), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    std::stop_source cancel;
    bool test_ended_empty = false;
    Outcome behind;
    const auto eventually = [](const std::function<bool()>& done) {
        for (const auto end = std::chrono::steady_clock::now() + 20s; !done() && std::chrono::steady_clock::now() < end;) {
            std::this_thread::sleep_for(1ms);
        }
        return done();
    };
    {
        std::jthread test([&] { test_ended_empty = !pool.acquire_new(cancel.get_token(), std::nullopt, true).has_value(); });
        CHECK(eventually([&] { return held.load(); }));
        CHECK(stoppable);
        const std::stop_source of_its_own; // it could stop too: a folder closed, a download paused
        std::jthread browse([&] { behind = outcome_of([&] { return pool.acquire(of_its_own.get_token()); }); });
        CHECK(eventually([&] { return pool.waiting() > 0; }));
        cancel.request_stop();
        test.join();
        CHECK(test_ended_empty);
        CHECK(eventually([&] { return connects >= 2; })); // the one behind it goes on by itself
        CHECK_FALSE(stoppable); // and its login is never cut: the pool keeps it for the next caller
        answers = true;
    }
    CHECK(behind.leased);
    CHECK(heard.count() == 0);
    CHECK_FALSE(pool.remembered().has_value());
    CHECK_FALSE(pool.trouble("cancelled").has_value());
    CHECK(pool.open() == 1);
}

TEST_CASE("ssh pool: a Test that is cancelled leaves the refusal remembered before it as it was") {
    Logins logins;
    std::atomic<bool> refuses{true};
    std::stop_source cancel;
    ssh::Pool pool(ssh::Pool::StoppableConnect([&](const std::stop_token&) -> std::unique_ptr<ssh::Session> {
                       if (!refuses) {
                           cancel.request_stop();
                           throw ssh::cancelled_error();
                       }
                       ssh::Error e(budget::Failure::fatal, "it refused the password");
                       e.problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
                       throw e;
                   }),
                   options(4));
    CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
    const auto kept = [&pool] {
        const auto r = pool.remembered();
        return r ? std::pair{r->at, std::string(r->error.what())} : std::pair{std::chrono::system_clock::time_point{}, std::string("none")};
    };
    const auto before = kept();
    CHECK(before.second == "it refused the password");
    refuses = false;
    CHECK_FALSE(pool.acquire_new(cancel.get_token(), std::nullopt, true).has_value());
    CHECK(kept() == before);
}

TEST_CASE("ssh pool: a returned connection is used again, not logged in anew") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(4));
    int first = 0;
    {
        auto lease = pool.acquire();
        REQUIRE(lease);
        first = id_of(*lease);
        CHECK(pool.open() == 1);
    }
    CHECK(pool.idle() == 1);
    auto again = pool.acquire();
    REQUIRE(again);
    CHECK(id_of(*again) == first);
    CHECK(logins.made == 1);
}

TEST_CASE("ssh pool: no more than the limit open; a waiter gets the next one back") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(2));
    auto a = pool.acquire();
    auto b = pool.acquire();
    REQUIRE(a);
    REQUIRE(b);
    std::atomic<bool> got = false;
    std::jthread waiter([&] {
        auto c = pool.acquire();
        got = c.has_value();
    });
    std::this_thread::sleep_for(50ms);
    CHECK_FALSE(got);
    CHECK(pool.open() == 2);
    a->release();
    waiter.join();
    CHECK(got);
    CHECK(logins.made == 2); // the waiter took the returned one
}

TEST_CASE("ssh pool: logins at once are capped, whatever the limit") {
    Logins logins;
    logins.takes = 40ms;
    ssh::Pool pool(logins.connect(), options(8, 3));
    std::vector<std::optional<ssh::Pool::Lease>> leases(8);
    {
        std::vector<std::jthread> threads;
        for (auto& l : leases) threads.emplace_back([&pool, &l] { l = pool.acquire(); });
    }
    CHECK(std::ranges::all_of(leases, [](const auto& l) { return l.has_value(); }));
    CHECK(logins.made == 8);
    CHECK(logins.most_at_once <= 3);
    CHECK(logins.most_at_once >= 2);
}

TEST_CASE("ssh pool: a handshake the server ends itself beside idle connections teaches no limit, and its words are the answer (ADD-SERVER.md 5.6)") {
    Logins logins;
    const Hands hands;
    auto o = options(12);
    o.clock = hands.clock();
    o.retry_refused.clear(); // one try each time
    ssh::Pool pool(logins.connect(), o);
    {
        auto a = pool.acquire();
        auto b = pool.acquire_new();
        REQUIRE((a && b));
    }
    REQUIRE(pool.idle() == 2); // which the server may have closed long ago
    logins.refuse_first = 100;
    logins.ended = true;
    logins.said = "Shutting down";
    for (int i = 0; i < 3; ++i) {
        try {
            (void)pool.acquire_new({}, std::nullopt, true);
            FAIL("no error");
        } catch (const ssh::Error& e) {
            CHECK(std::string_view(e.what()) == "Failed getting banner"); // the server's, not a limit's
        }
        hands.move(10s); // past the pause after a refusal
        CHECK(pool.limit() == 12);
    }
    CHECK(logins.made == 5); // each asked the server
}

TEST_CASE("ssh pool: a turned-away login is tried again; a refused one isn't") {
    SUBCASE("refused twice, then in") {
        Logins logins;
        logins.refuse_first = 2;
        ssh::Pool pool(logins.connect(), options(2));
        auto lease = pool.acquire();
        CHECK(lease);
        CHECK(logins.made == 3);
    }
    SUBCASE("refused every time: the refusal, after the retries") {
        Logins logins;
        logins.refuse_first = 100;
        ssh::Pool pool(logins.connect(), options(2));
        try {
            (void)pool.acquire();
            FAIL("no error");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::refused);
        }
        CHECK(logins.made == 4); // first try + 3 retries
        CHECK(pool.open() == 0);
    }
    SUBCASE("a fatal error at once") {
        Logins logins;
        logins.fatal = true;
        ssh::Pool pool(logins.connect(), options(2));
        CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
        CHECK(logins.made == 1);
    }
}

TEST_CASE("ssh pool: through a proxy a refusal is a cap only while another connection is open (PROXIES.md 3.4)") {
    using budget::Failure;
    const auto kind_of = [](ssh::Pool& pool) -> std::optional<Failure> {
        try {
            (void)pool.acquire();
        } catch (const ssh::Error& e) {
            return e.kind;
        }
        return std::nullopt;
    };
    // The retries beside an open connection go on as they did: no pause of the rule's holds them.
    auto o = options(4);
    o.clock = racing();
    for (const Failure alone : {Failure::other, Failure::fatal}) {
        CAPTURE(static_cast<int>(alone));
        // Nothing else open: what it is alone, at once (ssh -D closes without a word for a server
        // that is down), neither retried nor a limit to learn.
        Logins logins;
        logins.proxied = alone;
        logins.refuse_first = 100;
        ssh::Pool pool(logins.connect(), o);
        CHECK(kind_of(pool) == alone);
        CHECK(logins.made == 1);
        // An idle connection is one open beside it (it holds the proxy's place between two files
        // of a download): a cap, retried and then a refusal.
        logins.refuse_first = 0;
        REQUIRE(pool.acquire()); // given back at once
        CHECK(pool.idle() == 1);
        logins.refuse_first = 100;
        try {
            (void)pool.acquire_new();
            FAIL("no error");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == Failure::refused);
            CHECK(std::string_view(e.what()).starts_with("the proxy 127.0.0.1:1080 closed"));
        }
        CHECK(logins.made == 6); // first try + 3 retries
    }
    // Another one in use: a cap, retried and then a refusal, as the server's own.
    Logins logins;
    logins.proxied = Failure::fatal;
    ssh::Pool pool(logins.connect(), o);
    auto held = pool.acquire();
    REQUIRE(held);
    logins.refuse_first = 2;
    auto second = pool.acquire(); // refused twice, then in
    REQUIRE(second);
    CHECK(logins.made == 4);
    logins.refuse_first = 100;
    CHECK(kind_of(pool) == Failure::refused);
    CHECK(logins.made == 8); // first try + 3 retries
    // With it given back, alone again.
    held.reset();
    second.reset();
    pool.trim_idle(0);
    CHECK(kind_of(pool) == Failure::fatal);
    CHECK(logins.made == 9);
    // A refusal not through a proxy is one, alone or not.
    Logins plain;
    plain.refuse_first = 100;
    ssh::Pool direct(plain.connect(), options(4));
    CHECK(kind_of(direct) == Failure::refused);
}

TEST_CASE("ssh pool: through a proxy a refusal beside other logins under way waits for theirs (PROXIES.md 3.4)") {
    using budget::Failure;
    // A cold pool's walk and workers log in at once; a proxy that allows one connection turns the
    // others away before any is in use. One of them working makes it a cap (live 14(a)); all of
    // them turned away is the proxy's answer alone, for each, without waiting on each other.
    for (const bool one_works : {true, false}) {
        CAPTURE(one_works);
        Logins logins; // for Fake
        std::atomic<int> made{0};
        ssh::Pool::Connect connect = [&]() -> std::unique_ptr<ssh::Session> {
            const int id = ++made;
            if (id == 1 && one_works) {
                std::this_thread::sleep_for(150ms); // the one the proxy let through: a slow login
                return std::make_unique<Logins::Fake>(logins, id);
            }
            std::this_thread::sleep_for(id == 1 ? 150ms : 10ms);
            throw ssh::Error(Failure::refused, "the proxy doesn't allow connections to box.invalid:23", Failure::fatal);
        };
        auto o = options(4);
        o.clock = racing(); // no pause of the rule's between the retries
        ssh::Pool pool(std::move(connect), o);
        std::atomic<int> got{0}, done{0};
        std::atomic<bool> release{false};
        std::array<std::optional<Failure>, 3> kinds{};
        {
            std::vector<std::jthread> callers;
            for (auto& kind : kinds) {
                callers.emplace_back([&, slot = &kind] {
                    try {
                        auto lease = pool.acquire();
                        if (lease) ++got;
                        ++done;
                        while (!release) std::this_thread::sleep_for(5ms); // in use while the others decide
                    } catch (const ssh::Error& e) {
                        *slot = e.kind;
                        ++done;
                    }
                });
            }
            for (int waited = 0; done < 3 && waited < 1000; ++waited) std::this_thread::sleep_for(5ms);
            CHECK(done == 3);
            release = true;
        }
        const auto count = [&](Failure kind) { return std::ranges::count(kinds, std::optional(kind)); };
        if (one_works) {
            CHECK(got == 1);
            CHECK(count(Failure::refused) == 2); // a cap: tried again, then a refusal to learn from
            CHECK(count(Failure::fatal) == 0);
            CHECK(made == 1 + 2 * 4); // the others: first try + 3 retries each
        } else {
            CHECK(got == 0);
            CHECK(count(Failure::fatal) == 3);
            CHECK(made == 3); // none tried again
        }
    }
}

TEST_CASE("ssh pools: a server whose proxy changed gets a new pool") {
    ssh::Pools pools;
    ssh::Target t;
    t.user = "u";
    t.host = "example.invalid";
    t.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 9050, .user = {}, .password = {}};
    CHECK_FALSE(pools.has("srv", t));
    const auto first = pools.get("srv", t, 2);
    CHECK(pools.has("srv", t)); // -v's route line said once per command (cli_download)
    CHECK(pools.get("srv", t, 2) == first);
    for (auto change : {+[](ssh::Target& x) { x.proxy.port = 9051; }, +[](ssh::Target& x) { x.proxy.user = "alice"; },
                        +[](ssh::Target& x) { x.proxy.password = "fake-pw"; },
                        +[](ssh::Target& x) { x.proxy.kind = proxy::Kind::http; },
                        +[](ssh::Target& x) { x.proxy = proxy::Proxy{}; }}) {
        auto other = t;
        change(other);
        CHECK_FALSE(pools.has("srv", other));
        const auto pool = pools.get("srv", other, 2);
        CHECK(pool != first);
        CHECK(pools.get("srv", t, 2) != pool); // and back again: another one
    }
}

TEST_CASE("ssh pool: broken sessions and idle ones are closed") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(4));
    {
        auto lease = pool.acquire();
        REQUIRE(lease);
        lease->broken();
    }
    CHECK(pool.open() == 0);
    CHECK(logins.alive == 0);

    { auto lease = pool.acquire(); }
    CHECK(pool.idle() == 1);
    pool.close_idle(ssh::Pool::Clock::now()); // not idle a minute yet
    CHECK(pool.idle() == 1);
    pool.close_idle(ssh::Pool::Clock::now() + 61s);
    CHECK(pool.idle() == 0);
    CHECK(logins.alive == 0);
}

TEST_CASE("ssh pool: lowering the limit closes idle connections over it") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(4));
    {
        auto a = pool.acquire();
        auto b = pool.acquire();
        auto c = pool.acquire();
    }
    CHECK(pool.idle() == 3);
    pool.set_limit(1);
    CHECK(pool.idle() == 1);
    CHECK(logins.alive == 1);
    auto a = pool.acquire(); // the one left
    CHECK(a);
    CHECK(logins.made == 3);
    std::stop_source stop;
    stop.request_stop();
    CHECK_FALSE(pool.acquire(stop.get_token())); // no room for another
}

TEST_CASE("ssh pool: a waiting borrower stops when asked") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(1));
    auto held = pool.acquire();
    REQUIRE(held);
    std::stop_source stop;
    std::optional<ssh::Pool::Lease> got;
    std::atomic<bool> returned = false;
    std::jthread waiter([&] {
        got = pool.acquire(stop.get_token());
        returned = true;
    });
    std::this_thread::sleep_for(30ms);
    CHECK_FALSE(returned);
    stop.request_stop();
    waiter.join();
    CHECK_FALSE(got);
}

TEST_CASE("ssh pool: the most recently used idle connection stays longer than the others") {
    Logins logins;
    auto o = options(4);
    o.idle_close = 15s;
    o.keep_newest = 60s;
    ssh::Pool pool(logins.connect(), o);
    {
        auto a = pool.acquire();
        auto b = pool.acquire();
        REQUIRE(a);
        REQUIRE(b);
        a->release();
        std::this_thread::sleep_for(5ms);
        b->release(); // the most recently used
    }
    CHECK(pool.idle() == 2);
    pool.close_idle(ssh::Pool::Clock::now() + 16s);
    CHECK(pool.idle() == 1);
    pool.close_idle(ssh::Pool::Clock::now() + 59s);
    CHECK(pool.idle() == 1);
    auto again = pool.acquire();
    REQUIRE(again);
    CHECK(id_of(*again) == 2);
    again->release();
    pool.close_idle(ssh::Pool::Clock::now() + 61s);
    CHECK(pool.idle() == 0);
    // As the program's pools are made.
    CHECK(ssh::Pools::download_options(4).keep_newest == 60s);
    CHECK(ssh::Pools::download_options(4).idle_close == 15s);
    CHECK(ssh::Pools::download_options(4).retry_refused.empty());
}

TEST_CASE("ssh pool: a caller may bring its own pauses for turned-away logins") {
    Logins logins;
    logins.refuse_first = 2;
    auto o = options(2);
    o.retry_refused = {}; // the pool's own: none, as downloads have it
    ssh::Pool pool(logins.connect(), o);
    CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
    CHECK(logins.made == 1);
    const std::array pauses{1ms, 1ms};
    auto lease = pool.acquire({}, pauses);
    CHECK(lease);
    CHECK(logins.made == 3); // the refusal left, then in
    CHECK(ssh::interactive_retry.size() == 4);
    CHECK(ssh::interactive_retry.front() == 500ms);
    CHECK(ssh::interactive_retry.back() == 4s);
}

TEST_CASE("ssh pool: a new login on request, an idle connection closed to make room") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(2));
    {
        auto a = pool.acquire();
        auto b = pool.acquire();
        REQUIRE((a && b));
    }
    CHECK(pool.idle() == 2);
    // Full: the oldest idle connection goes, never one handed out.
    auto fresh = pool.acquire_new();
    REQUIRE(fresh);
    CHECK(id_of(*fresh) == 3);
    CHECK_FALSE(fresh->reused());
    CHECK(logins.alive == 2);
    CHECK(pool.open() == 2);
    // Room under the limit: no connection closed.
    fresh.reset();
    auto held = pool.acquire();
    REQUIRE(held);
    pool.set_limit(3);
    auto another = pool.acquire_new();
    REQUIRE(another);
    CHECK(id_of(*another) == 4);
    CHECK(logins.alive == 3);
    // Nothing idle and no room: it waits, and stops when asked.
    std::stop_source stop;
    std::jthread stopper([&] {
        std::this_thread::sleep_for(20ms);
        stop.request_stop();
    });
    auto third = pool.acquire();
    REQUIRE(third);
    CHECK_FALSE(pool.acquire_new(stop.get_token()));
}

TEST_CASE("ssh pool: hash commands take turns, as many at once as the server allows") {
    Logins logins;
    auto o = options(4);
    o.hashes_at_once = 2;
    ssh::Pool pool(logins.connect(), o);
    CHECK(pool.hashes_at_once() == 2);
    auto first = pool.hash_turn();
    auto second = pool.hash_turn();
    REQUIRE((first && second));
    // A third waits for one to end.
    std::atomic<bool> got{false};
    std::jthread third([&] {
        auto turn = pool.hash_turn();
        got = turn.has_value();
    });
    std::this_thread::sleep_for(30ms);
    CHECK_FALSE(got);
    first.reset();
    third.join();
    CHECK(got);
    // A waiter stops when asked.
    auto again = pool.hash_turn();
    std::stop_source stop;
    stop.request_stop();
    CHECK_FALSE(pool.hash_turn(stop.get_token()));
    CHECK(ssh::hashes_at_once_for("u123-sub1.Your-StorageBox.de") == 2);
    CHECK(ssh::hashes_at_once_for("65.21.224.123") == 1);
}

TEST_CASE("ssh pool: the hash check is asked once; one that may pass is asked again after a while") {
    Logins logins;
    auto o = options(2);
    o.find_check_expiry = 0ms;
    ssh::Pool pool(logins.connect(), o);
    int asked = 0;
    auto check = [&](bool lasting) {
        return [&asked, lasting]() -> std::optional<ssh::HashCheck> {
            ++asked;
            return ssh::HashCheck{.works = lasting, .z = true, .home = "/home/u", .answer = "md5sum -z", .failure = {},
                                  .lasting = lasting};
        };
    };
    REQUIRE(pool.hash_check({}, check(true)));
    REQUIRE(pool.hash_check({}, check(true)));
    CHECK(asked == 1); // for the pool's life
    // Replaced by a login that failed later, then dropped.
    pool.set_hash_check(ssh::HashCheck{.works = false, .z = false, .home = {}, .answer = "refused the login",
                                       .failure = ssh::HashFailure::login, .lasting = true});
    const ssh::HashCheck refused{.works = false, .z = false, .home = {}, .answer = "refused the login",
                                 .failure = ssh::HashFailure::login, .lasting = true};
    CHECK(pool.hash_check({}, check(true)) == refused);
    CHECK(asked == 1);
    pool.set_hash_check(std::nullopt);
    REQUIRE(pool.hash_check({}, check(false)));
    CHECK(asked == 2);
    REQUIRE(pool.hash_check({}, check(false)));
    CHECK(asked == 3); // not lasting: held only find_check_expiry
    // A refusal (already asked again on a new login): held as one that may pass, so an account
    // that refuses every command costs no login per verification.
    auto o2 = options(2);
    ssh::Pool other(logins.connect(), o2);
    const auto refused_answer = [&asked]() -> std::optional<ssh::HashCheck> {
        ++asked;
        return ssh::HashCheck{.works = false, .z = false, .home = {}, .answer = "the server refused to run the command",
                              .failure = ssh::HashFailure::refused, .lasting = false};
    };
    REQUIRE(other.hash_check({}, refused_answer));
    REQUIRE(other.hash_check({}, refused_answer));
    CHECK(asked == 4);
    ssh::Pool brief(logins.connect(), o);
    REQUIRE(brief.hash_check({}, refused_answer));
    REQUIRE(brief.hash_check({}, refused_answer));
    CHECK(asked == 6);
}

TEST_CASE("ssh pools: a login that failed for good is kept until the server's Test drops it") {
    ssh::Pools pools;
    ssh::Target t;
    t.user = "u";
    t.host = "example.invalid";
    auto pool = pools.get("srv", t, 2); // no login until a lease is asked for
    int asked = 0;
    const auto check = [&asked]() -> std::optional<ssh::HashCheck> {
        ++asked;
        return ssh::HashCheck{.works = false, .z = false, .home = {}, .answer = "the host key isn't trusted yet",
                              .failure = ssh::HashFailure::login, .lasting = true};
    };
    REQUIRE(pool->hash_check({}, check));
    REQUIRE(pool->hash_check({}, check));
    CHECK(asked == 1);
    pools.forget_hash_check("other"); // another server's: nothing
    REQUIRE(pool->hash_check({}, check));
    CHECK(asked == 1);
    pools.forget_hash_check("srv");
    REQUIRE(pool->hash_check({}, check));
    CHECK(asked == 2);
}

TEST_CASE("ssh pool: a click after a refused login lets Verify ask again; an answer the server gave stays") {
    Logins logins;
    ssh::Pool pool(logins.connect(), options(2));
    int asked = 0;
    const auto check = [&asked]() -> std::optional<ssh::HashCheck> {
        ++asked;
        return ssh::HashCheck{.works = true, .z = true, .home = "/home/u", .answer = "md5sum -z", .failure = {}, .lasting = true};
    };
    pool.set_hash_check(ssh::HashCheck{.works = false, .z = false, .home = {}, .answer = "it refused the password",
                                       .failure = ssh::HashFailure::login, .lasting = true});
    pool.try_again();
    const auto now = pool.hash_check({}, check);
    REQUIRE(now.has_value());
    if (now) CHECK(now->works);
    CHECK(asked == 1);
    pool.try_again();
    REQUIRE(pool.hash_check({}, check));
    CHECK(asked == 1); // kept: a click costs no other question
    // Nor is one asked again that the server answered with no.
    pool.set_hash_check(ssh::HashCheck{.works = false, .z = false, .home = {}, .answer = "no md5sum",
                                       .failure = ssh::HashFailure::no_checksums, .lasting = true});
    pool.try_again();
    const auto none = pool.hash_check({}, check);
    REQUIRE(none.has_value());
    if (none) CHECK_FALSE(none->works);
    CHECK(asked == 1);
}

TEST_CASE("ssh pool: previews don't keep a jump host's refused login: jump.cpp does, and the jump host's save ends it there") {
    int logins = 0;
    ssh::Pool pool([&logins]() -> std::unique_ptr<ssh::Session> {
        ++logins;
        ssh::Error e(budget::Failure::fatal, "the jump host Main refused the login (u): it refused the password");
        e.problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
        e.from = budget::From::jump_host;
        throw e;
    }, options(2));
    CHECK_THROWS_AS((void)pool.acquire_remembered(), ssh::Error);
    CHECK_THROWS_AS((void)pool.acquire_remembered(), ssh::Error);
    CHECK(logins == 2); // asked of jump.cpp each time, which makes no login of its own
}

// ---- what a refusal teaches (LIMITS.md 3.3) ---------------------------------------------------

TEST_CASE("ssh pool: a refusal is reported with what was known where it happened: open, alone, who, the hello, the words") {
    Logins logins;
    logins.hello = "SSH-2.0-mod_sftp";
    Hands hands;
    auto o = options(4);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    auto held = pool.acquire();
    REQUIRE(held);
    { auto idle = pool.acquire_new(); } // one in use and one idle: 2 open
    REQUIRE(pool.idle() == 1);
    // The server's own: its words, before its hello.
    logins.refuse_first = 1;
    logins.said = "Not allowed at this time";
    logins.before_hello = true;
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
    REQUIRE(heard.count() == 1);
    auto r = heard.last();
    CHECK(r.refusal.open == 2);
    CHECK(r.refusal.alone());
    CHECK(r.refusal.from == budget::From::server);
    CHECK(r.refusal.before_hello);
    CHECK(r.refusal.hello == "SSH-2.0-mod_sftp");
    CHECK(r.refusal.said == "Not allowed at this time");
    CHECK(r.verdict.lesson == budget::Lesson::gate);
    CHECK(r.what == "Failed getting banner");
    // The proxy's own answer, beside the open ones (Pool::beside_working, PROXIES.md 3.4): a cap
    // candidate, with no words of the server's.
    hands.move(10min);
    logins.refuse_first = 1;
    logins.said.clear();
    logins.before_hello = false;
    logins.from = budget::From::proxy;
    logins.proxied = budget::Failure::fatal;
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
    REQUIRE(heard.count() == 2);
    r = heard.last();
    CHECK(r.refusal.from == budget::From::proxy);
    CHECK(r.refusal.open == 2);
    CHECK(r.verdict.lesson == budget::Lesson::candidate);
    // With nothing open the proxy's answer is what it is alone, never reported (PROXIES.md 3.4).
    held.reset();
    pool.trim_idle(0);
    logins.refuse_first = 1;
    try {
        (void)pool.acquire();
        FAIL("no error");
    } catch (const ssh::Error& e) {
        CHECK(e.kind == budget::Failure::fatal);
    }
    CHECK(heard.count() == 2);
}

TEST_CASE("ssh pool: alone means no other connect at any time during this one's, logins pausing between tries not counted") {
    // Login 1 is turned away at once and pauses; login 2 connects during that pause and is turned
    // away alone. Then login 3 connects slowly and works, login 4 starts while it connects and is
    // turned away after it ended: the server saw them together.
    Logins logins;
    std::atomic<int> made{0};
    ssh::Pool::Connect connect = [&]() -> std::unique_ptr<ssh::Session> {
        const int id = ++made;
        std::this_thread::sleep_for(id == 4 ? 100ms : id == 5 ? 200ms : 5ms);
        if (id == 3 || id == 4) return std::make_unique<Logins::Fake>(logins, id);
        throw ssh::Error(budget::Failure::refused, "Failed getting banner");
    };
    auto o = options(4);
    o.retry_refused = {300ms};
    ssh::Pool pool(std::move(connect), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    const std::span<const std::chrono::milliseconds> no_retry{};
    std::atomic<bool> first_in{false};
    {
        // 1 is turned away at 5 ms and pauses 300 ms; 2 connects at 60 ms and is turned away; 1
        // tries again as 3, which works.
        std::jthread first([&] { first_in = pool.acquire().has_value(); });
        std::this_thread::sleep_for(60ms);
        CHECK_THROWS_AS((void)pool.acquire({}, no_retry), ssh::Error);
    }
    CHECK(first_in);
    REQUIRE(heard.count() == 2);
    CHECK(heard.reports[0].refusal.alone());
    CHECK(heard.reports[1].refusal.alone()); // 1 was pausing, not connecting
    std::atomic<bool> fourth_in{false};
    {
        // 4 connects for 100 ms and works; 5 starts 30 ms in and is turned away at 230 ms, after 4
        // ended: the server saw them together.
        std::jthread fourth([&] { fourth_in = pool.acquire_new({}, no_retry).has_value(); });
        std::this_thread::sleep_for(30ms);
        CHECK_THROWS_AS((void)pool.acquire_new({}, no_retry), ssh::Error);
    }
    CHECK(fourth_in);
    REQUIRE(heard.count() == 3);
    CHECK(heard.reports[2].refusal.others == 1);
    CHECK(heard.reports[2].verdict.lesson == budget::Lesson::crowd);
    // One that started after it and ended before its refusal counts too (another pool: this one
    // logs in one at a time now).
    std::atomic<int> later_made{0};
    ssh::Pool::Connect later = [&]() -> std::unique_ptr<ssh::Session> {
        const int id = ++later_made;
        std::this_thread::sleep_for(id == 1 ? 200ms : 50ms);
        if (id == 2) return std::make_unique<Logins::Fake>(logins, id);
        throw ssh::Error(budget::Failure::refused, "Failed getting banner");
    };
    ssh::Pool second(std::move(later), o);
    Heard second_heard;
    second.on_refusal(second_heard.hook());
    std::atomic<bool> second_in{false};
    {
        std::jthread first([&] { CHECK_THROWS_AS((void)second.acquire({}, no_retry), ssh::Error); }); // 1: 0-200 ms
        std::this_thread::sleep_for(30ms);
        second_in = second.acquire_new({}, no_retry).has_value(); // 2: 30-80 ms, works
    }
    CHECK(second_in);
    REQUIRE(second_heard.count() == 1);
    CHECK(second_heard.reports[0].refusal.others == 1);
}

TEST_CASE("ssh pool: one at a time, a caller waiting its turn is told 'not now' when the login ahead of it is turned away") {
    Logins logins;
    Hands hands;
    auto o = options(4);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    auto held = pool.acquire(); // open: a pause applies
    REQUIRE(held);
    // A gate's words: one at a time from now on; past its pause.
    logins.refuse_first = 1;
    logins.said = "Not allowed at this time";
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
    REQUIRE(heard.last().verdict.one_at_a_time);
    hands.move(1s);
    // The next login is slow and turned away; a caller that comes meanwhile waits for its turn,
    // and when the pause starts it is told "not now" with no login of its own.
    logins.refuse_first = 1;
    logins.takes = 150ms;
    Outcome waited;
    {
        std::jthread ahead([&] { CHECK_THROWS_AS((void)pool.acquire(), ssh::Error); });
        std::this_thread::sleep_for(40ms);
        waited = outcome_of([&] { return pool.acquire(); });
    }
    REQUIRE(waited.thrown);
    CHECK(waited.not_now);
    CHECK(logins.made == 3); // the held one, the gate's, the one ahead
    CHECK(heard.count() == 2);
}

TEST_CASE("ssh pool: after a crowd's refusal logins go one at a time, back to the pool's own after 4 that worked") {
    Logins logins;
    logins.takes = 60ms;
    logins.gate = 1; // a login that starts while another logs in is turned away
    auto o = options(8);
    o.retry_refused = std::vector<std::chrono::milliseconds>(10, 1ms);
    o.clock = racing(); // no pause holds the retries: one at a time is what is looked at
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    std::vector<std::optional<ssh::Pool::Lease>> leases(2);
    {
        std::vector<std::jthread> callers;
        for (auto& l : leases) callers.emplace_back([&pool, &l] { l = pool.acquire(); });
    }
    CHECK(std::ranges::all_of(leases, [](const auto& l) { return l.has_value(); }));
    REQUIRE(heard.count() >= 1);
    CHECK(heard.reports[0].verdict.lesson == budget::Lesson::crowd);
    CHECK(heard.reports[0].verdict.one_at_a_time);
    // Logins meanwhile one at a time: the gate turns none away.
    const auto refusals = heard.count();
    logins.most_at_once = 0;
    std::vector<std::optional<ssh::Pool::Lease>> more(2);
    {
        std::vector<std::jthread> callers;
        for (auto& l : more) callers.emplace_back([&pool, &l] { l = pool.acquire(); });
    }
    CHECK(std::ranges::all_of(more, [](const auto& l) { return l.has_value(); }));
    CHECK(logins.most_at_once == 1);
    CHECK(heard.count() == refusals);
    // 4 have worked since: the pool's own logins at once again.
    logins.gate = 0;
    logins.most_at_once = 0;
    std::vector<std::optional<ssh::Pool::Lease>> after(3);
    {
        std::vector<std::jthread> callers;
        for (auto& l : after) callers.emplace_back([&pool, &l] { l = pool.acquire(); });
    }
    CHECK(std::ranges::all_of(after, [](const auto& l) { return l.has_value(); }));
    CHECK(logins.most_at_once >= 2);
    // A crowd's own tries again go one at a time too: none of them is turned away again.
    Logins crowd;
    crowd.takes = 60ms;
    crowd.gate = 1;
    ssh::Pool other(crowd.connect(), o);
    Heard other_heard;
    other.on_refusal(other_heard.hook());
    std::vector<std::optional<ssh::Pool::Lease>> four(4);
    {
        std::vector<std::jthread> callers;
        for (auto& l : four) callers.emplace_back([&other, &l] { l = other.acquire(); });
    }
    CHECK(std::ranges::all_of(four, [](const auto& l) { return l.has_value(); }));
    CHECK(other_heard.count() >= 1);
    CHECK(other_heard.count() <= 3);
}

TEST_CASE("ssh pool: a refusal that taught nothing holds new logins back 1, 2, 4 ... 60 s; meanwhile 'not now' makes no login") {
    Logins logins;
    logins.hello = "SSH-2.0-OpenSSH_10.6";
    Hands hands;
    auto o = options(4);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    auto held = pool.acquire(); // one open: data flows on it meanwhile
    REQUIRE(held);
    // An OpenSSH server dropping new connections before its hello (decision 6): its gate.
    logins.refuse_first = 1000;
    logins.before_hello = true;
    std::vector<std::chrono::milliseconds> pauses;
    for (std::size_t step = 0; step < 8; ++step) {
        const int made = logins.made;
        try {
            (void)pool.acquire_new();
            FAIL("no error");
        } catch (const ssh::Error& e) {
            CHECK_FALSE(e.not_now);
        }
        CHECK(logins.made == made + 1);
        REQUIRE(heard.count() == step + 1);
        CHECK(heard.last().verdict.lesson == budget::Lesson::gate);
        pauses.push_back(heard.last().verdict.pause);
        // During the pause: "not now", a refusal that made no login, reported nothing and left
        // nothing behind; an interactive caller's own pauses run out the same way.
        for (const bool interactive : {false, true}) {
            try {
                const std::array waits{1ms, 1ms};
                (void)(interactive ? pool.acquire({}, waits) : pool.acquire());
                FAIL("no error");
            } catch (const ssh::Error& e) {
                CHECK(e.not_now);
                CHECK(e.kind == budget::Failure::refused);
            }
        }
        CHECK(logins.made == made + 1);
        CHECK(heard.count() == step + 1);
        CHECK(pool.open() == 1);
        hands.move(pauses.back());
    }
    CHECK(pauses == std::vector<std::chrono::milliseconds>{1s, 2s, 4s, 8s, 15s, 30s, 60s, 60s});
    // "Not now" made no login: acquire_remembered (previews, Play) doesn't keep it as a login that
    // failed, and logs in once the hold is over.
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
    try {
        (void)pool.acquire_remembered();
        FAIL("no error");
    } catch (const ssh::Error& e) {
        CHECK(e.not_now);
    }
    hands.move(60s);
    const int made_before = logins.made;
    CHECK_THROWS_AS((void)pool.acquire_remembered(), ssh::Error);
    CHECK(logins.made == made_before + 1);
    hands.move(60s);
    // A login that works ends it: the next refusal pauses 1 s again.
    logins.refuse_first = 0;
    REQUIRE(pool.acquire_new());
    logins.refuse_first = 1;
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
    CHECK(heard.last().verdict.pause == 1s);
    // With nothing open there is no pause: the callers' own waits, as before.
    held.reset();
    pool.trim_idle(0);
    logins.refuse_first = 1;
    logins.before_hello = false;
    hands.move(1s);
    CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
    CHECK(heard.last().verdict.lesson == budget::Lesson::nothing_open);
    CHECK(heard.last().verdict.pause == 0ms);
    REQUIRE(pool.acquire()); // at once, no "not now"
}

TEST_CASE("ssh pool: a login gate that never opens costs at most 9 logins in 2 minutes beside an open connection") {
    Logins logins;
    Hands hands;
    auto o = options(4);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    auto held = pool.acquire();
    REQUIRE(held);
    logins.refuse_first = 1'000'000;
    logins.said = "Not allowed at this time";
    // A download's stream asks every 100 ms (each refused range waits its second; with 10 streams).
    int not_now = 0;
    for (int tick = 0; tick <= 1200; ++tick) {
        if (outcome_of([&] { return pool.acquire(); }).not_now) ++not_now;
        hands.move(100ms);
    }
    CHECK(logins.made - 1 <= 9); // at 0, 1, 3, 7, 15, 30, 60 and 120 s
    CHECK(logins.made - 1 >= 7);
    CHECK(not_now + logins.made - 1 == 1201); // every other ask made no login
}

TEST_CASE("ssh pool: a limit confirmed lowers the pool's own at once; a caller waiting for room above it is told 'not now'") {
    Logins logins;
    Hands hands;
    auto o = options(3);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    auto a = pool.acquire();
    auto b = pool.acquire();
    REQUIRE((a && b));
    logins.cap = 2; // the server takes 2
    CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
    CHECK(heard.last().verdict.lesson == budget::Lesson::candidate);
    hands.move(2s); // past its pause
    logins.takes = 200ms; // the confirming login is slow: a caller comes to wait for room meanwhile
    Outcome second;
    Outcome waiter;
    {
        std::jthread confirming([&] { second = outcome_of([&] { return pool.acquire(); }); });
        std::this_thread::sleep_for(60ms);
        std::jthread waiting([&] { waiter = outcome_of([&] { return pool.acquire(); }); });
    }
    REQUIRE(second.thrown);
    CHECK_FALSE(second.not_now);
    REQUIRE(heard.count() == 2);
    CHECK(heard.last().verdict.lesson == budget::Lesson::confirmed);
    CHECK(heard.last().verdict.lowered);
    CHECK(pool.limit() == 2);
    REQUIRE(waiter.thrown);
    CHECK(waiter.not_now);
    CHECK(logins.made == 4); // the waiter made no login
    CHECK(pool.open() == 2);
}

TEST_CASE("ssh pool: a seat taken before its owner followed a limit learned isn't held waiting above it ('not now'); drops() moves on once the hook returned") {
    // Streams back from their rest together take seats while the confirming login is turned away;
    // the owner's budget (fetch::Connections) follows the drop only in the pool's hook, so a seat
    // given just before is over it. Waiting for room in the pool, it was held until a working
    // connection's range ended (test_fetch_grab's "a server that takes 4": 7 seats for a limit of 4).
    Logins logins;
    Hands hands;
    auto o = options(4);
    o.clock = hands.clock();
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    std::vector<std::uint64_t> in_hook; // drops() as the hook saw it
    pool.on_refusal([&](const ssh::Report&) { in_hook.push_back(pool.drops()); });
    auto held = pool.acquire();
    REQUIRE(held);
    const std::uint64_t before = pool.drops();
    CHECK(before == 0);
    logins.cap = 1; // the server takes 1
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error); // alone with 1 open: a candidate
    hands.move(2s);                                        // past its pause
    CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error); // confirmed: 1
    REQUIRE(pool.limit() == 1);
    CHECK(in_hook == std::vector<std::uint64_t>{0, 0}); // the drop counts once the owner has heard of it
    CHECK(pool.drops() == 1);
    const int made = logins.made;
    // Seated before the drop: at the new limit with nothing idle, "not now" at once, no login (held
    // waiting instead, it is stopped after 2 s and fails here).
    Outcome seated_before;
    {
        std::stop_source stopping;
        std::atomic<bool> done{false};
        std::jthread before_drop([&] {
            seated_before = outcome_of([&] { return pool.acquire(stopping.get_token(), std::nullopt, 0, before); });
            done = true;
        });
        for (int i = 0; i < 200 && !done; ++i) std::this_thread::sleep_for(10ms);
        stopping.request_stop();
    }
    CHECK(seated_before.thrown);
    CHECK(seated_before.not_now);
    CHECK(logins.made == made);
    // Seated after it: within the limit its owner gives now, so it waits for the connection in use,
    // and takes it without a login.
    std::atomic<bool> got{false};
    {
        std::jthread after([&] {
            const auto lease = pool.acquire({}, std::nullopt, 0, pool.drops());
            got = lease.has_value() && lease->reused();
        });
        std::this_thread::sleep_for(100ms);
        CHECK_FALSE(got);
        held.reset();
    }
    CHECK(got);
    CHECK(logins.made == made);
}

TEST_CASE("ssh pool: while another grab is connected there, a report says so, and a proxy's refusal with nothing open says why it fails") {
    using budget::Failure;
    Logins logins;
    auto o = options(4);
    o.clock = racing(); // no pause holds the second's retry
    ssh::Pool pool(logins.connect(), o);
    Heard heard;
    pool.on_refusal(heard.hook());
    // Directly: reported, with who else is connected there (the pool's log line says "not
    // remembered" for a limit learned then).
    logins.refuse_first = 1;
    REQUIRE(pool.acquire().has_value());
    REQUIRE(heard.count() == 1);
    CHECK_FALSE(heard.last().others); // no one asked: nobody
    bool others = true;
    pool.others_connected([&others] { return others; });
    logins.refuse_first = 1;
    REQUIRE(pool.acquire_new().has_value());
    REQUIRE(heard.count() == 2);
    CHECK(heard.last().others);
    // Through a proxy with nothing of the pool's open: its kind at once, as before (PROXIES.md
    // 3.4), but the words say another grab holds connections there, which may be what the proxy
    // or the server is full of.
    ssh::Pool cold(logins.connect(), options(4));
    cold.others_connected([&others] { return others; });
    const auto failure = [&](budget::From from, Failure proxied) {
        logins.refuse_first = 1;
        logins.proxied = proxied;
        logins.from = from;
        try {
            (void)cold.acquire();
            return std::string("logged in");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == proxied);
            return std::string(e.what());
        }
    };
    CHECK(failure(budget::From::proxy, Failure::fatal) ==
          "the proxy turned the connection away while another grab is connected to this server and holds its connections "
          "(the proxy may let no more through): try again once that grab is done");
    CHECK(failure(budget::From::server, Failure::other) ==
          "the connection closed before the server said anything, while another grab is connected to this server and holds "
          "its connections (it may take no more): try again once that grab is done");
    // The jump host's own "no room" counts its channels on this program's login: its words stay.
    CHECK(failure(budget::From::jump_host, Failure::other) ==
          "the proxy 127.0.0.1:1080 closed the connection before it answered");
    others = false;
    CHECK(failure(budget::From::proxy, Failure::fatal) == "the proxy 127.0.0.1:1080 closed the connection before it answered");
    // Previews and Play keep a failure for the next callers (acquire_remembered), but not one beside
    // another grab's connections: once that grab is done, the next one asks the proxy again.
    ssh::Pool remembered(logins.connect(), options(4));
    remembered.others_connected([&others] { return others; });
    others = true;
    logins.refuse_first = 1;
    logins.proxied = Failure::fatal;
    logins.from = budget::From::proxy;
    CHECK_THROWS_AS((void)remembered.acquire_remembered(), ssh::Error);
    others = false;
    const int made = logins.made;
    const auto lease = remembered.acquire_remembered();
    CHECK(lease.has_value());
    CHECK(logins.made == made + 1);
    // Alone, a proxy that doesn't allow the server is kept, as before: no new try.
    ssh::Pool alone(logins.connect(), options(4));
    alone.others_connected([&others] { return others; });
    logins.refuse_first = 1;
    CHECK_THROWS_AS((void)alone.acquire_remembered(), ssh::Error);
    CHECK_THROWS_AS((void)alone.acquire_remembered(), ssh::Error);
    CHECK(logins.made == made + 2);
}

TEST_CASE("ssh pool: a refusal's line in grab.log says what it taught, and a limit learned beside another grab isn't remembered") {
    const budget::Refusal r{
        .open = 4, .others = 0, .from = budget::From::server, .before_hello = true, .hello = "SSH-2.0-OpenSSH_10.0", .said = {}};
    ssh::Report report{.refusal = r,
                       .verdict = budget::Verdict{.lesson = budget::Lesson::confirmed,
                                                  .limit = 4,
                                                  .lowered = true,
                                                  .pause = {},
                                                  .one_at_a_time = false,
                                                  .lasting = false},
                       .what = "SSH handshake with Box failed",
                       .others = false};
    auto line = ssh::refusal_logged("Box", report);
    REQUIRE(line.size() == 5);
    CHECK(line[0] == "Box");
    CHECK(line[1] == "turned away: learned");
    CHECK(line[2] == "Box turned away a connection with 4 open, twice: using 4 from now on");
    CHECK(line[3] == budget::evidence(r));
    CHECK(line[4] == "SSH handshake with Box failed");
    report.others = true;
    line = ssh::refusal_logged("Box", report);
    REQUIRE(line.size() == 5);
    CHECK(line[2] ==
          "Box turned away a connection with 4 open, twice: using 4 for now, not remembered (another grab is connected to it)");
}

TEST_CASE("ssh pool: on_busy says when it has connections (logging in, in use or idle) and when none, in order (the two programs' mark)") {
    Logins logins;
    std::mutex m;
    std::vector<bool> said;
    auto told = [&] {
        std::scoped_lock lock(m);
        return said;
    };
    {
        ssh::Pool pool(logins.connect(), options(2));
        pool.on_busy([&](bool busy) {
            std::scoped_lock lock(m);
            said.push_back(busy);
        });
        CHECK(told().empty()); // nothing open: nothing to say
        {
            auto a = pool.acquire();
            REQUIRE(a);
            CHECK(told() == std::vector<bool>{true});
        }
        CHECK(pool.idle() == 1);
        CHECK(told() == std::vector<bool>{true}); // an idle connection counts (a Storage Box counts it)
        pool.trim_idle(0);
        CHECK(told() == std::vector<bool>{true, false});
        // A login that fails with nothing else open: connected while it tried.
        logins.fatal = true;
        CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
        CHECK(told() == std::vector<bool>{true, false, true, false});
        logins.fatal = false;
        // A broken one given back closes, the last.
        auto b = pool.acquire();
        REQUIRE(b);
        if (b) b->broken();
        b.reset();
        CHECK(told() == std::vector<bool>{true, false, true, false, true, false});
        auto c = pool.acquire();
        REQUIRE(c);
        c.reset();
        CHECK(pool.idle() == 1);
    }
    // Its idle connection closed with it.
    CHECK(told() == std::vector<bool>{true, false, true, false, true, false, true, false});
}

TEST_CASE("ssh pool: a login waiting for its next try when the limit drops makes none: a working connection given back stays and is its") {
    Logins logins;
    auto o = options(3);
    o.retry_refused = {};
    o.clock = racing(); // no pause holds its next try: the limit is what is looked at
    ssh::Pool pool(logins.connect(), o);
    auto a = pool.acquire();
    auto b = pool.acquire();
    REQUIRE((a && b));
    // A caller turned away waits for its next try, counted among the logins meanwhile: held as its
    // refusal is reported (its try ended, before its pause).
    logins.refuse_first = 1;
    Hold turned;
    pool.on_refusal([&](const ssh::Report&) { turned.here(); });
    std::optional<ssh::Pool::Lease> c;
    {
        std::jthread caller([&] {
            const std::array waits{1ms};
            c = pool.acquire({}, waits);
        });
        REQUIRE(turned.reached());
        // Meanwhile the limit drops to what is logged in, and a working connection comes back
        // (chunk 1b's live run: it was closed, and the waiting login made a third tunnel).
        pool.set_limit(2);
        a.reset();
        CHECK(pool.idle() == 1);
        turned.let_go();
    }
    REQUIRE(c);
    CHECK((c && c->reused()));
    CHECK(logins.made == 3); // a, b and the try turned away: no login in its place
    CHECK(logins.alive == 2);
    CHECK(pool.open() == 2);
}

TEST_CASE("ssh pool: a login waiting its turn for its first try when the limit drops makes none, and a working connection given back stays") {
    Logins logins;
    Hands hands;
    auto o = options(5);
    o.clock = hands.clock();
    o.retry_refused = {};
    // The caller behind: held as its login starts, past acquire's look at the limit.
    std::atomic<bool> arm{false};
    Hold queued;
    o.before_login = [&] {
        if (arm.exchange(false)) queued.here();
    };
    // Login 3, the one ahead (it works): held under way, then as the pool looks at it once it worked.
    Hold under_way;
    Hold worked;
    logins.starting = [&](int id) {
        if (id == 3) under_way.here();
    };
    logins.hello_read = [&](int id) {
        if (id == 3) worked.here();
    };
    ssh::Pool pool(logins.connect(), o);
    auto a = pool.acquire();
    auto b = pool.acquire();
    REQUIRE((a && b));
    // Login 4, beside it, is turned away with a gate's words: one at a time from then on.
    logins.refuse_first = 1;
    logins.said = "Not allowed at this time";
    std::optional<ssh::Pool::Lease> ahead;
    std::string ahead_failed; // what its acquire threw, if it did
    Outcome behind;
    std::atomic<bool> done{false};
    {
        arm = true;
        std::jthread waiting([&](const std::stop_token& stop) {
            behind = outcome_of([&] { return pool.acquire(stop); });
            done = true;
        });
        REQUIRE(queued.reached());
        std::jthread slow([&] {
            try {
                ahead = pool.acquire();
            } catch (const ssh::Error& e) {
                ahead_failed = e.what();
            }
        });
        REQUIRE(under_way.reached());
        CHECK_THROWS_AS((void)pool.acquire_new(), ssh::Error);
        // The caller behind goes on into its login: its turn comes after the one ahead (chunk 1b's
        // live run: logins queued before a drop).
        queued.let_go();
        // The limit drops to what will be open once the one ahead is done. A working connection idle
        // as it drops stays, and so does one given back after: logins waiting their turn don't count,
        // only the one connecting. Both are used again, no login.
        b.reset();
        pool.set_limit(3);
        CHECK(pool.idle() == 1);
        a.reset();
        CHECK(pool.idle() == 2);
        a = pool.acquire();
        b = pool.acquire();
        CHECK((a && a->reused() && b && b->reused()));
        // The one ahead works; the pool's look at it is held a moment. The caller behind waits through
        // it: it never sees that try ended while the pause the login ends is still on ("not now").
        under_way.let_go();
        REQUIRE(worked.reached());
        const auto looked = std::chrono::steady_clock::now() + 100ms;
        while (!done && std::chrono::steady_clock::now() < looked) std::this_thread::sleep_for(1ms);
        worked.let_go();
        slow.join();
        REQUIRE_MESSAGE(ahead, ahead_failed);
        // A working connection comes back: it stays, and the caller behind takes it (no hang if not:
        // the thread is stopped at the end).
        a.reset();
        for (int i = 0; i < 200 && !done; ++i) std::this_thread::sleep_for(10ms);
    }
    CHECK(behind.leased);
    CHECK(pool.idle() == 1); // the one given back, taken and given back again
    CHECK(logins.made == 4); // a, b, the one ahead and the one turned away: none for the caller behind
    CHECK(logins.alive == 3);
    CHECK(pool.open() == 3);
}

TEST_CASE("ssh pool: a try at one more works once one more is open; turned away alone it goes back at once, with one refusal (LIMITS.md 3.4)") {
    SUBCASE("worked") {
        Logins logins;
        auto o = options(3);
        o.retry_refused = {};
        ssh::Pool pool(logins.connect(), o);
        auto a = pool.acquire();
        auto b = pool.acquire();
        REQUIRE((a && b));
        CHECK(pool.probing() == budget::Probe::none);
        pool.probe(2);
        CHECK(pool.probing() == budget::Probe::trying);
        auto c = pool.acquire();
        REQUIRE(c);
        CHECK(pool.probing() == budget::Probe::worked);
        CHECK(pool.limit() == 3);
    }
    SUBCASE("turned away") {
        Logins logins;
        Hands hands;
        auto o = options(3);
        o.clock = hands.clock();
        o.retry_refused = {};
        ssh::Pool pool(logins.connect(), o);
        Heard heard;
        pool.on_refusal(heard.hook());
        auto a = pool.acquire();
        auto b = pool.acquire();
        REQUIRE((a && b));
        logins.cap = 2; // the server still takes 2
        pool.probe(2);
        CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
        REQUIRE(heard.count() == 1); // no candidate first
        CHECK(heard.last().verdict.lesson == budget::Lesson::try_failed);
        CHECK(heard.last().verdict.lowered);
        CHECK(heard.last().verdict.limit == 2);
        CHECK(pool.limit() == 2);
        CHECK(pool.probing() == budget::Probe::failed);
    }
    SUBCASE("one more open already as it starts") {
        Logins logins;
        ssh::Pool pool(logins.connect(), options(4));
        auto a = pool.acquire();
        auto b = pool.acquire();
        auto c = pool.acquire();
        REQUIRE((a && b && c));
        pool.probe(2);
        CHECK(pool.probing() == budget::Probe::worked);
    }
}

TEST_CASE("ssh pool: its usage says when the whole limit was logged in, and counts the refusals (full use, LIMITS.md 3.4)") {
    Logins logins;
    auto o = options(3);
    o.retry_refused = {};
    ssh::Pool pool(logins.connect(), o);
    const auto start = pool.usage();
    CHECK(start == ssh::Pool::Usage{.refusals = 0, .full = 0});
    {
        auto a = pool.acquire();
        auto b = pool.acquire();
        REQUIRE((a && b));
        // Two of three: not full.
        CHECK_FALSE(pool.usage().full_since(start));
    }
    // Both idle now, taken again (no login): still two of three.
    auto a = pool.acquire();
    auto b = pool.acquire();
    REQUIRE((a && b));
    CHECK_FALSE(pool.usage().full_since(start));
    auto c = pool.acquire();
    REQUIRE(c);
    CHECK(pool.usage().full_since(start));
    CHECK(pool.usage().full == 1);
    // A connection taken again from idle with all three logged in counts too.
    c.reset(); // back to the pool, idle
    auto again = pool.acquire();
    REQUIRE(again);
    CHECK(pool.usage().full == 2);
    // A refusal since: not full use, however full it was.
    const auto before = pool.usage();
    pool.set_limit(4);
    logins.cap = 3;
    CHECK_THROWS_AS((void)pool.acquire(), ssh::Error);
    CHECK(pool.usage().refusals == before.refusals + 1);
    pool.set_limit(3);
    again.reset();
    auto last = pool.acquire();
    REQUIRE(last);
    CHECK(pool.usage().full > before.full);
    CHECK_FALSE(pool.usage().full_since(before));
}

TEST_CASE("ssh pool: every refusal is reported once, for acquire, acquire_new, acquire_remembered and interactive retries") {
    const std::array waits{1ms, 1ms, 1ms};
    for (int kind = 0; kind < 3; ++kind) {
        CAPTURE(kind);
        Logins logins;
        logins.refuse_first = 3;
        ssh::Pool pool(logins.connect(), options(4));
        Heard heard;
        pool.on_refusal(heard.hook());
        const auto lease = kind == 0   ? pool.acquire({}, waits)
                           : kind == 1 ? pool.acquire_new({}, waits)
                                       : pool.acquire_remembered({}, waits);
        CHECK(lease.has_value());
        CHECK(logins.made == 4);
        CHECK(heard.count() == 3);
        CHECK(heard.last().verdict.lesson == budget::Lesson::nothing_open);
    }
    // A program's hook, which a command sets for its run (Pools::Hooked) and gives back after.
    ssh::Pools pools;
    std::vector<std::string> heard_by;
    pools.on_refusal([&heard_by](const std::string& server, const ssh::Report&) { heard_by.push_back("program " + server); });
    {
        const ssh::Pools::Hooked run(pools,
                                     [&heard_by](const std::string& server, const ssh::Report&) { heard_by.push_back("run " + server); });
        auto now = pools.on_refusal({}); // taken out to be called, then put back
        REQUIRE(now);
        now("srv", ssh::Report{});
        pools.on_refusal(now);
    }
    auto now = pools.on_refusal({});
    REQUIRE(now);
    now("srv", ssh::Report{});
    CHECK(heard_by == std::vector<std::string>{"run srv", "program srv"});
}

// ---- a failed login, once (ADD-SERVER.md 5.9) ---------------------------------------------------

namespace {

// Logins that fail with a given stage and kind (`fail` set) or work, counted; each can be held at
// its start (Hold), and the logins under way at once are counted.
struct Failing {
    std::mutex mutex;
    std::optional<ssh::Problem> fail;
    budget::Failure failure = budget::Failure::fatal; // a failing login's kind
    std::string what = "127.0.0.1 refused the login: it refused the password";
    std::atomic<int> made{0}, now{0}, most_at_once{0};
    std::function<void(int)> starting; // set before the logins start
    Logins sessions;                   // for the sessions that work

    void failing(std::optional<ssh::Problem> p) {
        std::scoped_lock lock(mutex);
        fail = p;
    }
    ssh::Pool::Connect connect() {
        return [this]() -> std::unique_ptr<ssh::Session> {
            const int id = ++made;
            const int at_once = ++now;
            int seen = most_at_once.load();
            while (at_once > seen && !most_at_once.compare_exchange_weak(seen, at_once)) {
            }
            if (starting) starting(id);
            --now;
            std::optional<ssh::Problem> p;
            {
                std::scoped_lock lock(mutex);
                p = fail;
            }
            if (p) {
                ssh::Error e(failure, what, std::nullopt,
                             p->kind == ssh::Kind::host_key_changed ? ssh::LoginStep::host_key : ssh::LoginStep::login);
                e.problem = *p;
                throw e;
            }
            return std::make_unique<Logins::Fake>(sessions, id);
        };
    }
};

// A program's pool's options (one login at a time until one works), without its timer.
ssh::Pool::Options program_options(int limit) {
    auto o = ssh::Pools::download_options(limit);
    o.idle_timer = false;
    return o;
}

const ssh::Problem refused_password{.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};

// What an acquire threw, or nullopt when it gave a connection.
template <class Acquire>
std::optional<ssh::Error> error_of(Acquire&& acquire) {
    try {
        const auto lease = std::forward<Acquire>(acquire)();
        return std::nullopt;
    } catch (const ssh::Error& e) {
        return e;
    }
}

// What an acquire threw; the case fails when it gave a connection.
template <class Acquire>
ssh::Error refusal_of(Acquire&& acquire) {
    auto e = error_of(std::forward<Acquire>(acquire));
    REQUIRE(e.has_value());
    if (!e) throw std::logic_error("no error"); // REQUIRE ended the case already
    return *e;
}

// The refusal `pool` remembers; the case fails without one.
ssh::Pool::Remembered kept_by(const ssh::Pool& pool) {
    auto kept = pool.remembered();
    REQUIRE(kept.has_value());
    if (!kept) throw std::logic_error("nothing remembered"); // REQUIRE ended the case already
    return *kept;
}

// Waits until `ready` holds, 10 s at most (a test that fails leaves nothing waiting for good).
template <class Ready>
bool eventually(Ready&& ready) {
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

} // namespace

TEST_CASE("ssh pool: a cold pool's burst with a wrong password makes one login: every waiting caller gets its refusal") {
    Failing logins;
    logins.failing(refused_password);
    Hold first;
    logins.starting = [&first](int id) {
        if (id == 1) first.here();
    };
    ssh::Pool pool(logins.connect(), program_options(12));
    std::atomic<int> asking{0};
    std::vector<std::optional<ssh::Error>> errors(8);
    {
        std::vector<std::jthread> callers;
        for (auto& e : errors) {
            callers.emplace_back([&] {
                ++asking;
                e = error_of([&] { return pool.acquire(); });
            });
        }
        REQUIRE(first.reached());
        REQUIRE(eventually([&] { return asking == 8; }));
        first.let_go();
    }
    for (const auto& e : errors) {
        REQUIRE(e.has_value());
        if (e) CHECK(e->problem == refused_password);
    }
    CHECK(logins.made == 1);
    CHECK(logins.most_at_once == 1);
}

TEST_CASE("ssh pool: until a login works its logins go one at a time, then the pool's own logins at once") {
    Failing logins;
    Hold first;
    Hold second;
    std::atomic<int> made_while_first{0}; // logins started by the time the first ended
    logins.starting = [&](int id) {
        if (id == 1) {
            first.here();
            made_while_first = logins.made.load();
        }
        if (id == 2) second.here();
    };
    ssh::Pool pool(logins.connect(), program_options(8));
    std::atomic<int> asking{0};
    std::vector<std::optional<ssh::Pool::Lease>> leases(4);
    {
        std::vector<std::jthread> callers;
        for (auto& l : leases) {
            callers.emplace_back([&] {
                ++asking;
                l = pool.acquire();
            });
        }
        REQUIRE(first.reached());
        REQUIRE(eventually([&] { return asking == 4; }));
        // The others wait for the first's outcome: none starts meanwhile.
        CHECK(pool.open() == 1);
        first.let_go();
        // It worked: the other three log in together, the second held until they all have started.
        REQUIRE(second.reached());
        CHECK(eventually([&] { return logins.made == 4; }));
        CHECK(logins.most_at_once >= 2);
        second.let_go();
    }
    CHECK(std::ranges::all_of(leases, [](const auto& l) { return l.has_value(); }));
    CHECK(made_while_first == 1);
    CHECK(logins.made == 4);
}

TEST_CASE("ssh pool: a refusal the server counted is remembered for every caller with its time, until a Test logs in, Trust or a save") {
    Failing logins;
    logins.failing(refused_password);
    ssh::Pool pool(logins.connect(), program_options(4));
    CHECK_FALSE(pool.remembered());
    const auto before = std::chrono::system_clock::now();
    const auto first = refusal_of([&] { return pool.acquire(); });
    CHECK_FALSE(first.remembered);
    CHECK(logins.made == 1);
    const auto kept = kept_by(pool);
    CHECK(kept.error.problem == refused_password);
    CHECK(std::string(kept.error.what()) == logins.what);
    CHECK(kept.at >= before);
    CHECK(kept.at <= std::chrono::system_clock::now());
    // Every caller, without a login: downloads and Browse, previews and Play, a command's own login.
    const std::array waits{1ms, 1ms};
    for (const auto& e : {refusal_of([&] { return pool.acquire(); }), refusal_of([&] { return pool.acquire({}, waits); }),
                          refusal_of([&] { return pool.acquire_remembered(); }), refusal_of([&] { return pool.acquire_new(); })}) {
        CHECK(e.remembered);
        CHECK(e.kind == budget::Failure::fatal);
        CHECK(e.problem == refused_password);
        CHECK(e.step == ssh::LoginStep::login);
        CHECK(std::string(e.what()) == logins.what);
    }
    CHECK(logins.made == 1);
    // The server's password fixed meanwhile: still nothing tried until someone acts.
    logins.failing(std::nullopt);
    CHECK(error_of([&] { return pool.acquire(); }));
    CHECK(logins.made == 1);
    // A Test logs in past it; one that works ends it for everyone.
    {
        auto tested = pool.acquire_new({}, std::nullopt, true);
        REQUIRE(tested);
        CHECK(logins.made == 2);
    }
    CHECK_FALSE(pool.remembered());
    CHECK_FALSE(error_of([&] { return pool.acquire(); })); // the Test's connection, idle now
    // Refused again by a Test: kept with the new time. Trust or a save (forget_login_failure) ends it.
    logins.failing(refused_password);
    pool.trim_idle(0);
    CHECK(error_of([&] { return pool.acquire_new({}, std::nullopt, true); }));
    CHECK(logins.made == 3);
    CHECK(kept_by(pool).at >= kept.at);
    pool.forget_login_failure();
    CHECK_FALSE(pool.remembered());
    CHECK(error_of([&] { return pool.acquire(); }));
    CHECK(logins.made == 4);
}

TEST_CASE("ssh pool: a login refused on another path of the program is kept with the time it was refused there") {
    const auto then = std::chrono::system_clock::now() - 5min;
    ssh::Pool pool([then]() -> std::unique_ptr<ssh::Session> {
        ssh::Error e(budget::Failure::fatal, refused_password);
        e.remembered = true; // no login was made (login_turn.hpp)
        e.refused_at = then;
        throw e;
    }, program_options(4));
    const auto told = refusal_of([&] { return pool.acquire(); });
    CHECK(told.remembered);
    CHECK(told.refused_at == then);
    CHECK(kept_by(pool).at == then);
}

TEST_CASE("ssh pool: a refusal met before the server was saved is every caller's from then on, with no login, until someone acts") {
    Failing logins;
    logins.failing(refused_password);
    ssh::Pool pool(logins.connect(), program_options(4));
    ssh::Error e(budget::Failure::fatal, refused_password);
    const auto then = std::chrono::system_clock::now() - 1min;
    e.refused_at = then;
    pool.remember({.error = e, .at = then});
    CHECK(kept_by(pool).at == then);
    for (const auto& told : {refusal_of([&] { return pool.acquire(); }), refusal_of([&] { return pool.acquire_remembered(); })}) {
        CHECK(told.remembered);
        CHECK(told.problem == refused_password);
    }
    CHECK(logins.made == 0);
    pool.forget_login_failure();
    CHECK(error_of([&] { return pool.acquire(); }));
    CHECK(logins.made == 1);
}

TEST_CASE("ssh pool: room is made for one login outside it: idle connections go, down to one less than the limit with those in use") {
    Failing logins;
    ssh::Pool pool(logins.connect(), program_options(3));
    const auto idle_with = [&](int used) {
        std::vector<std::optional<ssh::Pool::Lease>> all;
        for (int i = 0; i < 3; ++i) all.push_back(pool.acquire());
        while (std::cmp_greater(all.size(), used)) all.pop_back();
        pool.leave_room();
        return pool.idle();
    };
    CHECK(idle_with(0) == 2);
    CHECK(idle_with(1) == 1);
    CHECK(idle_with(2) == 0);
    CHECK(idle_with(3) == 0); // none idle: those in use are left alone
    CHECK(pool.idle() == 3);
}

TEST_CASE("ssh pool: a server without SFTP: what to do is kept after the login that worked, and given once, for its own words only") {
    // As SshSession's when the subsystem is refused.
    struct NoSftp final : Logins::Fake {
        using Logins::Fake::Fake;
        std::optional<ssh::Problem> trouble() override {
            return ssh::Problem{.stage = ssh::Stage::after_login, .kind = ssh::Kind::no_sftp, .what = "u can log in to x, but no SFTP", .hint = "Ask the server's owner."};
        }
    };
    Logins logins;
    std::atomic<int> made{0};
    ssh::Pool pool([&]() -> std::unique_ptr<ssh::Session> { return std::make_unique<NoSftp>(logins, ++made); }, program_options(4));
    for (int i = 0; i < 2; ++i) {
        {
            auto lease = pool.acquire_new(); // a login that works
            REQUIRE(lease);
        }
        const auto why = pool.trouble("cannot look at a: u can log in to x, but no SFTP").value_or(ssh::Problem{});
        CHECK(why.hint == "Ask the server's owner.");
        // Once, though each later login works too.
        CHECK(pool.take_hint("cannot look at a: u can log in to x, but no SFTP") == (i == 0 ? "Ask the server's owner." : ""));
    }
    CHECK(made == 2);
    CHECK_FALSE(pool.trouble("cannot look at a: no such file").has_value());
}

TEST_CASE("ssh pool: a Test that fails on this PC keeps the refusal remembered, and its time") {
    Failing logins;
    logins.failing(refused_password);
    ssh::Pool pool(logins.connect(), program_options(4));
    CHECK(error_of([&] { return pool.acquire(); }));
    const auto kept = kept_by(pool);
    logins.failing(ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable});
    const auto tested = refusal_of([&] { return pool.acquire_new({}, std::nullopt, true); });
    CHECK(tested.problem.kind == ssh::Kind::agent_unreachable);
    CHECK(logins.made == 2);
    const auto still = kept_by(pool);
    CHECK(still.at == kept.at);
    CHECK(still.error.problem == refused_password);
}

TEST_CASE("ssh pool: a changed host key is remembered too; a failure on this PC never is, for any caller: the next one logs in") {
    {
        Failing logins;
        logins.failing(ssh::Problem{.stage = ssh::Stage::reach, .kind = ssh::Kind::host_key_changed});
        ssh::Pool pool(logins.connect(), program_options(4));
        CHECK(error_of([&] { return pool.acquire(); }));
        const auto again = refusal_of([&] { return pool.acquire(); });
        CHECK(again.remembered);
        CHECK(again.step == ssh::LoginStep::host_key);
        CHECK(logins.made == 1);
    }
    using K = ssh::Kind;
    for (const K kind : {K::agent_unreachable, K::agent_empty, K::agent_wont_sign, K::key_unreadable, K::key_unusable, K::no_secret}) {
        CAPTURE(static_cast<int>(kind));
        for (const bool previews : {false, true}) {
            CAPTURE(previews);
            Failing logins;
            logins.failing(ssh::Problem{.stage = ssh::Stage::this_pc, .kind = kind});
            ssh::Pool pool(logins.connect(), program_options(4));
            const auto acquire = [&] { return previews ? pool.acquire_remembered() : pool.acquire(); };
            const auto e = refusal_of(acquire);
            CHECK_FALSE(e.remembered);
            CHECK_FALSE(pool.remembered());
            // Still failing: each caller tries (the agent may hold keys by then), one at a time.
            CHECK(error_of(acquire));
            CHECK(logins.made == 2);
            // Put right on this PC: the next caller logs in.
            logins.failing(std::nullopt);
            CHECK_FALSE(error_of(acquire));
            CHECK(logins.made == 3);
        }
    }
}

TEST_CASE("ssh pool: callers that waited behind a cold login that failed unheld take its outcome; the next one logs in") {
    struct Case {
        budget::Failure failure;
        ssh::Problem problem;
    };
    // A server that doesn't answer (5 s, 30 s through a proxy), and the agent unreachable on this PC.
    for (const Case& c :
         {Case{.failure = budget::Failure::other, .problem = {.stage = ssh::Stage::reach, .kind = ssh::Kind::other}},
          Case{.failure = budget::Failure::fatal,
               .problem = {.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable}}}) {
        CAPTURE(static_cast<int>(c.problem.kind));
        Failing logins;
        logins.failure = c.failure;
        logins.what = "127.0.0.1 didn't answer within 5 s";
        logins.failing(c.problem);
        Hold first;
        logins.starting = [&first](int id) {
            if (id == 1) first.here();
        };
        ssh::Pool pool(logins.connect(), program_options(12));
        std::vector<std::optional<ssh::Error>> errors(8);
        {
            std::vector<std::jthread> callers;
            for (std::size_t i = 0; i < errors.size(); ++i) {
                callers.emplace_back([&, i] {
                    // A Test pressed meanwhile waits behind it too, and takes its outcome.
                    errors[i] = error_of([&] { return i == 7 ? pool.acquire_new({}, std::nullopt, true) : pool.acquire(); });
                });
            }
            REQUIRE(first.reached());
            REQUIRE(eventually([&] { return pool.waiting() == 7; })); // all behind the first
            first.let_go();
        }
        for (const auto& e : errors) {
            REQUIRE(e.has_value());
            if (!e) continue;
            CHECK(e->kind == c.failure);
            CHECK(e->problem == c.problem);
            CHECK_FALSE(e->remembered);
        }
        CHECK(logins.made == 1);
        CHECK_FALSE(pool.remembered());
        // Never held: the next caller logs in, and one that works ends it.
        CHECK(error_of([&] { return pool.acquire(); }));
        CHECK(logins.made == 2);
        logins.failing(std::nullopt);
        CHECK_FALSE(error_of([&] { return pool.acquire(); }));
        CHECK(logins.made == 3);
    }
}

TEST_CASE("ssh pool: a Test logs in past only the refusal it found; one kept while it waits is its answer, without a login") {
    Failing logins;
    logins.failing(refused_password);
    Hold first;
    logins.starting = [&first](int id) {
        if (id == 1) first.here();
    };
    ssh::Pool pool(logins.connect(), program_options(4));
    std::optional<ssh::Error> browse;
    std::optional<ssh::Error> tested;
    {
        // Browse's login goes first on the cold pool; the Test of the save waits for room behind it.
        std::jthread browsing([&] { browse = error_of([&] { return pool.acquire(); }); });
        REQUIRE(first.reached());
        std::jthread testing([&] {
            tested = error_of([&] { return pool.acquire_new({}, std::nullopt, true); });
        });
        REQUIRE(eventually([&] { return pool.waiting() == 1; })); // the Test, behind it
        first.let_go();
    }
    REQUIRE(browse.has_value());
    REQUIRE(tested.has_value());
    if (browse) CHECK_FALSE(browse->remembered);
    if (tested) {
        CHECK(tested->remembered);
        CHECK(tested->problem == refused_password);
    }
    CHECK(logins.made == 1);
    // A refusal there when it starts: the Test logs in past it.
    CHECK(error_of([&] { return pool.acquire_new({}, std::nullopt, true); }));
    CHECK(logins.made == 2);
}

TEST_CASE("ssh pool: a refusal from a login begun before Trust or a save isn't kept after it") {
    Failing logins;
    logins.failing(refused_password);
    Hold first;
    logins.starting = [&first](int id) {
        if (id == 1) first.here();
    };
    ssh::Pool pool(logins.connect(), program_options(4));
    std::optional<ssh::Error> old;
    {
        std::jthread before([&] { old = error_of([&] { return pool.acquire(); }); });
        REQUIRE(first.reached());
        pool.forget_login_failure(); // a save while that login is under way
        first.let_go();
    }
    REQUIRE(old.has_value());
    CHECK_FALSE(pool.remembered());
    CHECK(error_of([&] { return pool.acquire(); })); // made with what the save gave: tried
    CHECK(logins.made == 2);
    CHECK(pool.remembered());
}

TEST_CASE("ssh pool: a program's pool learns as before: the first login alone, then a crowd's refusal teaches one at a time once") {
    Logins logins;
    logins.takes = 60ms;
    logins.gate = 1; // a login that starts while another logs in is turned away
    Hold first;
    logins.starting = [&first](int id) {
        if (id == 1) first.here();
    };
    ssh::Pool pool(logins.connect(), program_options(8));
    Heard heard;
    pool.on_refusal(heard.hook());
    std::vector<Outcome> outcomes(3);
    std::vector<std::optional<ssh::Pool::Lease>> leases(3);
    {
        std::vector<std::jthread> callers;
        for (std::size_t i = 0; i < outcomes.size(); ++i) {
            callers.emplace_back([&, i] {
                outcomes[i] = outcome_of([&] {
                    leases[i] = pool.acquire();
                    return leases[i].has_value() ? std::optional<int>(1) : std::nullopt;
                });
            });
        }
        REQUIRE(first.reached());
        REQUIRE(eventually([&] { return pool.waiting() == 2; }));
        CHECK(logins.made == 1); // alone until it works
        first.let_go();
    }
    // Then the other two at once: the gate turns one away, a crowd (no retries in a program's pool).
    CHECK(std::ranges::count_if(outcomes, [](const Outcome& o) { return o.leased; }) == 2);
    CHECK(std::ranges::count_if(outcomes, [](const Outcome& o) { return o.thrown && !o.not_now; }) == 1);
    REQUIRE(heard.count() == 1);
    CHECK(heard.last().verdict.lesson == budget::Lesson::crowd);
    CHECK(heard.last().verdict.one_at_a_time);
    CHECK(logins.made == 3);
    CHECK_FALSE(pool.remembered());

    // Turned away alone with nothing open: it teaches nothing, and nothing is remembered.
    Logins full;
    full.refuse_first = 1;
    ssh::Pool cold(full.connect(), program_options(8));
    Heard cold_heard;
    cold.on_refusal(cold_heard.hook());
    const auto turned = outcome_of([&] { return cold.acquire(); });
    CHECK(turned.thrown);
    REQUIRE(cold_heard.count() == 1);
    CHECK(cold_heard.last().verdict.lesson == budget::Lesson::nothing_open);
    CHECK_FALSE(cold_heard.last().verdict.lowered);
    CHECK_FALSE(cold.remembered());
    CHECK(outcome_of([&] { return cold.acquire(); }).leased); // the next caller logs in
}

// ---- one login at a time unless one worked in the last minute (chunk 1b) ----------------------------

namespace {

// Callers of `pool` that each keep what they got, a thread each, until the object goes.
struct Callers {
    explicit Callers(ssh::Pool& p) : pool(p) {}
    ~Callers() { threads.clear(); } // joined before what they write to goes
    Callers(const Callers&) = delete;
    Callers& operator=(const Callers&) = delete;
    void start(int n) {
        for (int i = 0; i < n; ++i) {
            threads.emplace_back([this] {
                try {
                    auto lease = pool.acquire();
                    std::scoped_lock lock(mutex);
                    if (lease) leases.push_back(std::move(*lease));
                } catch (const ssh::Error& e) {
                    std::scoped_lock lock(mutex);
                    errors.push_back(e);
                }
            });
        }
    }
    void join() { threads.clear(); }
    ssh::Pool& pool;
    std::mutex mutex;
    std::vector<ssh::Error> errors;
    std::vector<ssh::Pool::Lease> leases;
    std::vector<std::jthread> threads;
};

} // namespace

TEST_CASE("ssh pool: one login at a time again once none has worked for a minute, older connections open or not") {
    for (const bool older_open : {false, true}) {
        CAPTURE(older_open);
        Failing logins;
        const Hands hands;
        auto o = program_options(8);
        o.clock = hands.clock();
        ssh::Pool pool(logins.connect(), o);
        std::optional<ssh::Pool::Lease> older = pool.acquire();
        REQUIRE(older);
        if (!older_open) {
            older.reset();
            pool.trim_idle(0);
        }
        // 59 s after it worked: the login proves itself, so four go at once.
        hands.move(59s);
        Hold together;
        logins.starting = [&](int id) {
            if (id >= 2 && id <= 5) together.here();
        };
        Callers soon(pool);
        soon.start(4);
        CHECK(eventually([&] { return logins.now == 4; }));
        together.let_go();
        soon.join();
        CHECK(soon.leases.size() == 4);
        CHECK(logins.made == 5);
        CHECK(logins.most_at_once == 4);
        soon.leases.clear();
        pool.trim_idle(0);
        // A minute after the last of those worked: one at a time, the others behind it.
        hands.move(60s);
        logins.most_at_once = 0;
        Hold alone;
        logins.starting = [&](int id) {
            if (id == 6) alone.here();
        };
        Callers later(pool);
        later.start(3);
        REQUIRE(alone.reached());
        CHECK(eventually([&] { return pool.waiting() == 2; }));
        CHECK(logins.made == 6);
        CHECK(logins.most_at_once == 1);
        alone.let_go();
        later.join();
        CHECK(later.leases.size() == 3);
    }
}

TEST_CASE("ssh pool: a password changed after a login that worked costs one failed login after a quiet minute, whatever is still open") {
    for (const bool older_open : {false, true}) {
        CAPTURE(older_open);
        Failing logins;
        const Hands hands;
        auto o = program_options(8);
        o.clock = hands.clock();
        ssh::Pool pool(logins.connect(), o);
        std::optional<ssh::Pool::Lease> older = pool.acquire(); // a transfer still running on it
        REQUIRE(older);
        if (!older_open) {
            older.reset();
            pool.trim_idle(0);
        }
        logins.failing(refused_password);
        hands.move(61s);
        Hold first;
        logins.starting = [&](int id) {
            if (id == 2) first.here();
        };
        Callers burst(pool);
        burst.start(6);
        REQUIRE(first.reached());
        CHECK(eventually([&] { return pool.waiting() == 5; }));
        first.let_go();
        burst.join();
        CHECK(logins.made == 2); // the one that worked, and one failed
        CHECK(burst.leases.empty());
        REQUIRE(burst.errors.size() == 6);
        for (const auto& e : burst.errors) CHECK(e.problem == refused_password);
        CHECK(std::ranges::count_if(burst.errors, [](const ssh::Error& e) { return !e.remembered; }) == 1);
    }
}

TEST_CASE("ssh pool: a refusal ends the proof: after a click drops it, one login decides for every caller, with a login that worked moments before and older ones open") {
    Failing logins;
    const Hands hands; // never moved: every login below comes within the minute of the one that worked
    auto o = program_options(8);
    o.clock = hands.clock();
    ssh::Pool pool(logins.connect(), o);
    const auto older = pool.acquire();
    REQUIRE(older);
    logins.failing(refused_password);
    CHECK(error_of([&] { return pool.acquire(); }));
    CHECK(logins.made == 2);
    for (int click = 1; click <= 2; ++click) {
        CAPTURE(click);
        pool.try_again(); // Retry on 20 rows, or F5's two callers: one click
        CHECK_FALSE(pool.remembered());
        const int before = logins.made;
        Hold first;
        logins.starting = [&](int id) {
            if (id == before + 1) first.here();
        };
        Callers rows(pool);
        rows.start(6);
        REQUIRE(first.reached());
        CHECK(eventually([&] { return pool.waiting() == 5; }));
        first.let_go();
        rows.join();
        CHECK(logins.made == before + 1);
        CHECK(rows.errors.size() == 6);
        CHECK(pool.remembered());
    }
    // Without a click nothing is tried, however often it is asked.
    const int before = logins.made;
    for (int i = 0; i < 5; ++i) CHECK(refusal_of([&] { return pool.acquire(); }).remembered);
    CHECK(logins.made == before);
    // A click once the server takes the password again: the first login alone, then the others together.
    logins.failing(std::nullopt);
    logins.starting = {};
    pool.try_again();
    Callers fixed(pool);
    fixed.start(4);
    fixed.join();
    CHECK(fixed.leases.size() == 4);
    CHECK_FALSE(pool.remembered());
}

TEST_CASE("ssh pool: a click while a login is under way takes that login's outcome rather than making one more") {
    Failing logins;
    logins.failing(refused_password);
    Hold first;
    logins.starting = [&](int id) {
        if (id == 1) first.here();
    };
    ssh::Pool pool(logins.connect(), program_options(4));
    Callers callers(pool);
    callers.start(1);
    REQUIRE(first.reached());
    pool.try_again();
    callers.start(2); // the click's
    CHECK(eventually([&] { return pool.waiting() == 2; }));
    first.let_go();
    callers.join();
    CHECK(logins.made == 1);
    CHECK(callers.errors.size() == 3);
    CHECK(pool.remembered());
}

TEST_CASE("ssh pool: callers behind a lone login that fails unheld take its outcome after a quiet minute too, as on a cold pool") {
    Failing logins;
    const Hands hands;
    auto o = program_options(8);
    o.clock = hands.clock();
    ssh::Pool pool(logins.connect(), o);
    const auto older = pool.acquire();
    REQUIRE(older);
    hands.move(2min);
    logins.failure = budget::Failure::other;
    logins.what = "can't reach 127.0.0.1:22: no answer";
    logins.failing(ssh::Problem{.stage = ssh::Stage::reach, .kind = ssh::Kind::other});
    Hold first;
    logins.starting = [&](int id) {
        if (id == 2) first.here();
    };
    Callers behind(pool);
    behind.start(4);
    REQUIRE(first.reached());
    CHECK(eventually([&] { return pool.waiting() == 3; }));
    first.let_go();
    behind.join();
    CHECK(logins.made == 2);
    REQUIRE(behind.errors.size() == 4);
    for (const auto& e : behind.errors) {
        CHECK(std::string(e.what()) == logins.what);
        CHECK_FALSE(e.remembered);
    }
    CHECK_FALSE(pool.remembered());
    // The next one logs in, and one that works ends it: those behind it go on.
    logins.failing(std::nullopt);
    CHECK_FALSE(error_of([&] { return pool.acquire(); }));
    CHECK(logins.made == 3);
}

TEST_CASE("ssh pool: a login begun before a refusal that works after it proves nothing: the next go one at a time") {
    Failing logins;
    const Hands hands;
    auto o = program_options(8);
    o.clock = hands.clock();
    ssh::Pool pool(logins.connect(), o);
    const auto older = pool.acquire();
    REQUIRE(older);
    // Two logins together within the minute: the second is refused while the first is under way.
    Hold slow;
    logins.starting = [&](int id) {
        if (id == 2) slow.here();
    };
    Callers early(pool);
    early.start(1);
    REQUIRE(slow.reached());
    logins.failing(refused_password);
    CHECK(error_of([&] { return pool.acquire(); }));
    logins.failing(std::nullopt); // the first was let in with the password as it was
    slow.let_go();
    early.join();
    REQUIRE(early.leases.size() == 1);
    logins.most_at_once = 0;
    Hold alone;
    logins.starting = [&](int id) {
        if (id == 4) alone.here();
    };
    Callers next(pool);
    next.start(3);
    REQUIRE(alone.reached());
    CHECK(eventually([&] { return pool.waiting() == 2; }));
    CHECK(logins.most_at_once == 1);
    alone.let_go();
    next.join();
}

TEST_CASE("ssh pool: a server that takes no passwords, and a host key grab can't check, are remembered for every caller too") {
    using K = ssh::Kind;
    for (const auto& p : {ssh::Problem{.stage = ssh::Stage::login, .kind = K::no_password_method},
                          ssh::Problem{.stage = ssh::Stage::reach, .kind = K::host_key_unsupported}}) {
        CAPTURE(static_cast<int>(p.kind));
        CHECK(ssh::held(p));
        Failing logins;
        logins.failing(p);
        ssh::Pool pool(logins.connect(), program_options(4));
        CHECK(error_of([&] { return pool.acquire(); }));
        CHECK(refusal_of([&] { return pool.acquire(); }).remembered);
        CHECK(refusal_of([&] { return pool.acquire_new(); }).remembered);
        CHECK(logins.made == 1);
    }
    // Neither counts toward a ban, and a key not trusted yet (which never connects) isn't held.
    CHECK_FALSE(ssh::server_counted(K::no_password_method));
    CHECK_FALSE(ssh::held(ssh::Problem{.stage = ssh::Stage::reach, .kind = K::host_key_untrusted}));
}

TEST_CASE("ssh pool: a refusal says when it was refused, on the login's own error and on each one thrown from memory") {
    Failing logins;
    logins.failing(refused_password);
    ssh::Pool pool(logins.connect(), program_options(4));
    const auto first = refusal_of([&] { return pool.acquire(); });
    const auto again = refusal_of([&] { return pool.acquire(); });
    const auto at = kept_by(pool).at;
    REQUIRE(first.refused_at.has_value());
    CHECK(first.refused_at == at);
    CHECK(again.refused_at == at);
    const auto made = ssh::refused_login(first);
    const auto kept = ssh::refused_login(again);
    REQUIRE(made.has_value());
    REQUIRE(kept.has_value());
    if (made && kept) {
        CHECK_FALSE(made->remembered);
        CHECK(kept->remembered);
        CHECK(made->at == kept->at);
        CHECK(kept->problem == refused_password);
        CHECK(kept->what == logins.what);
    }
    // A failure on this PC, or the network's, is no refusal.
    logins.failing(ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable});
    pool.try_again();
    CHECK_FALSE(ssh::refused_login(refusal_of([&] { return pool.acquire(); })));
}
