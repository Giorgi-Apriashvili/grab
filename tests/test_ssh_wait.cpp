// How a connection waits for its server (ADD-SERVER.md 5.3, chunk 2b): the scan as long as a login, several
// addresses one after the other, a turned-away scan tried again, and Cancel in every wait, which ends it
// without waiting the wait out. The lookups and the connects that have to go a given way are injected
// (ssh::set_network) and the servers are sockets on 127.0.0.1. Nothing here is timed: a cancelled wait is
// told by what it left behind (the lookup still under way, the server seeing the connection close), and
// each wait it would otherwise sit out is far longer than the case may take.

#include "cli_console.hpp"
#include "conn_budget.hpp"
#include "proxy.hpp"
#include "server_ops.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;

TEST_CASE("ssh wait: the command says once that it still waits, and not at all when the answer came first") {
    std::mutex mutex;
    std::condition_variable said;
    int times = 0;
    const auto say = [&] {
        std::scoped_lock lock(mutex);
        ++times;
        said.notify_all();
    };
    {
        const StillWaiting waiting(say, 0ms);
        std::unique_lock lock(mutex);
        CHECK(said.wait_for(lock, 20s, [&] { return times > 0; }));
    }
    CHECK(times == 1);
    { const StillWaiting answered(say, 1h); } // gone at once, not after its hour
    CHECK(times == 1);
}

TEST_CASE("ssh wait: the command says once that it is still stopping, only after Ctrl+C and only while it is") {
    std::mutex mutex;
    std::condition_variable said;
    int times = 0;
    const auto say = [&] {
        std::scoped_lock lock(mutex);
        ++times;
        said.notify_all();
    };
    std::stop_source stop;
    { const StillStopping never(stop.get_token(), say, 0ms); }
    CHECK(times == 0); // no Ctrl+C
    {
        const StillStopping stopping(stop.get_token(), say, 0ms);
        stop.request_stop();
        std::unique_lock lock(mutex);
        CHECK(said.wait_for(lock, 20s, [&] { return times > 0; }));
    }
    CHECK(times == 1);
    { const StillStopping ended(stop.get_token(), say, 1h); } // ended before its hour
    CHECK(times == 1);
}

#ifdef _WIN32
#include "fake_proxy.hpp"
#include "one_shot_server.hpp"

#include <winsock2.h> // IWYU pragma: keep (the socket API)
#include <inaddr.h>
#include <minwindef.h>

namespace {

using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

// The waits a cancelled connection would sit out if nothing looked at its stop.
constexpr auto long_wait = 60s;

// The network of these tests in place of this PC's, for as long as it lives.
struct FakeNetwork {
    explicit FakeNetwork(ssh::Network n) { ssh::set_network(std::move(n)); }
    ~FakeNetwork() { ssh::set_network({}); }
    FakeNetwork(const FakeNetwork&) = delete;
    FakeNetwork& operator=(const FakeNetwork&) = delete;
};

bool eventually(const std::function<bool()>& done) {
    for (const auto until = Clock::now() + 20s; Clock::now() < until;) {
        if (done()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return done();
}

// What a StepServer does with a connection: reads grab's hello, writes a login gate's words and closes;
// closes at once; sends its hello and closes; says nothing; sends its hello and says nothing more; or
// speaks SSH with nothing in common with grab, which ends a scan with an answer of its own.
enum class Step { words, hang_up, hello_then_close, silent, hello_only, speaks };

// A server on 127.0.0.1 that takes connections one after another, each by the next step, the last one
// again and again.
class StepServer {
public:
    explicit StepServer(std::vector<Step> steps) : steps_(std::move(steps)) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        listening_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(at);
        REQUIRE(::bind(listening_, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0);
        REQUIRE(::listen(listening_, 16) == 0);
        REQUIRE(::getsockname(listening_, reinterpret_cast<sockaddr*>(&at), &length) == 0);
        port = ntohs(at.sin_port);
        ssh::forget_refused_login("127.0.0.1", port); // an earlier test's server may have had this port
        thread_ = std::jthread([this] { serve(); });
    }
    ~StepServer() {
        done_ = true;
        closesocket(listening_);
    }
    StepServer(const StepServer&) = delete;
    StepServer& operator=(const StepServer&) = delete;

    int port = 0;
    [[nodiscard]] int connections() const { return connections_; }
    // Connections whose client's end this server saw: closed by it, not by this server.
    [[nodiscard]] int left() const { return left_; }
    // What it did with each connection so far, for a failed check: which side was waiting.
    [[nodiscard]] std::string trail() const {
        const std::scoped_lock lock(mutex_);
        return trail_;
    }

private:
    void serve() {
        for (;;) {
            const SOCKET c = ::accept(listening_, nullptr, nullptr);
            if (c == ~SOCKET{0}) return; // INVALID_SOCKET: the listening socket was closed
            const Step step = steps_[std::min(static_cast<std::size_t>(connections_), steps_.size() - 1)];
            ++connections_;
            note(std::format("[{}: step {}", connections_.load(), static_cast<int>(step)));
            if (step == Step::words) {
                (void)read(c, true);
                say(c, test::gate_words);
                ::shutdown(c, SD_SEND);
            } else if (step == Step::hello_then_close) {
                (void)read(c, true);
                say(c, "SSH-2.0-FakeServer\r\n");
                ::shutdown(c, SD_SEND);
            } else if (step == Step::hello_only) {
                say(c, "SSH-2.0-FakeServer\r\n");
            } else if (step == Step::speaks) {
                say(c, "SSH-2.0-FakeServer\r\n" +
                           test::kexinit_packet("diffie-hellman-group1-sha1", "ssh-ed25519", "aes128-ctr", "hmac-sha2-256"));
            }
            note(", its part done");
            if (step != Step::hang_up && read(c, false)) ++left_;
            closesocket(c);
            note(", closed]");
        }
    }
    void note(std::string_view what) {
        const std::scoped_lock lock(mutex_);
        trail_ += what;
    }
    static void say(SOCKET c, std::string_view text) { ::send(c, text.data(), static_cast<int>(text.size()), 0); }
    // Reads until the client's line ends (`line`) or its end comes: true for that one.
    [[nodiscard]] bool read(SOCKET c, bool line) const {
        while (!done_) {
            fd_set there;
            FD_ZERO(&there);
            FD_SET(c, &there);
            timeval wait{.tv_sec = 0, .tv_usec = 20'000};
            if (::select(0, &there, nullptr, nullptr, &wait) <= 0) continue;
            char ch = 0;
            if (::recv(c, &ch, 1, 0) <= 0) return true;
            if (line && ch == '\n') return false;
        }
        return false;
    }

    std::vector<Step> steps_;
    mutable std::mutex mutex_;
    std::string trail_;
    SOCKET listening_ = ~SOCKET{0};
    std::atomic<bool> done_{false};
    std::atomic<int> connections_{0};
    std::atomic<int> left_{0};
    std::jthread thread_;
};

constexpr std::array<milliseconds, 4> short_pauses{1ms, 1ms, 1ms, 1ms};

ssh::Reach waits(milliseconds connect, milliseconds io) {
    ssh::Reach r;
    r.connect_timeout = connect;
    r.io_timeout = io;
    return r;
}

ssh::Problem scan_failed(const std::string& host, int port, const ssh::Reach& reach = {}, const ssh::Watch& watch = {}) {
    const auto keys = ssh::scan_host_keys(host, port, watch, reach, short_pauses);
    REQUIRE_FALSE(keys.has_value());
    return keys.error_or(ssh::Problem{});
}

// known_hosts pinning some key for host:port, so that a login gets as far as the network.
struct Pins {
    std::filesystem::path file;
    Pins(std::string_view host, int port) : file(std::filesystem::temp_directory_path() / "grab-test-wait-known_hosts") {
        const ssh::HostKey key{.type = "ssh-ed25519",
                               .key = "AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq",
                               .fingerprint = ""};
        REQUIRE(util::write_file_atomic(file, ssh::known_host_line(host, port, key) + "\n"));
    }
    ~Pins() {
        std::error_code ec;
        std::filesystem::remove(file, ec);
    }
    Pins(const Pins&) = delete;
    Pins& operator=(const Pins&) = delete;
};

ssh::Target target_at(const Pins& pins, const std::string& host, int port, milliseconds connect = long_wait) {
    ssh::Target t;
    t.host = host;
    t.port = port;
    t.user = "u";
    t.password = "fake-pw"; // a login way that can work here: else nothing is dialled at all
    t.known_hosts = pins.file;
    t.connect_timeout = connect;
    t.timeout = long_wait;
    return t;
}

// What a login ends with.
ssh::Error login_failed(const ssh::Target& target, const ssh::Watch& watch = {}) {
    try {
        const ssh::Connection c(target, "Box", watch);
    } catch (const ssh::Error& e) {
        return e;
    }
    FAIL("logged in");
    return {budget::Failure::other, "logged in"};
}

// Asks `stop` to stop once `when` holds.
std::jthread stop_when(std::stop_source& stop, std::function<bool()> when) {
    return std::jthread([&stop, when = std::move(when)] {
        (void)eventually(when);
        stop.request_stop();
    });
}

} // namespace

// ---- how long ---------------------------------------------------------------------------------

TEST_CASE("ssh wait: a scan connects within a login's own time, 30 s unless it is given one (ADD-SERVER.md 5.3)") {
    std::vector<milliseconds> limits;
    const FakeNetwork network({
        .look_up = {},
        .dial = [&](const std::string&, int, milliseconds limit) -> std::optional<ssh::Network::Dialled> {
            limits.push_back(limit);
            return ssh::Network::Dialled{.error = 0, .waited = limit};
        },
        .online = {},
    });
    CHECK(scan_failed("203.0.113.9", 22).what == "203.0.113.9:22 didn't answer within 30 s");
    CHECK(scan_failed("203.0.113.9", 22, waits(45s, 5s)).what == "203.0.113.9:22 didn't answer within 45 s");
    CHECK(limits == std::vector<milliseconds>{30s, 45s});
}

TEST_CASE("ssh wait: a scan waits for the server's hello as long as a login does, the io timeout") {
    const StepServer silent({Step::silent});
    CHECK(scan_failed("127.0.0.1", silent.port, waits(5s, 300ms)).what ==
          std::format("127.0.0.1:{} accepted the connection but said nothing for 300 ms", silent.port));
    CHECK(silent.connections() == 1); // it answered in its way: not tried again
    // The same time covers a hello with nothing after it (long enough for the hello to come first).
    const StepServer halfway({Step::hello_only});
    const auto p = scan_failed("127.0.0.1", halfway.port, waits(5s, 3s));
    CHECK(p.what.starts_with(std::format("can't read the host keys of 127.0.0.1:{}: ", halfway.port)));
    CHECK(p.what.ends_with("Timed out waiting on socket"));
}

TEST_CASE("ssh wait: of several addresses each but the last waits 10 s at most, the last one all of it, in a scan and in a login") {
    std::vector<std::pair<std::string, milliseconds>> dialled;
    const FakeNetwork network({
        .look_up = [](const std::string&) -> std::optional<ssh::Network::Looked> {
            return ssh::Network::Looked{.error = 0, .addresses = {"2001:db8::1", "203.0.113.7", "203.0.113.8"}};
        },
        .dial = [&](const std::string& address, int, milliseconds limit) -> std::optional<ssh::Network::Dialled> {
            dialled.emplace_back(address, limit);
            return ssh::Network::Dialled{.error = 0, .waited = limit};
        },
        .online = {},
    });
    const auto limits = [&](milliseconds first, milliseconds second, milliseconds last) {
        return std::vector<std::pair<std::string, milliseconds>>{{"2001:db8::1", first}, {"203.0.113.7", second}, {"203.0.113.8", last}};
    };
    std::vector<std::string> told;
    const ssh::Watch watch{.stop = {}, .trying = [&](const std::string& address) { told.push_back(address); }};
    CHECK(scan_failed("three.example", 22, {}, watch).what ==
          "three.example:22 didn't answer within 50 s (tried 2001:db8::1, 203.0.113.7 and 203.0.113.8)");
    CHECK(dialled == limits(10s, 10s, 30s));
    // Whoever waits is told which one is tried now.
    CHECK(told == std::vector<std::string>{"2001:db8::1", "203.0.113.7", "203.0.113.8"});
    dialled.clear();
    const Pins pins("three.example", 22);
    CHECK(login_failed(target_at(pins, "three.example", 22, 30s)).problem.kind == ssh::Kind::no_answer);
    CHECK(dialled == limits(10s, 10s, 30s));
    dialled.clear();
    (void)scan_failed("three.example", 22, waits(4s, 4s));
    CHECK(dialled == limits(4s, 4s, 4s)); // a shorter time is each one's
    dialled.clear();
    (void)scan_failed("three.example", 22, waits(0ms, 4s));
    CHECK(dialled == limits(10s, 10s, 0ms)); // no limit: the last one as long as the system tries
    // Through a proxy one deadline covers the proxy's addresses, as before.
    dialled.clear();
    told.clear();
    auto through = waits(2min, 4s);
    through.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "proxy.example", .port = 1080, .user = "", .password = ""};
    (void)scan_failed("three.example", 22, through, watch);
    CHECK(dialled == limits(2min, 2min, 2min));
    CHECK(told.empty()); // the proxy's addresses, not the server's
}

TEST_CASE("ssh wait: a name with one address names none; one that answers is tried first by the scan's next connection") {
    const StepServer gate({Step::words, Step::speaks});
    std::vector<std::pair<std::string, milliseconds>> dialled;
    std::vector<std::string> addresses{"127.0.0.1"};
    const FakeNetwork network({
        .look_up = [&](const std::string&) { return std::optional(ssh::Network::Looked{.error = 0, .addresses = addresses}); },
        .dial = [&](const std::string& address, int, milliseconds limit) -> std::optional<ssh::Network::Dialled> {
            dialled.emplace_back(address, limit);
            if (address == "2001:db8::1") return ssh::Network::Dialled{.error = 0, .waited = limit};
            return std::nullopt; // the real one
        },
        .online = {},
    });
    int told = 0;
    const ssh::Watch watch{.stop = {}, .trying = [&](const std::string&) { ++told; }};
    SUBCASE("one address") {
        CHECK(scan_failed("one.example", gate.port, waits(5s, long_wait), watch).kind == ssh::Kind::nothing_in_common);
        CHECK(told == 0);
    }
    SUBCASE("a dead one first: waited for once, not at every handshake; the one that answers has the whole time wherever it comes") {
        addresses = {"2001:db8::1", "127.0.0.1"};
        CHECK(scan_failed("two.example", gate.port, waits(30s, long_wait), watch).kind == ssh::Kind::nothing_in_common);
        CHECK(dialled == std::vector<std::pair<std::string, milliseconds>>{{"2001:db8::1", 10s}, {"127.0.0.1", 30s}, {"127.0.0.1", 30s}});
        CHECK(gate.connections() == 2);
    }
}

// ---- turned away -----------------------------------------------------------------------------

TEST_CASE("ssh wait: a scan turned away is tried again, with one set of pauses for all its handshakes (ADD-SERVER.md 5.3)") {
    using Result = std::expected<std::string, ssh::ShakeError>;
    const std::string key("\0\0\0\x0bssh-ed25519" "x", 16);
    std::vector<ssh::Kind> steps; // what each handshake ends with; Kind::other: a key, or none left in common
    bool by_server = true;        // it is the server that turned it away, not the way to it
    int shakes = 0;
    bool keyed = false;
    const ssh::Shake shake = [&](std::string_view) -> Result {
        const auto at = static_cast<std::size_t>(shakes++);
        const ssh::Kind kind = at < steps.size() ? steps[at] : ssh::Kind::other;
        if (kind != ssh::Kind::other) {
            const bool away = by_server && (kind == ssh::Kind::closed_early || kind == ssh::Kind::turned_away);
            return std::unexpected(ssh::ShakeError{
                .no_match = false, .lost = false, .problem = {.kind = kind, .what = "turned away"}, .turned_away = away});
        }
        if (!std::exchange(keyed, true)) return key;
        return std::unexpected(ssh::ShakeError{.no_match = true, .lost = false, .problem = {.what = "none left"}});
    };
    const auto scan = [&](std::vector<ssh::Kind> s) {
        steps = std::move(s);
        shakes = 0;
        keyed = false;
        return ssh::scan_host_keys(shake, "x:22", {}, short_pauses);
    };
    constexpr auto closed = ssh::Kind::closed_early;
    constexpr auto away = ssh::Kind::turned_away;
    constexpr auto key_read = ssh::Kind::other;
    // Twice before its first key, twice before its second handshake: the four pauses there are.
    CHECK(scan({away, closed, key_read, closed, away}).has_value());
    CHECK(shakes == 6);
    // A fifth time, whichever handshake it is: that is the answer.
    const auto fifth = scan({away, closed, key_read, closed, away, away});
    REQUIRE_FALSE(fifth.has_value());
    CHECK(fifth.error().kind == away);
    CHECK(shakes == 6);
    CHECK_FALSE(scan({closed, closed, closed, closed, closed}).has_value());
    CHECK(shakes == 5);
    // Nothing else is: it wouldn't change by waiting.
    for (const auto kind : {ssh::Kind::not_ssh, ssh::Kind::silent, ssh::Kind::connection_refused, ssh::Kind::no_answer}) {
        CHECK_FALSE(scan({kind}).has_value());
        CHECK(shakes == 1);
    }
    // Nor a jump host that turns grab away: its own login was tried again already.
    by_server = false;
    CHECK_FALSE(scan({closed}).has_value());
    CHECK(shakes == 1);
}

TEST_CASE("ssh wait: a gate that turns the scan away twice, by its words, a close or after its hello, and then lets it in is read") {
    for (const Step away : {Step::words, Step::hang_up, Step::hello_then_close}) {
        const StepServer gate({away, away, Step::speaks});
        const auto p = scan_failed("127.0.0.1", gate.port, waits(long_wait, long_wait));
        CHECK_MESSAGE(p.kind == ssh::Kind::nothing_in_common, p.what, gate.trail()); // it got as far as the key exchange
        CHECK_MESSAGE(gate.connections() == 3, gate.trail());
    }
    // One that goes on turning it away says so in the end, in its last words.
    const StepServer shut({Step::words});
    CHECK(scan_failed("127.0.0.1", shut.port, waits(long_wait, long_wait)).what == "127.0.0.1 turned grab away: it said \"Not allowed at this time\"");
    CHECK(shut.connections() == 5);
    // Add's, Edit's and Trust's scan does, with a Test's own pauses.
    const StepServer busy({Step::words, Step::speaks});
    const auto keys = server_ops::scan_host_keys("127.0.0.1", busy.port, {}, waits(long_wait, long_wait));
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().kind == ssh::Kind::nothing_in_common);
    CHECK(busy.connections() == 2);
}

TEST_CASE("ssh wait: Cancel ends a scan's pause before its next try") {
    const StepServer shut({Step::words});
    std::stop_source stop;
    const auto stopper = stop_when(stop, [&] { return shut.left() > 0; }); // it was turned away: it pauses now
    constexpr std::array<milliseconds, 1> pauses{long_wait};
    const auto began = Clock::now();
    const auto keys = ssh::scan_host_keys("127.0.0.1", shut.port, {.stop = stop.get_token(), .trying = {}}, waits(long_wait, long_wait), pauses);
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().what == "cancelled");
    CHECK(shut.connections() == 1);
    CHECK(Clock::now() - began < long_wait);
}

// ---- Cancel ------------------------------------------------------------------------------------

TEST_CASE("ssh wait: Cancel ends a name's lookup that is still under way, in a scan and in a login") {
    // A resolver that answers only once it is let go; shared with the lookup's thread, which outlives the
    // connection that gave up on it.
    struct Resolver {
        std::mutex mutex;
        std::condition_variable changed;
        bool asked = false;
        bool let_go = false;
        bool answered = false;
    };
    for (const bool login : {false, true}) {
        CAPTURE(login);
        const auto r = std::make_shared<Resolver>();
        const FakeNetwork network({
            .look_up = [r](const std::string&) -> std::optional<ssh::Network::Looked> {
                std::unique_lock lock(r->mutex);
                r->asked = true;
                (void)r->changed.wait_for(lock, long_wait, [&] { return r->let_go; });
                r->answered = true;
                r->changed.notify_all();
                return ssh::Network::Looked{.error = 0, .addresses = {"203.0.113.9"}};
            },
            .dial = [](const std::string&, int, milliseconds) -> std::optional<ssh::Network::Dialled> {
                return ssh::Network::Dialled{.error = 10061, .waited = 0ms};
            },
            .online = {},
        });
        std::stop_source stop;
        const auto stopper = stop_when(stop, [&] {
            std::scoped_lock lock(r->mutex);
            return r->asked;
        });
        const ssh::Watch watch{.stop = stop.get_token(), .trying = {}};
        if (login) {
            const Pins pins("slow.example", 22);
            CHECK(login_failed(target_at(pins, "slow.example", 22), watch).cancelled);
        } else {
            CHECK(scan_failed("slow.example", 22, {}, watch).what == "cancelled");
        }
        std::unique_lock lock(r->mutex);
        CHECK_FALSE(r->answered); // given up while the lookup was still under way
        r->let_go = true;
        r->changed.notify_all();
        CHECK(r->changed.wait_for(lock, 20s, [&] { return r->answered; }));
    }
}

TEST_CASE("ssh wait: Cancel ends a connect that has no answer yet, and closes its socket") {
    const auto open = ssh::open_sockets();
    std::stop_source stop;
    // Asked to stop as the connect starts. Windows tries a port nobody listens on for about 2 s before it
    // says so, and that would be the answer.
    const FakeNetwork network({
        .look_up = {},
        .dial = [&](const std::string&, int, milliseconds) -> std::optional<ssh::Network::Dialled> {
            stop.request_stop();
            return std::nullopt; // the real one
        },
        .online = {},
    });
    const Pins pins("127.0.0.1", 1);
    const auto e = login_failed(target_at(pins, "127.0.0.1", 1), {.stop = stop.get_token(), .trying = {}});
    CHECK_MESSAGE(e.cancelled, e.what());
    CHECK(std::string_view(e.what()) == "cancelled");
    CHECK(e.kind == budget::Failure::fatal); // nothing tries it again
    CHECK(ssh::open_sockets() == open);
}

TEST_CASE("ssh wait: Cancel ends a proxy's handshake, and closes the connection to it") {
    for (const auto kind : {proxy::Kind::socks5, proxy::Kind::http}) {
        const auto open = ssh::open_sockets();
        test::ProxyScript script;
        script.kind = kind;
        script.silent = true;
        const test::FakeProxy fake(script);
        const Pins pins("x.example", 22);
        auto target = target_at(pins, "x.example", 22);
        target.proxy = fake.proxy();
        std::stop_source stop;
        const auto stopper = stop_when(stop, [&] { return fake.connections() > 0; });
        const auto began = Clock::now();
        const auto e = login_failed(target, {.stop = stop.get_token(), .trying = {}});
        CHECK_MESSAGE(e.cancelled, e.what());
        CHECK(Clock::now() - began < long_wait);
        CHECK(ssh::open_sockets() == open);
        // The scan's goes the same way.
        ssh::Reach reach = waits(long_wait, long_wait);
        reach.proxy = target.proxy;
        std::stop_source again;
        const auto second = stop_when(again, [&] { return fake.connections() > 1; });
        CHECK(scan_failed("x.example", 22, reach, {.stop = again.get_token(), .trying = {}}).what == "cancelled");
        CHECK(Clock::now() - began < long_wait);
        CHECK(ssh::open_sockets() == open);
    }
}

TEST_CASE("ssh wait: Cancel ends the SSH handshake, before the server's hello and after it; the server sees the connection close") {
    for (const Step step : {Step::silent, Step::hello_only}) {
        const auto open = ssh::open_sockets();
        const StepServer server({step});
        const auto began = Clock::now();
        std::stop_source stop;
        const auto stopper = stop_when(stop, [&] { return server.connections() == 1; });
        CHECK(scan_failed("127.0.0.1", server.port, waits(long_wait, long_wait), {.stop = stop.get_token(), .trying = {}}).what ==
              "cancelled");
        CHECK(eventually([&] { return server.left() == 1; }));
        CHECK(ssh::open_sockets() == open);
        const Pins pins("127.0.0.1", server.port);
        std::stop_source again;
        const auto second = stop_when(again, [&] { return server.connections() == 2; });
        const auto e = login_failed(target_at(pins, "127.0.0.1", server.port), {.stop = again.get_token(), .trying = {}});
        CHECK_MESSAGE(e.cancelled, e.what());
        CHECK(eventually([&] { return server.left() == 2; }));
        CHECK(ssh::open_sockets() == open);
        CHECK(Clock::now() - began < long_wait);
    }
}

TEST_CASE("ssh wait: a connection given up before it starts dials nothing") {
    std::stop_source stop;
    stop.request_stop();
    const StepServer server({Step::silent});
    const Pins pins("127.0.0.1", server.port);
    CHECK(login_failed(target_at(pins, "127.0.0.1", server.port), {.stop = stop.get_token(), .trying = {}}).cancelled);
    CHECK(scan_failed("127.0.0.1", server.port, {}, {.stop = stop.get_token(), .trying = {}}).what == "cancelled");
    CHECK(server.connections() == 0);
}

TEST_CASE("ssh wait: a pool's Test that is cancelled while its server is silent ends as stopped, with nothing remembered of it") {
    const StepServer silent({Step::silent});
    const Pins pins("127.0.0.1", silent.port);
    ssh::Pools pools;
    const auto pool = pools.get("Box", target_at(pins, "127.0.0.1", silent.port), 2);
    std::stop_source stop;
    const auto stopper = stop_when(stop, [&] { return silent.connections() == 1; });
    const auto began = Clock::now();
    CHECK_FALSE(pool->acquire_new(stop.get_token(), ssh::interactive_retry, true).has_value());
    CHECK(Clock::now() - began < long_wait);
    CHECK(eventually([&] { return silent.left() == 1; }));
    CHECK(pool->open() == 0);
    CHECK_FALSE(pool->remembered().has_value());
    CHECK_FALSE(pool->trouble("cancelled").has_value());
}
#endif
