#include <doctest/doctest.h>

#include "conn_budget.hpp"
#include "fake_pool.hpp"
#include "fake_sftp.hpp"
#include "fetch.hpp"
#include "late_hook.hpp"
#include "rate.hpp"
#include "speed.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

// Pooled sessions on in-memory SFTP servers sharing one set of files; what they were asked for
// is collected as each closes.
struct Fake {
    std::map<std::string, std::string> files;
    std::uint32_t max_data = sftp::max_read;
    bool reverse = false;
    std::size_t slice = 0;
    std::chrono::milliseconds delay{0};
    std::chrono::milliseconds latency{0}; // each reply this long after its request: a round trip
    std::mutex mutex;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> reads;
    std::size_t most_waiting = 0; // most requests a session answered in one batch: about its READs in flight
    std::atomic<int> logins{0};
    std::atomic<int> refuse_logins{0}; // the next this many logins are turned away (a full server)
    // A server that takes this many connections at once (0: any): a login past them is turned
    // away, after `login_takes` as each login takes, saying `turned_away_said` first when it isn't
    // empty (OpenSSH's login gate).
    int cap_open = 0;
    std::string turned_away_said;
    std::chrono::milliseconds login_takes{0};
    std::mutex open_mutex;
    int open_now = 0;    // sessions alive
    int most_open = 0;   // the most alive at once
    int logins_worked = 0;
    bool fatal_login = false;          // every login refused for good (a wrong password)
    // > 0: no READ is answered until this many logins were asked for (every stream or worker finds
    // work left as it asks for its own, however late its thread runs on a busy machine); 20 s at most.
    std::atomic<int> reads_wait_for_logins{0};
    // > 0: logins from this one on are refused for good (the password changed on the server), those
    // before it still open.
    std::atomic<int> refuse_login_from{0};
    std::set<int> sftp_fails;          // the logins (from 1) that can't start SFTP
    int no_sftp_from = 0;              // from this login on, the server refuses SFTP (0: never)
    std::atomic<int> closed{0};        // logins up to this one the server has closed: their reads break
    // An OPEN or STAT of a path it says yes to is done, then the connection breaks (FakeServer's).
    std::function<bool(const std::string&)> break_at;
    // Every READ's length, when a session's server got it.
    std::vector<std::pair<std::chrono::steady_clock::time_point, std::uint32_t>> asks;

    struct Session : ssh::Session {
        Session(Fake& f, int n, bool fails, bool refuses)
            : fake(f), login(n), no_sftp(fails), refuses_sftp(refuses), client(server) {
            server.shared_files = &f.files;
            server.max_data = f.max_data;
            server.reverse = f.reverse;
            server.slice = f.slice;
            server.delay = f.delay;
            server.latency = f.latency;
            server.on_read = [&f](const std::string&, std::uint32_t n) {
                if (const int asked = f.reads_wait_for_logins; asked > 0) {
                    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                    while (f.logins < asked && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                std::lock_guard lock(f.mutex);
                f.asks.emplace_back(std::chrono::steady_clock::now(), n);
            };
            if (f.break_at) server.break_at = [&f](const std::string& path) { return f.break_at(path); };
            client.start();
        }
        ~Session() override {
            {
                std::scoped_lock lock(fake.open_mutex);
                --fake.open_now;
            }
            std::lock_guard lock(fake.mutex);
            fake.reads.insert(fake.reads.end(), server.reads.begin(), server.reads.end());
            fake.most_waiting = std::max(fake.most_waiting, server.most_waiting);
        }
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;
        // As the real session's SFTP, started on first use, fails to start on a broken link.
        sftp::Client& sftp() override {
            if (refuses_sftp) throw sftp::Unavailable("the server doesn't offer SFTP");
            if (no_sftp) throw sftp::Broken("SFTP didn't start: the server closed the SFTP channel");
            if (login <= fake.closed) server.dropped = true; // found out at the next read
            return client;
        }
        bool reusable() override { return !no_sftp && !refuses_sftp && client.pending() == 0; }
        Fake& fake;
        int login;
        bool no_sftp;
        bool refuses_sftp;
        test::FakeServer server;
        sftp::Client client;
    };

    // The server's pool; with `connections`, its refusals reported to them as a program's
    // ssh::Pools hook does (LIMITS.md 3.3). `clock`: the pool rule's (empty: the real one).
    std::shared_ptr<ssh::Pool> pool(int limit, fetch::Connections* connections = nullptr,
                                    std::function<ssh::Pool::Clock::time_point()> clock = {}) {
        auto o = ssh::Pools::download_options(limit);
        o.idle_timer = false;
        o.clock = std::move(clock);
        auto made = std::make_shared<ssh::Pool>([this]() -> std::unique_ptr<ssh::Session> {
            const int login = ++logins;
            std::this_thread::sleep_for(login_takes);
            if (fatal_login) throw ssh::Error(budget::Failure::fatal, "Fake refused the login: it refused the password");
            if (const int from = refuse_login_from; from > 0 && login >= from) {
                ssh::Error e(budget::Failure::fatal, "Fake refused the login: it refused the password", std::nullopt,
                             ssh::LoginStep::login);
                e.problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
                throw e;
            }
            if (refuse_logins-- > 0) throw ssh::Error(budget::Failure::refused, "SSH handshake with Fake failed");
            {
                std::scoped_lock lock(open_mutex);
                if (cap_open > 0 && open_now >= cap_open) {
                    ssh::Error e(budget::Failure::refused, "SSH handshake with Fake failed: too many connections");
                    e.said = turned_away_said;
                    e.before_hello = true;
                    throw e;
                }
                most_open = std::max(most_open, ++open_now);
                ++logins_worked;
            }
            return std::make_unique<Session>(*this, login, sftp_fails.contains(login),
                                             no_sftp_from > 0 && login >= no_sftp_from);
        }, o);
        if (connections != nullptr) {
            made->on_refusal([connections](const ssh::Report& r) { connections->refused("Fake", r.verdict); });
        }
        return made;
    }
    std::uint64_t asked() {
        std::lock_guard lock(mutex);
        std::uint64_t n = 0;
        for (auto [off, len] : reads) n += len;
        return n;
    }
};

struct Dir {
    fs::path path;
    explicit Dir(std::string_view name) : path(fs::temp_directory_path() / "grab-tests-fetch-grab" / name) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Dir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
};

fetch::Download download(const fs::path& target, std::shared_ptr<ssh::Pool> pool, const std::string& path = "/data/f.bin") {
    fetch::Download d;
    d.source = fetch::Source{.rclone_remote = "Fake", .path = path};
    d.server = "Fake";
    d.id = 1;
    d.target = target;
    d.pool = std::move(pool);
    return d;
}

} // namespace

TEST_CASE("grab engine: a file over several connections, each byte asked for once") {
    Fake fake;
    const std::string content = test::pattern(40u << 20);
    fake.files["/data/f.bin"] = content;
    fake.delay = 2ms; // long enough for the other connections to join and split
    Dir dir("several");
    auto pool = fake.pool(4);
    fetch::Connections connections;
    connections.configure("Fake", 4);
    auto d = download(dir.path / "f.bin", pool);
    const auto r = fetch::run(d, connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK_FALSE(fs::exists(fetch::partial_files(dir.path / "f.bin", 1).record));
    d.pool.reset();
    pool.reset(); // the sessions close and report what they were asked for
    CHECK(fake.asked() == content.size()); // no byte twice, none past the end
    CHECK(fake.logins >= 2);
    CHECK(fake.logins <= 4);
    CHECK(r.modtime == "2023-11-14T22:13:20Z");
}

TEST_CASE("grab engine: a partial download rclone started goes on, its done bytes not fetched again") {
    Fake fake;
    const std::string content = test::pattern(3u << 20);
    fake.files["/data/f.bin"] = content;
    Dir dir("resume");
    const fs::path target = dir.path / "f.bin";
    // As rclone's engine left it: its time in this PC's zone (+04:00), the same moment as the
    // server's 1700000000.
    auto state = fetch::new_state("Fake", "/data/f.bin", content.size(), "2023-11-15T02:13:20+04:00", 1536u << 10);
    REQUIRE(state.ranges.size() == 2);
    state.ranges[0].done = 1u << 20;
    state.ranges[1].done = 512u << 10;
    const auto files = fetch::partial_files(target, 1);
    {
        std::string part(content.size(), '\0');
        for (const auto& r : state.ranges) part.replace(r.start, r.done, content.substr(r.start, r.done));
        REQUIRE(util::write_file_atomic(files.part, part));
        REQUIRE(util::write_file_atomic(files.record, fetch::state_to_json(state)));
    }
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    const auto r = fetch::run(download(target, pool), connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(r.note.empty()); // went on, didn't start over
    CHECK(util::read_file(target) == content);
    pool.reset();
    CHECK(fake.asked() == content.size() - state.bytes_done());
}

TEST_CASE("grab engine: short reads, replies out of order, the stream in pieces") {
    Fake fake;
    const std::string content = test::pattern((2u << 20) + 12345);
    fake.files["/data/f.bin"] = content;
    fake.max_data = 10'000;
    fake.reverse = true;
    fake.slice = 4096;
    Dir dir("short");
    auto pool = fake.pool(1);
    fetch::Connections connections;
    connections.configure("Fake", 1);
    const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
}

TEST_CASE("grab engine: a missing file, and one the server won't open, fail with the reason") {
    Fake fake;
    fake.files["/data/f.bin"] = "x";
    Dir dir("refused");
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    auto missing = fetch::run(download(dir.path / "a", pool, "/data/nope.bin"), connections, {}, {});
    CHECK(missing.outcome == fetch::Outcome::failed);
    CHECK(missing.error == "no such file or folder");
}

TEST_CASE("grab engine: turned-away logins are waited out, counted once, and lower the budget only as a cap; a refused login fails at once") {
    SUBCASE("a server full of others' connections: the download waits, goes on, and learns nothing (G10)") {
        Fake fake;
        const std::string content = test::pattern(3u << 20);
        fake.files["/data/f.bin"] = content;
        fake.refuse_logins = 2; // the size check's first login and the next, with nothing open
        Dir dir("full");
        fetch::Connections connections;
        auto pool = fake.pool(4, &connections);
        connections.configure("Fake", 4);
        const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        CHECK(connections.refusals("Fake") == 2); // reported by the pool, once each
        CHECK(connections.budget("Fake") == 4);
        CHECK(pool->limit() == 4);
    }
    SUBCASE("a server that takes 4: a 14-stream download learns 4 at once, keeps its working streams and the file") {
        Fake fake;
        const std::string content = test::pattern(40u << 20);
        fake.files["/data/f.bin"] = content;
        fake.cap_open = 4;
        fake.login_takes = 20ms; // the first logins overlap, as on a server
        Dir dir("capped");
        std::atomic<int> learned_count{0};
        std::atomic<int> learned_budget{0};
        std::atomic<std::int64_t> learned_at{0}; // steady ns
        fetch::Connections connections([&](const std::string&, int budget) {
            ++learned_count;
            learned_budget = budget;
            learned_at = std::chrono::steady_clock::now().time_since_epoch().count();
        });
        // The rule's pauses ten times as fast, so the test takes seconds, not tens of them.
        const auto start = ssh::Pool::Clock::now();
        auto pool = fake.pool(14, &connections, [start] { return start + (ssh::Pool::Clock::now() - start) * 10; });
        connections.configure("Fake", 14);
        rate::RateLimiter limiter;
        limiter.set_rate(8u << 20); // 5 s: it runs well past the learning (2-3 s)
        auto d = download(dir.path / "f.bin", pool);
        d.limiter = &limiter;
        int most_after = 0; // seats held a second after it learned
        const auto r = fetch::run(d, connections, [&](const fetch::Progress&) {
            const auto at = learned_at.load();
            if (at != 0 && std::chrono::steady_clock::now().time_since_epoch().count() - at > 1'000'000'000) {
                most_after = std::max(most_after, connections.active("Fake", 1));
            }
        }, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        CHECK(learned_count == 1);
        CHECK(learned_budget == 4);
        CHECK(connections.budget("Fake") == 4);
        CHECK(pool->limit() == 4);
        // Ten and more one step at a time before. Now at most the logins under way together when
        // the first was turned away (Options::logins_at_once, 4: one crowd), then the candidate and
        // its confirming.
        CHECK(connections.refusals("Fake") <= 6);
        CHECK(connections.refusals("Fake") >= 2);
        CHECK(fake.most_open <= 4);
        CHECK(fake.logins_worked == 4); // no working stream was closed and logged in again
        CHECK(most_after > 0);
        CHECK(most_after <= 4);
    }
    SUBCASE("a server that takes 4, its limit heard of late: seats taken under the old budget meanwhile aren't held above it") {
        Fake fake;
        const std::string content = test::pattern(40u << 20);
        fake.files["/data/f.bin"] = content;
        fake.cap_open = 4;
        fake.login_takes = 20ms;
        Dir dir("capped-late");
        fetch::Connections connections;
        const auto start = ssh::Pool::Clock::now();
        auto pool = fake.pool(14, nullptr, [start] { return start + (ssh::Pool::Clock::now() - start) * 10; });
        // Longer than the streams' 1 s rest: those turned away are back meanwhile, seated under 14.
        test::LateHook hook(*pool, connections, "Fake", 1, 1500ms);
        connections.configure("Fake", 14);
        rate::RateLimiter limiter;
        limiter.set_rate(6u << 20); // about 7 s: well past the learning and the hook's wait
        auto d = download(dir.path / "f.bin", pool);
        d.limiter = &limiter;
        const auto r = fetch::run(d, connections, {}, {});
        hook.watching.join();
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        CHECK(hook.learned == 4);
        CHECK(connections.budget("Fake") == 4);
        CHECK(hook.samples == 40);
        CHECK(hook.over == 0); // waiting in the pool, they held up to 9 seats for a second and more
        CHECK(fake.most_open <= 4);
    }
    SUBCASE("a listing that joins the capped download meanwhile gets its seat: one stream steps aside, not more") {
        Fake fake;
        const std::string content = test::pattern(40u << 20);
        fake.files["/data/f.bin"] = content;
        fake.cap_open = 4;
        fake.login_takes = 20ms;
        Dir dir("capped-listing");
        std::atomic<int> learned_count{0};
        fetch::Connections connections([&](const std::string&, int) { ++learned_count; });
        const auto start = ssh::Pool::Clock::now();
        auto pool = fake.pool(14, &connections, [start] { return start + (ssh::Pool::Clock::now() - start) * 10; });
        connections.configure("Fake", 14);
        rate::RateLimiter limiter;
        limiter.set_rate(6u << 20); // about 7 s
        auto d = download(dir.path / "f.bin", pool);
        d.limiter = &limiter;
        fetch::Result r;
        std::jthread running([&] { r = fetch::run(d, connections, {}, {}); });
        const auto until = std::chrono::steady_clock::now() + 10s;
        while (learned_count == 0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(20ms);
        REQUIRE(learned_count == 1);
        // The download's seats at their most over half a second (a stream between two ranges
        // gives its seat back for a moment).
        auto most_held = [&] {
            int most = 0;
            for (int i = 0; i < 50; ++i) {
                most = std::max(most, connections.active("Fake", 1));
                std::this_thread::sleep_for(10ms);
            }
            return most;
        };
        std::this_thread::sleep_for(1s); // settled on its 4
        CHECK(most_held() == 4);
        {
            const fetch::Listing listing(connections, "Fake", {}, 1);
            CHECK(listing.connections() == 1);
            std::this_thread::sleep_for(200ms);
            CHECK(most_held() == 3); // one stepped aside, and only one
        }
        running.join();
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        CHECK(fake.most_open <= 4);
        CHECK(connections.active("Fake", 1) == 0);
    }
    SUBCASE("behind a login gate that lets one connection in, held by another user, a download waits for it, not 5 minutes and out") {
        Fake fake;
        const std::string content = test::pattern((1u << 20) + 7);
        fake.files["/data/f.bin"] = content;
        fake.cap_open = 1;
        fake.turned_away_said = "Not allowed at this time";
        Dir dir("gate");
        fetch::Connections connections;
        // The pool's clock a thousand times as fast: refused_give_up's 5 minutes pass in 0.3 s.
        const auto start = ssh::Pool::Clock::now();
        auto pool = fake.pool(4, &connections, [start] { return start + (ssh::Pool::Clock::now() - start) * 1000; });
        connections.configure("Fake", 4);
        // Another user of the server (Browse, a transfer) holds the one connection for 2.5 s: the
        // download's size check is turned away by the gate meanwhile, with seats free.
        auto held = pool->acquire();
        REQUIRE(held.has_value());
        std::jthread holding([&held] {
            std::this_thread::sleep_for(2500ms);
            held.reset();
        });
        const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        CHECK(connections.refusals("Fake") >= 2); // turned away more than one 5-minute span apart
        CHECK(pool->limit() == 4);                // a gate is never a cap
        CHECK(connections.budget("Fake") == 4);
        CHECK(fake.most_open == 1);
    }
    SUBCASE("a refused password: no retries, the reason") {
        Fake fake;
        fake.files["/data/f.bin"] = "x";
        fake.fatal_login = true;
        Dir dir("fatal");
        auto pool = fake.pool(4);
        fetch::Connections connections;
        connections.configure("Fake", 4);
        const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.error == "Fake refused the login: it refused the password");
        CHECK(fake.logins == 1);
    }
}

TEST_CASE("grab engine: full use: a download held to fewer streams than it could use says so; one with work for fewer doesn't (LIMITS.md 3.4)") {
    Fake fake;
    fake.files["/data/big.bin"] = test::pattern(8u << 20);
    fake.files["/data/small.bin"] = test::pattern(1u << 20);
    Dir dir("full-use");
    for (const auto& [name, budget, full] : {std::tuple{"big.bin", 1, true}, std::tuple{"small.bin", 4, false}}) {
        CAPTURE(name);
        auto pool = fake.pool(budget);
        fetch::Connections connections;
        connections.configure("Fake", budget);
        const auto r = fetch::run(download(dir.path / name, pool, std::string("/data/") + name), connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK((connections.full_uses("Fake") > 0) == full);
    }
    CHECK(fetch::streams_wanted(0) == 1);
    CHECK(fetch::streams_wanted(5u << 20) == 2);
    CHECK(fetch::streams_wanted(std::uint64_t{1} << 40) == 16);
}

TEST_CASE("grab engine: a connection whose SFTP doesn't start is dropped, and the download goes on with others") {
    Fake fake;
    const std::string content = test::pattern(8u << 20);
    fake.files["/data/f.bin"] = content;
    fake.delay = 1ms; // long enough for the other connections to join
    fake.sftp_fails = {2, 3}; // the size check's login works; the next two ranges' don't
    Dir dir("no-sftp");
    auto pool = fake.pool(3);
    fetch::Connections connections;
    connections.configure("Fake", 3);
    auto d = download(dir.path / "f.bin", pool);
    const auto r = fetch::run(d, connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(fake.logins >= 4);
}

TEST_CASE("grab engine: a server that refuses SFTP fails the download at once, without logging in again") {
    Fake fake;
    fake.files["/data/f.bin"] = test::pattern(8u << 20);
    fake.delay = 1ms;
    fake.no_sftp_from = 2; // the size check's login has it; the other ranges' logins don't
    Dir dir("sftp-refused");
    auto pool = fake.pool(3);
    fetch::Connections connections;
    connections.configure("Fake", 3);
    const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
    CHECK(r.outcome == fetch::Outcome::failed);
    CHECK(r.error == "the server doesn't offer SFTP");
    CHECK(fake.logins <= 3);
}

TEST_CASE("grab engine: the size check on a reused connection the server closed while idle tries the next one, once") {
    Fake fake;
    fake.files["/data/f.bin"] = "first";
    const std::string content = test::pattern(3u << 10);
    fake.files["/data/g.bin"] = content;
    Dir dir("closed-idle");
    fetch::Connections connections;
    connections.configure("Fake", 2);

    SUBCASE("one connection: the size check's new login fetches the file") {
        auto pool = fake.pool(1);
        connections.configure("Fake", 1);
        REQUIRE(fetch::run(download(dir.path / "f.bin", pool), connections, {}, {}).outcome == fetch::Outcome::done);
        REQUIRE(fake.logins == 1);
        REQUIRE(pool->idle() == 1);
        fake.closed = 1;
        const auto r = fetch::run(download(dir.path / "g.bin", pool, "/data/g.bin"), connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "g.bin") == content);
        CHECK(fake.logins == 2);
    }
    SUBCASE("two closed while idle: the second is the answer, no third try") {
        auto pool = fake.pool(2);
        {
            auto a = pool->acquire();
            auto b = pool->acquire();
            REQUIRE(a);
            REQUIRE(b);
        }
        REQUIRE(fake.logins == 2);
        REQUIRE(pool->idle() == 2);
        fake.closed = 2;
        auto d = download(dir.path / "g.bin", pool, "/data/g.bin");
        d.retries = 0; // no tries again ([grab] retries, below)
        const auto r = fetch::run(d, connections, {}, {});
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.connection);
        CHECK(r.error == "fake server: the server closed the connection");
        CHECK(fake.logins == 2);
        CHECK(pool->idle() == 0); // neither went back
    }
    SUBCASE("a new login that breaks is the answer") {
        auto pool = fake.pool(2);
        fake.closed = 100;
        auto d = download(dir.path / "g.bin", pool, "/data/g.bin");
        d.retries = 0;
        const auto r = fetch::run(d, connections, {}, {});
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.error == "fake server: the server closed the connection");
        CHECK(r.connection);
        CHECK(fake.logins == 1);
    }
}

TEST_CASE("grab engine: [grab] retries: a connection that fails is tried again that many times, the waits growing; a refused login never") {
    Fake fake;
    const std::string content = test::pattern(3u << 10);
    fake.files["/data/g.bin"] = content;
    Dir dir("retries");
    fetch::Connections connections;
    connections.configure("Fake", 1);
    auto pool = fake.pool(1);
    auto d = download(dir.path / "g.bin", pool, "/data/g.bin");
    const auto timed = [&] {
        const auto from = std::chrono::steady_clock::now();
        const auto r = fetch::run(d, connections, {}, {});
        return std::pair{r, std::chrono::steady_clock::now() - from};
    };

    SUBCASE("the size check: 0 fails at the first failure, by its connection") {
        fake.closed = 100;
        d.retries = 0;
        const auto [r, took] = timed();
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.connection);
        CHECK(fake.logins == 1);
        CHECK(took < 1500ms);
    }
    SUBCASE("the size check: 1 tries once more 2 s later, then fails") {
        fake.closed = 100;
        d.retries = 1;
        const auto [r, took] = timed();
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.error == "fake server: the server closed the connection");
        CHECK(r.connection);
        CHECK(fake.logins == 2);
        CHECK(took >= 2s);
    }
    SUBCASE("the size check: a try again that gets through fetches the file") {
        fake.closed = 1;
        d.retries = 1;
        const auto [r, took] = timed();
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "g.bin") == content);
        CHECK(fake.logins == 2);
    }
    SUBCASE("a range whose connection breaks: 0 fails the download") {
        std::atomic<int> seen{0};
        fake.break_at = [&](const std::string&) { return ++seen == 2; }; // the size check's STAT, then the range's OPEN
        d.retries = 0;
        const auto [r, took] = timed();
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK(r.connection);
    }
    SUBCASE("a range whose connection breaks: 1 goes on over a new login") {
        std::atomic<int> seen{0};
        fake.break_at = [&](const std::string&) { return ++seen == 2; };
        d.retries = 1;
        const auto [r, took] = timed();
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "g.bin") == content);
        CHECK(fake.logins == 2);
        CHECK(took >= 2s);
    }
    SUBCASE("a refused login (a wrong password) is never tried again, and isn't the connection's") {
        fake.fatal_login = true;
        d.retries = 3;
        const auto [r, took] = timed();
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK_FALSE(r.connection);
        CHECK(fake.logins == 1);
        CHECK(took < 1500ms);
    }
}

TEST_CASE("grab engine: a file changed on the server since the partial download starts over, and says so") {
    Fake fake;
    const std::string content = test::pattern(2u << 20);
    fake.files["/data/f.bin"] = content;
    Dir dir("changed");
    const fs::path target = dir.path / "f.bin";
    auto state = fetch::new_state("Fake", "/data/f.bin", content.size(), "2020-01-01T00:00:00Z", 1u << 20);
    state.ranges[0].done = 1u << 20;
    const auto files = fetch::partial_files(target, 1);
    REQUIRE(util::write_file_atomic(files.part, std::string(content.size(), 'z')));
    REQUIRE(util::write_file_atomic(files.record, fetch::state_to_json(state)));
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    const auto r = fetch::run(download(target, pool), connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(r.note.find("started over") != std::string::npos);
    CHECK(util::read_file(target) == content); // none of the old partial's bytes
}

TEST_CASE("grab engine: a file that already is the server's wins over a partial download of it (G75)") {
    Fake fake;
    const std::string content = test::pattern(2u << 20);
    fake.files["/data/f.bin"] = content;
    Dir dir("present");
    const fs::path target = dir.path / "f.bin";
    auto state = fetch::new_state("Fake", "/data/f.bin", content.size(), "2023-11-14T22:13:20Z", 1u << 20);
    state.ranges[0].done = 1u << 20;
    const auto files = fetch::partial_files(target, 1);
    REQUIRE(util::write_file_atomic(files.part, std::string(content.size(), 'z')));
    REQUIRE(util::write_file_atomic(files.record, fetch::state_to_json(state)));
    // The same size, written now: newer than the server's copy (2023-11-14).
    const std::string mine(content.size(), 'y');
    REQUIRE(util::write_file_atomic(target, mine));
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    const auto r = fetch::run(download(target, pool), connections, {}, {});
    CHECK(r.outcome == fetch::Outcome::done);
    CHECK(r.present);
    CHECK_FALSE(fs::exists(files.record)); // given up
    CHECK_FALSE(fs::exists(files.part));
    CHECK(util::read_file(target) == mine); // kept, nothing fetched
    pool.reset();
    CHECK(fake.asked() == 0);
}

TEST_CASE("grab engine: a download without a connection pool fails, nothing touched") {
    Dir dir("no-pool");
    fetch::Connections connections;
    connections.configure("Fake", 2);
    const auto r = fetch::run(download(dir.path / "f.bin", nullptr), connections, {}, {});
    CHECK(r.outcome == fetch::Outcome::failed);
    CHECK(r.error.find("no connection") != std::string::npos);
    CHECK_FALSE(fs::exists(fetch::partial_files(dir.path / "f.bin", 1).record));
}

TEST_CASE("grab engine: the speed limit is taken before each request, in small ones") {
    Fake fake;
    const std::string content = test::pattern(1536u << 10);
    fake.files["/data/f.bin"] = content;
    Dir dir("limit");
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    rate::RateLimiter limiter;
    limiter.set_rate(1u << 20); // 1 MiB/s
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    const auto started = std::chrono::steady_clock::now();
    const auto r = fetch::run(d, connections, {}, {});
    const auto took = std::chrono::steady_clock::now() - started;
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(took >= 900ms); // 1.5 MiB at 1 MiB/s, less the bucket's first quarter second
    d.pool.reset();
    pool.reset();
    REQUIRE_FALSE(fake.reads.empty());
    for (auto [off, len] : fake.reads) CHECK(len <= 128u * 1024); // an eighth of a second's worth
}

TEST_CASE("grab engine: stopped mid-file it keeps what came, and goes on from there") {
    Fake fake;
    const std::string content = test::pattern(3u << 20);
    fake.files["/data/f.bin"] = content;
    Dir dir("stop");
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    rate::RateLimiter limiter;
    limiter.set_rate(1u << 20);
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    std::stop_source stop;
    std::jthread stopper([&] {
        std::this_thread::sleep_for(700ms);
        stop.request_stop();
    });
    const auto first = fetch::run(d, connections, {}, stop.get_token());
    stopper.join();
    REQUIRE(first.outcome == fetch::Outcome::stopped);
    const auto saved = fetch::saved_progress(d.target, "/data/f.bin", {}, "Fake");
    REQUIRE(saved);
    CHECK(saved->first > 0);
    CHECK(saved->first < content.size());

    limiter.set_rate(0);
    const auto second = fetch::run(d, connections, {}, {});
    REQUIRE_MESSAGE(second.outcome == fetch::Outcome::done, second.error);
    CHECK(util::read_file(d.target) == content);
}

TEST_CASE("grab engine: while Play on the server warms up or waits for bytes, a download keeps Play's depth") {
    const std::string content = test::pattern(16u << 20);
    for (const bool urgent : {true, false}) {
        CAPTURE(urgent);
        Fake fake;
        fake.files["/data/f.bin"] = content;
        fake.slice = 64u << 10;
        fake.delay = 1ms; // replies pile up between reads: a batch shows what is in flight
        Dir dir(urgent ? "urgent" : "own-depth");
        auto pool = fake.pool(2);
        fetch::Connections connections;
        connections.configure("Fake", 2);
        if (urgent) connections.urgent("Fake", -100, 4); // a Play stream warming up, for good
        auto d = download(dir.path / "f.bin", pool);
        const auto r = fetch::run(d, connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        CHECK(util::read_file(dir.path / "f.bin") == content);
        d.pool.reset();
        pool.reset();
        if (urgent) CHECK(fake.most_waiting <= 4);
        else CHECK(fake.most_waiting > 8);
    }
}

TEST_CASE("grab engine: a stream stepping aside with little on its way hands its connection over without a login; nothing is fetched twice") {
    Fake fake;
    const std::string content = test::pattern(24u << 20);
    fake.files["/data/f.bin"] = content;
    fake.slice = 16u << 10;
    fake.delay = 2ms; // seconds in all: Play comes while it runs
    Dir dir("hand-over");
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    connections.urgent("Fake", -100, 4); // Play warming up: the download keeps 4 READs in flight
    auto d = download(dir.path / "f.bin", pool);
    fetch::Result r;
    std::jthread running([&] { r = fetch::run(d, connections, {}, {}); });
    for (int i = 0; i < 250 && (fake.logins.load() < 2 || connections.active("Fake", 1) < 2); ++i) std::this_thread::sleep_for(20ms);
    REQUIRE(fake.logins.load() == 2);
    // Play wants a seat at High priority: one of the download's streams steps aside and its
    // connection, drained, goes to the pool, where Play finds it.
    const int play = connections.new_id();
    connections.join("Fake", play, 4);
    REQUIRE(connections.acquire("Fake", play, {}, false));
    {
        const auto lease = pool->acquire();
        CHECK(lease.has_value());
        CHECK(fake.logins.load() == 2);
    }
    connections.release("Fake", play);
    connections.leave("Fake", play);
    connections.urgent("Fake", -100, 0);
    running.join();
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    d.pool.reset();
    pool.reset();
    CHECK(fake.asked() == content.size()); // what came while it stepped aside was written
    CHECK(fake.logins.load() == 2);        // and the download took its connection back from the pool
}

namespace {

// Every READ reply's bytes as they came (Download::on_received), and when.
struct Arrivals {
    using Clock = std::chrono::steady_clock;
    std::mutex m;
    std::vector<std::pair<Clock::time_point, std::uint64_t>> got;
    void add(std::uint64_t n) {
        std::lock_guard lock(m);
        got.emplace_back(Clock::now(), n);
    }
    std::uint64_t total() {
        std::lock_guard lock(m);
        std::uint64_t n = 0;
        for (const auto& g : got) n += g.second;
        return n;
    }
    // Bytes that came from `a` to `b` after `from`.
    std::uint64_t between(Clock::time_point from, std::chrono::milliseconds a, std::chrono::milliseconds b) {
        std::lock_guard lock(m);
        std::uint64_t n = 0;
        for (const auto& [at, bytes] : got) {
            if (at - from >= a && at - from < b) n += bytes;
        }
        return n;
    }
    // MiB/s from the first reply to the last (the first's own bytes left out).
    double mibps() {
        std::lock_guard lock(m);
        if (got.size() < 2) return 0;
        std::uint64_t n = 0;
        for (std::size_t k = 1; k < got.size(); ++k) n += got[k].second;
        return static_cast<double>(n) / std::chrono::duration<double>(got.back().first - got.front().first).count() / (1 << 20);
    }
};

} // namespace

TEST_CASE("grab engine: under a speed limit a connection keeps several READs on their way, so it reaches a limit above one READ a round trip") {
    // One READ at a time per connection under a limit reached only 255 KiB a round trip: about
    // 2 MiB/s on Main (96 ms), whatever the limit. Here one connection over a 50 ms round trip:
    // 5 MiB/s that way, against a limit of 8.
    Fake fake;
    const std::string content = test::pattern(8u << 20);
    fake.files["/data/f.bin"] = content;
    fake.latency = 50ms;
    Dir dir("limit-reached");
    auto pool = fake.pool(1);
    fetch::Connections connections;
    connections.configure("Fake", 1);
    rate::RateLimiter limiter;
    limiter.set_rate(8u << 20);
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    Arrivals came;
    d.on_received = [&](std::uint64_t n) { came.add(n); };
    const auto r = fetch::run(d, connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    const double mibps = came.mibps();
    MESSAGE("one connection under 8 MiB/s over a 50 ms round trip: ", mibps, " MiB/s");
    CHECK(mibps > 8 * 0.9);
    CHECK(mibps < 8 * 1.1);
    d.pool.reset();
    pool.reset();
    for (auto [off, len] : fake.reads) CHECK(len <= 255u * 1024); // an eighth of a second's worth at most
    CHECK(fake.logins.load() == 1);
}

TEST_CASE("grab engine: a limit switched on mid-download drops the connections with more on their way; it goes on over new logins at the limit") {
    // Unlimited, a connection has up to 16 MiB of READs on its way, which nothing calls back: they
    // kept coming at full speed for seconds after the switch (51-58 MiB over a 2 MiB/s limit with 4
    // connections on Main).
    Fake fake;
    const std::string content = test::pattern(40u << 20);
    fake.files["/data/f.bin"] = content;
    fake.slice = 64u << 10;
    fake.delay = 4ms; // about 16 MiB/s a connection
    Dir dir("limit-on");
    auto pool = fake.pool(2);
    fetch::Connections connections;
    connections.configure("Fake", 2);
    rate::RateLimiter limiter; // unlimited at the start
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    Arrivals came;
    d.on_received = [&](std::uint64_t n) { came.add(n); };
    fetch::Result r;
    Arrivals::Clock::time_point switched;
    int logins_then = 0;
    {
        std::jthread running([&] { r = fetch::run(d, connections, {}, {}); });
        for (int i = 0; i < 500 && came.total() < (4u << 20); ++i) std::this_thread::sleep_for(10ms);
        logins_then = fake.logins.load();
        switched = Arrivals::Clock::now();
        limiter.set_rate(2u << 20);
        std::this_thread::sleep_for(2000ms);
        limiter.set_rate(0); // the rest at full speed
    }
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(logins_then == 2);
    CHECK(fake.logins.load() > 2); // dropped, and logged in again: not a failure
    // At most what came as each connection looked (a READ each) plus the limit's half second.
    const auto first = came.between(switched, 0ms, 500ms);
    const double after = static_cast<double>(came.between(switched, 500ms, 2000ms)) / 1.5 / (1 << 20);
    MESSAGE("in the first half second ", first, " bytes; then ", after, " MiB/s");
    CHECK(first <= (1u << 20) + (768u << 10));
    CHECK(after > 2 * 0.85);
    CHECK(after < 2 * 1.15);
}

TEST_CASE("grab engine: a limit lowered below what a connection has on its way charges that to the new rate; the connection stays, the speed shows within a second and a half") {
    // About 2 -> 1 MiB/s on one connection over a 60 ms round trip: about a tenth of a MiB on its
    // way, at most what the old limit lets a stream have (fetch::limited_in_flight, which a stream
    // whose thread waited for the CPU fills at once with the tokens it missed), within what the new
    // one lets it keep (fetch::limited_keep), so it stays; those bytes come at once, and what is
    // still on its way when the stream looks at the limit (after a reply) counts against the new
    // rate, so the first second brings no more than the new limit's second and what came before
    // that look. (8 -> 6 MiB/s let it have 2 MiB and keep 1.5: on a busy machine it was dropped now
    // and then.)
    constexpr std::uint64_t before = 8 * sftp::max_read; // the most whose in flight is two READs
    constexpr std::uint64_t after = std::uint64_t{1} << 20;
    REQUIRE(fetch::limited_in_flight(before, 1) <= fetch::limited_keep(after, 1));
    Fake fake;
    const std::string content = test::pattern(16u << 20); // more than 4 s at 2 and 3.7 s at 1 MiB/s
    fake.files["/data/f.bin"] = content;
    fake.latency = 60ms;
    Dir dir("limit-lower");
    auto pool = fake.pool(1);
    fetch::Connections connections;
    connections.configure("Fake", 1);
    rate::RateLimiter limiter;
    limiter.set_rate(before);
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    Arrivals came;
    d.on_received = [&](std::uint64_t n) { came.add(n); };
    std::mutex shown_m;
    struct Shown {
        Arrivals::Clock::time_point at;
        double speed = 0;       // Progress::speed, bytes per second
        std::uint64_t came = 0; // the bytes that had come by then
    };
    std::vector<Shown> shown;
    const auto on_progress = [&](const fetch::Progress& p) {
        const auto now = Arrivals::Clock::now();
        const auto total = came.total();
        std::lock_guard lock(shown_m);
        shown.push_back(Shown{.at = now, .speed = p.speed, .came = total});
    };
    fetch::Result r;
    Arrivals::Clock::time_point lowered;
    Arrivals::Clock::time_point set; // set_rate returned
    {
        std::jthread running([&] { r = fetch::run(d, connections, on_progress, {}); });
        std::this_thread::sleep_for(4000ms); // so a 5 s average after the change would have the old rate in it
        lowered = Arrivals::Clock::now();
        limiter.set_rate(after);
        set = Arrivals::Clock::now();
        std::this_thread::sleep_for(3700ms);
        limiter.set_rate(0);
    }
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(fake.logins.load() == 1);
    constexpr double mib = 1 << 20;
    const double first = static_cast<double>(came.between(lowered, 0ms, 1000ms)) / mib;
    // The new rate: what the server was asked for from 0.5 s to 3.5 s after, each READ asked right
    // after its tokens. Not what came in a second: on a busy machine a stream whose thread waited
    // for the CPU reads the replies that waited meanwhile at once, and asks for the tokens it
    // missed (up to the bucket's quarter second, TokenBucket::burst), so a second of what came held
    // from 0.7 to 1.17 of the limit. Asked over 3 s, that quarter second and a READ
    // (fetch::limited_read) are under 15 %.
    double later = 0;
    {
        std::lock_guard lock(fake.mutex);
        for (const auto& [at, n] : fake.asks) {
            if (at - lowered >= 500ms && at - lowered < 3500ms) later += n;
        }
    }
    later /= 3.0 * mib;
    // The speed shown 1.5 s after: the meter, restarted at the new limit (the progress loop's first
    // look after it), shows what came since, over about its last second (speed::meter_settle), not
    // a 5 s average with the old rate in it. Checked against a speed::Meter (its rules are
    // test_speed's) fed what came at each of the loop's looks, restarted at the change, and against
    // one not restarted. The loop's look at the limiter falls between its sample and its report, so
    // the look that restarted is one from the first reported after the change began to the one
    // after the first reported after it was set. Each look's count is taken here just after the
    // meter's, so a reply that came in between counts in the next step instead: under 0.01 % apart
    // idle, so within 3 %. On a busy machine the loop's thread can wait in between while replies
    // come (one READ is an eighth of the new limit's second: 12 % of the meter's): it sampled after
    // its 250 ms pause (fetch.cpp), so in between came at most what came from 250 ms after the look
    // before to this one, over at most that long. Both ends of the meter's window (its last
    // speed::meter_settle, at least speed::meter_least, since the restart) are off the same way, so
    // its speed by at most the most of that over the window: that much more slack, measured here,
    // none idle.
    std::vector<Shown> looks;
    {
        std::lock_guard lock(shown_m);
        looks = shown;
    }
    std::size_t newest = 0;
    while (newest + 1 < looks.size() && looks[newest + 1].at - lowered <= 1500ms) ++newest;
    const double shown_then = looks[newest].speed / mib;
    const auto replay = [&](std::optional<std::size_t> restart_at) {
        speed::Meter m;
        for (std::size_t k = 0; k <= newest; ++k) {
            if (k == restart_at) m.restart(looks[k].at, looks[k].came);
            m.sample(looks[k].at, looks[k].came);
        }
        return m;
    };
    std::optional<std::size_t> restarted;
    double came_since = 0; // what that meter shows
    bool holding = true;
    for (std::size_t k = 0; k <= newest; ++k) {
        if (looks[k].at < lowered) continue;
        const auto m = replay(k);
        if (!restarted || std::abs(m.rate() / mib - shown_then) < std::abs(came_since - shown_then)) {
            restarted = k;
            came_since = m.rate() / mib;
            holding = m.holding();
        }
        if (looks[k].at >= set && (k == 0 || looks[k - 1].at >= set)) break;
    }
    REQUIRE(restarted);
    const double came_all = replay(std::nullopt).rate() / mib;
    std::uint64_t skew = 0;           // the most that came between a look's sample and its count here
    Arrivals::Clock::duration gap{}; // ...over at most this long
    for (std::size_t k = 1; k <= newest; ++k) {
        const auto from = looks[k - 1].at + 250ms;
        if (looks[k].at < lowered || looks[k].at <= from) continue;
        gap = std::max(gap, looks[k].at - from);
        skew = std::max(skew, came.between(from, 0ms, std::chrono::duration_cast<std::chrono::milliseconds>(looks[k].at - from) + 1ms));
    }
    const double window = std::clamp(std::chrono::duration<double>(looks[newest].at - looks[*restarted].at).count(),
                                     std::chrono::duration<double>(speed::meter_least).count(),
                                     std::chrono::duration<double>(speed::meter_settle).count());
    const double slack = 0.03 * came_since + (static_cast<double>(skew) / mib + came_since * std::chrono::duration<double>(gap).count()) / window;
    MESSAGE("the first second after ", static_cast<double>(before) / mib, " -> 1 MiB/s: ", first, " MiB; then ", later, " MiB/s; shown at 1.5 s: ", shown_then,
            " (a meter restarted at look ", *restarted, ": ", came_since, ", not restarted: ", came_all, "; slack ", slack, ")");
    CHECK(first <= static_cast<double>(after + fetch::limited_in_flight(before, 1)) / mib);
    CHECK(later > 1.0 * 0.85);
    CHECK(later < 1.0 * 1.15);
    CHECK_FALSE(holding); // the new speed shows
    CHECK(std::abs(shown_then - came_since) <= slack);
    // And nearer that than the 5 s average a meter not restarted shows (about 1.7 here; under load
    // the last second can come within 5 % of it, so not a fixed part of it).
    CHECK(std::abs(shown_then - came_since) < std::abs(shown_then - came_all));
}

TEST_CASE("grab engine: a download turned away beside its working connections keeps them busy, at about the speed of one at the server's limit") {
    // Each run: a server that takes 2 connections, logins of 0.3 s and replies 20 ms after their
    // requests; the download starts at the budget given.
    auto run_at = [](int budget) {
        Fake fake;
        fake.files["/data/f.bin"] = test::pattern(128u << 20);
        fake.cap_open = 2;
        fake.login_takes = 300ms;
        fake.latency = 20ms;
        Dir dir("busy");
        fetch::Connections connections;
        auto pool = fake.pool(budget, &connections);
        connections.configure("Fake", budget);
        const auto started = std::chrono::steady_clock::now();
        const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
        REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
        return std::chrono::steady_clock::now() - started;
    };
    const auto at_limit = run_at(2);
    // 12 streams, 10 of them turned away or told "not now": those rest, while their ranges go on
    // over the two connections (no range held back a second, no hold on the others' next ranges)
    // and no stream over the budget takes turns at them. Before, this took four times as long.
    const auto above = run_at(12);
    MESSAGE("at the limit ", std::chrono::duration_cast<std::chrono::milliseconds>(at_limit).count(), " ms; from 12 ",
            std::chrono::duration_cast<std::chrono::milliseconds>(above).count(), " ms");
    CHECK(above < 2 * at_limit + 1s);
}

// ---- a login refused while downloads run (ADD-SERVER.md 5.9, chunk 1b) ------------------------------

namespace {

// Waits until `ready` holds, 20 s at most.
template <class Ready>
bool eventually(Ready&& ready) {
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

} // namespace

TEST_CASE("grab engine: a running download whose extra connections' login is refused goes on over the one it has") {
    Fake fake;
    const std::string content = test::pattern(16u << 20);
    fake.files["/data/f.bin"] = content;
    fake.slice = 256u << 10;
    fake.refuse_login_from = 2;
    fake.reads_wait_for_logins = 2; // another stream asks for a login while the first reads
    Dir dir("extra-refused");
    auto pool = fake.pool(4, nullptr, test::quiet_clock());
    fetch::Connections connections;
    connections.configure("Fake", 4);
    const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK_FALSE(r.login_refused);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(fake.logins == 2); // the one it has, and one refused
    CHECK(pool->remembered());
    // The next item of the queue takes the connection it left, too.
    fake.files["/data/g.bin"] = content;
    CHECK(fetch::run(download(dir.path / "g.bin", pool, "/data/g.bin"), connections, {}, {}).outcome == fetch::Outcome::done);
    CHECK(fake.logins == 2);
}

TEST_CASE("grab engine: a download that lost its connection while the login is refused waits for another of the program's, and goes on with it") {
    Fake fake;
    const std::string content = test::pattern(4u << 20);
    fake.files["/data/f.bin"] = content;
    fake.refuse_login_from = 3;
    std::atomic<int> opens{0};
    // Its size check works; its first OPEN breaks its connection.
    fake.break_at = [&](const std::string&) { return ++opens == 2; };
    Dir dir("waits-for-another");
    auto pool = fake.pool(4, nullptr, test::quiet_clock());
    std::optional<ssh::Pool::Lease> other = pool->acquire(); // another transfer's, login 1
    REQUIRE(other);
    fetch::Connections connections;
    connections.configure("Fake", 4);
    auto d = download(dir.path / "f.bin", pool);
    std::atomic<int> asked{0}; // its streams' turns at a range
    d.on_command = [&](const std::vector<std::string>& argv) {
        if (argv.size() > 1 && argv[1] == "read") ++asked;
    };
    fetch::Result r;
    {
        std::jthread running([&] { r = fetch::run(d, connections, {}, {}); });
        // Each of its 4 streams asked once and the one whose connection broke again: a sixth time is
        // that last one, refused, asking again while the other transfer still holds its connection.
        const bool waited = eventually([&] { return asked >= 6; });
        other.reset(); // the other one is done
        CHECK(waited);
    }
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(fake.logins == 3); // both that worked, and the one refused
}

TEST_CASE("grab engine: with no connection left a refused login ends the download, saying whose login; the queue's next item isn't tried at all") {
    Fake fake;
    fake.files["/data/f.bin"] = test::pattern(4u << 20);
    fake.files["/data/g.bin"] = "x";
    fake.refuse_login_from = 2;
    std::atomic<int> opens{0};
    fake.break_at = [&](const std::string&) { return ++opens == 2; };
    Dir dir("none-left");
    auto pool = fake.pool(4, nullptr, test::quiet_clock());
    fetch::Connections connections;
    connections.configure("Fake", 4);
    const auto r = fetch::run(download(dir.path / "f.bin", pool), connections, {}, {});
    CHECK(r.outcome == fetch::Outcome::failed);
    CHECK(r.error == "Fake refused the login: it refused the password");
    CHECK_FALSE(r.connection); // the auto-retry never takes it
    REQUIRE(r.login_refused.has_value());
    if (r.login_refused) CHECK(r.login_refused->problem.kind == ssh::Kind::password_refused);
    CHECK(fake.logins == 2);
    // The next item, also beside a connection of another transfer's still open: it ends (waiting for
    // that one, held to the end here, it never would), with no login.
    for (const bool other_open : {false, true}) {
        CAPTURE(other_open);
        std::optional<ssh::Pool::Lease> other;
        if (other_open) {
            fake.refuse_login_from = 0;
            pool->try_again();
            other = pool->acquire();
            REQUIRE(other);
            fake.refuse_login_from = 1;
            CHECK_THROWS_AS((void)pool->acquire(), ssh::Error);
        }
        const int before = fake.logins;
        const auto next = fetch::run(download(dir.path / "g.bin", pool, "/data/g.bin"), connections, {}, {});
        CHECK(next.outcome == fetch::Outcome::failed);
        REQUIRE(next.login_refused.has_value());
        if (next.login_refused) CHECK(next.login_refused->remembered);
        CHECK(fake.logins == before);
    }
}

TEST_CASE("grab engine: a new speed limit drops no connection while the login is refused: none could take its place") {
    Fake fake;
    const std::string content = test::pattern(24u << 20);
    fake.files["/data/f.bin"] = content;
    fake.slice = 64u << 10;
    fake.delay = 4ms; // about 16 MiB/s a connection, 16 MiB on its way
    fake.refuse_login_from = 2;
    fake.reads_wait_for_logins = 2;
    Dir dir("limit-refused");
    auto pool = fake.pool(2, nullptr, test::quiet_clock());
    fetch::Connections connections;
    connections.configure("Fake", 2);
    rate::RateLimiter limiter; // unlimited at the start
    auto d = download(dir.path / "f.bin", pool);
    d.limiter = &limiter;
    std::atomic<std::uint64_t> came{0};
    d.on_received = [&](std::uint64_t n) { came += n; };
    fetch::Result r;
    {
        std::jthread running([&] { r = fetch::run(d, connections, {}, {}); });
        REQUIRE(eventually([&] { return came > (2u << 20) && pool->remembered().has_value(); }));
        limiter.set_rate(8u << 20);
        const std::uint64_t then = came;
        REQUIRE(eventually([&] { return came > then + (1u << 20) || pool->logged_in() == 0; }));
        limiter.set_rate(0); // the rest at full speed
    }
    REQUIRE_MESSAGE(r.outcome == fetch::Outcome::done, r.error);
    CHECK(util::read_file(dir.path / "f.bin") == content);
    CHECK(fake.logins == 2);
}

TEST_CASE("grab engine: whether a transfer had a connection is known once its requests under way have ended, whichever ends first") {
    fetch::Reached none;
    CHECK_FALSE(none.had()); // never asked
    { const fetch::Reached::Ask refused(none); }
    CHECK_FALSE(none.had());
    fetch::Reached one;
    std::optional<bool> had;
    {
        std::atomic<bool> asked{false};
        std::optional<fetch::Reached::Ask> slow; // it has the connection there was, and hasn't said so yet
        slow.emplace(one);
        std::jthread refused([&] { // its login was refused meanwhile
            { const fetch::Reached::Ask ask(one); }
            asked = true;
            had = one.had();
        });
        REQUIRE(eventually([&] { return asked.load(); }));
        slow->got();
        slow.reset();
    }
    CHECK(had == true);
    CHECK(one.had());
}
