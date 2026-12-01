// Jump hosts (JUMPHOSTS.md chunk 0): the checked loopback pair, the pump against an in-memory jump
// host (bytes both ways, ends, backpressure, libssh2's one send at a time, more than 64 tunnels,
// keepalives, a lost jump host, quitting at each stage), the registry's one login and its kept
// refusal, the failure texts, the server's pin checked before anything is dialled, grab's own
// Connection through the pump to `rclone serve sftp`, and real libssh2 against `rclone serve sftp`
// as a jump host that refuses the channel. Nothing leaves 127.0.0.1.

#include "conn_budget.hpp"
#include "engine.hpp"
#include "jump.hpp"
#include "proxy.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "test_tools.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "fake_jump.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"

#include <winsock2.h> // IWYU pragma: keep (the socket API)

using namespace grab;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace {

// The registry's options for one test, set back at its end, every login stopped first.
struct JumpOptions {
    explicit JumpOptions(jump::Options o) : saved(jump::options()) { jump::set_options(std::move(o)); }
    ~JumpOptions() {
        try {
            jump::stop_all();
            jump::set_options(saved);
        } catch (...) {
            std::fputs("the jump hosts' logins didn't stop\n", stderr);
        }
    }
    JumpOptions(const JumpOptions&) = delete;
    JumpOptions& operator=(const JumpOptions&) = delete;
    jump::Options saved;
};

// The program closing for one test, allowed again at its end.
struct Allow {
    Allow() = default;
    ~Allow() { ssh::allow_connections(); }
    Allow(const Allow&) = delete;
    Allow& operator=(const Allow&) = delete;
};

ssh::Jump fake_jump(const std::string& name = "Main") {
    ssh::Target t;
    t.host = "jump.invalid";
    t.port = 22;
    t.user = "u";
    return ssh::Jump{.name = name, .target = t};
}

jump::Options fake_options(const std::shared_ptr<test::FakeJumpHost>& host) {
    jump::Options o;
    o.log_in = host->log_in();
    o.retry_refused = {50ms, 50ms, 50ms};
    return o;
}

SOCKET sock(std::uintptr_t s) { return static_cast<SOCKET>(s); }

void send_all(std::uintptr_t s, std::string_view data) {
    for (std::size_t at = 0; at < data.size();) {
        const int n = ::send(sock(s), data.data() + at, static_cast<int>(std::min<std::size_t>(data.size() - at, 1 << 16)), 0);
        if (n <= 0) return;
        at += static_cast<std::size_t>(n);
    }
}

// At most `n` bytes read within `most` (a blocking socket, read with a time limit).
std::string read_for(std::uintptr_t s, std::size_t n, milliseconds most) {
    const auto until = Clock::now() + most;
    std::string got;
    std::vector<char> buffer(std::size_t{64} * 1024);
    while (got.size() < n && Clock::now() < until) {
        WSAPOLLFD fd{.fd = sock(s), .events = POLLRDNORM, .revents = 0};
        if (WSAPoll(&fd, 1, 50) <= 0) continue;
        const int r = ::recv(sock(s), buffer.data(), static_cast<int>(std::min(buffer.size(), n - got.size())), 0);
        if (r <= 0) break;
        got.append(buffer.data(), static_cast<std::size_t>(r));
    }
    return got;
}

// Whether `s` reads its end (0, or an error) within `most`, whatever comes before.
bool reads_end(std::uintptr_t s, milliseconds most) {
    const auto until = Clock::now() + most;
    std::vector<char> buffer(std::size_t{64} * 1024);
    while (Clock::now() < until) {
        WSAPOLLFD fd{.fd = sock(s), .events = POLLRDNORM, .revents = 0};
        if (WSAPoll(&fd, 1, 50) <= 0) continue;
        if (::recv(sock(s), buffer.data(), static_cast<int>(buffer.size()), 0) <= 0) return true;
    }
    return false;
}

bool eventually(const std::function<bool()>& done, milliseconds most) {
    for (const auto until = Clock::now() + most; Clock::now() < until;) {
        if (done()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return done();
}

void close_end(std::uintptr_t s) {
    jump::forget(s);
    ssh::close_tracked_socket(s);
}

std::string random_bytes(std::size_t n) {
    std::mt19937_64 rng(n);
    std::string out(n, '\0');
    for (auto& c : out) c = static_cast<char>(rng() & 0xFF);
    return out;
}

} // namespace

// ---- the pair --------------------------------------------------------------------------------------

TEST_CASE("jump: the loopback pair carries bytes both ways, leaves no port open and is cut with every connection") {
    Allow allow;
    int port = 0;
    const auto p = jump::make_pair([&](int listening, int) { port = listening; });
    REQUIRE(port > 0);
    send_all(p.conn_end, "hello");
    CHECK(read_for(p.pump_end, 5, 2s) == "hello");
    send_all(p.pump_end, "world");
    CHECK(read_for(p.conn_end, 5, 2s) == "world");
    // The listener is gone: a connect to its port is refused.
    CHECK_FALSE(test::answers(port));
    // Both ends are tracked: closing grab closes them.
    ssh::close_all_connections();
    const char one = 1;
    CHECK(::send(sock(p.conn_end), &one, 1, 0) < 0);
    CHECK(WSAGetLastError() == WSAENOTSOCK);
    CHECK(::send(sock(p.pump_end), &one, 1, 0) < 0);
    ssh::allow_connections();
    ssh::close_tracked_socket(p.conn_end); // closed already: left alone
    ssh::close_tracked_socket(p.pump_end);
}

TEST_CASE("jump: a stranger who connects to the pair's port first is dropped and the pair made again") {
    auto stranger = ~SOCKET{0}; // INVALID_SOCKET
    int tries = 0;
    const auto p = jump::make_pair([&](int port, int attempt) {
        tries = attempt;
        if (attempt != 1) return;
        stranger = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        at.sin_port = htons(static_cast<u_short>(port));
        REQUIRE(::connect(stranger, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0);
    });
    CHECK(tries == 2);
    send_all(p.conn_end, "ours");
    CHECK(read_for(p.pump_end, 4, 2s) == "ours");
    // The stranger's connection was closed, never handed on.
    const DWORD wait = 2000;
    ::setsockopt(stranger, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&wait), sizeof wait);
    char c = 0;
    const int n = ::recv(stranger, &c, 1, 0);
    CHECK((n == 0 || (n < 0 && WSAGetLastError() != WSAETIMEDOUT)));
    closesocket(stranger);
    ssh::close_tracked_socket(p.conn_end);
    ssh::close_tracked_socket(p.pump_end);
}

// ---- the channel open and the texts ----------------------------------------------------------------

TEST_CASE("jump: the channel open asks for the server as written, from 127.0.0.1 port 65535") {
    const std::string m = jump::open_message("10.0.0.5", 22);
    const std::string want = std::string("\0\0\0\x08" "10.0.0.5" "\0\0\0\x16" "\0\0\0\x09" "127.0.0.1" "\0\0\xff\xff", 33);
    CHECK(m == want);
    CHECK(jump::open_message("example.org", 2222).substr(0, 15) == std::string("\0\0\0\x0b" "example.org", 15));
}

TEST_CASE("jump: a channel refused, a login failing and a lost login are said in grab's words, with their kinds") {
    const auto j = fake_jump();
    const auto said = [&](std::string_view refusal) { return jump::open_refused(j, "10.0.0.5", 22, refusal); };
    const auto prohibited = said("Channel open failure (administratively prohibited)");
    CHECK(prohibited.kind == budget::Failure::fatal);
    CHECK(std::string(prohibited.what()) ==
          "Main doesn't let grab connect onward to 10.0.0.5:22 (forwarding is off for this login there: "
          "AllowTcpForwarding, PermitOpen or the key's restrictions; SFTP-only servers can't be jump hosts)");
    const auto failed = said("Channel open failure (connect failed)");
    CHECK(failed.kind == budget::Failure::other);
    CHECK(std::string(failed.what()) ==
          "Main couldn't reach 10.0.0.5:22 (is the server up, and is that its address as Main sees it?)");
    const auto unknown = said("Channel open failure (unknown channel type)");
    CHECK(unknown.kind == budget::Failure::fatal);
    CHECK(std::string(unknown.what()) ==
          "Main can't be a jump host: it doesn't forward connections (SFTP-only servers can't)");
    const auto full = said("Channel open failure (resource shortage)");
    CHECK(full.kind == budget::Failure::refused);
    CHECK(full.proxied == budget::Failure::other);
    CHECK(std::string(full.what()) == "Main has no room for another forwarded connection right now");
    CHECK(said("Channel open failure").kind == budget::Failure::other);
    const auto unanswered = said(jump::open_not_answered);
    CHECK(unanswered.kind == budget::Failure::other);
    CHECK(std::string(unanswered.what()) == "Main didn't answer grab's request to connect onward to 10.0.0.5:22");
    CHECK(std::string(jump::open_refused(j, "::1", 22, "x").what()).find("[::1]:22") != std::string::npos);

    const auto login = [&](ssh::Error e) { return jump::login_failed(j, e); };
    const auto untrusted = login(ssh::Error(budget::Failure::fatal, "jump.invalid's host key isn't trusted yet",
                                            std::nullopt, ssh::LoginStep::host_key));
    CHECK(untrusted.kind == budget::Failure::fatal);
    CHECK(std::string(untrusted.what()) == "the jump host Main's host key isn't trusted yet: trust Main first (Trust "
                                           "on Main's card, or grab server trust Main)");
    const auto changed = login(ssh::Error(budget::Failure::fatal, "jump.invalid's host key has changed: x",
                                          std::nullopt, ssh::LoginStep::host_key));
    CHECK(std::string(changed.what()).starts_with("the jump host Main's host key has changed"));
    const auto refused = login(ssh::Error(budget::Failure::fatal,
                                          "jump.invalid refused the login: it accepted none of ssh-agent's keys",
                                          std::nullopt, ssh::LoginStep::login));
    CHECK(refused.kind == budget::Failure::fatal);
    CHECK(std::string(refused.what()) == "the jump host Main refused the login (u): it accepted none of ssh-agent's keys");
    // Turned away before the login: never a cap of the server behind it.
    const auto away = login(ssh::Error(budget::Failure::refused, "SSH handshake with jump.invalid failed: x"));
    CHECK(away.kind == budget::Failure::other);
    CHECK_FALSE(away.proxied.has_value());
    CHECK(std::string(away.what()) ==
          "the jump host Main closed the connection before the login (too many connections to Main?)");
    const auto unreachable = login(ssh::Error(budget::Failure::other, "can't reach jump.invalid:22: no answer"));
    CHECK(std::string(unreachable.what()) == "the jump host Main: can't reach jump.invalid:22: no answer");
    CHECK(std::string(login(ssh::closing_error()).what()) == ssh::closing_text);
    CHECK(jump::lost_text(j) == "the connection to the jump host Main was lost");
}

// ---- the pump ----------------------------------------------------------------------------------

TEST_CASE("jump: bytes go both ways through the pump, and each side's end reaches the other") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->echo = true;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto c = jump::tunnel(j, "server.invalid", 22, 5s);
    const std::string data = random_bytes(std::size_t{3} << 20);
    std::jthread writer([&] { send_all(c, data); });
    const std::string back = read_for(c, data.size(), 20s);
    writer.join();
    CHECK(back.size() == data.size());
    CHECK(back == data);
    const auto ch = host->channel_to(22).value_or(test::FakeJumpHost::Channel{});
    CHECK(ch.host == "server.invalid");
    CHECK(ch.written == data);
    host->with([](test::FakeJumpHost& h) { CHECK(h.bad_windows == 0); });

    // The server ends its side: the Connection reads its end, as from a direct server.
    host->with([](test::FakeJumpHost& h) { h.channels.begin()->second.eof = true; });
    host->poke();
    CHECK(reads_end(c, 2s));
    CHECK(eventually([&] { return host->channel_to(22).value_or(test::FakeJumpHost::Channel{}).freed; }, 2s));
    CHECK(jump::ended(c) == jump::Ended::closed);
    close_end(c);

    // The other way: the Connection closes, and the channel gets its last bytes, the EOF, a close.
    const auto c2 = jump::tunnel(j, "server.invalid", 2222, 5s);
    send_all(c2, "last words");
    close_end(c2);
    CHECK(eventually([&] { return host->channel_to(2222).value_or(test::FakeJumpHost::Channel{}).freed; }, 2s));
    const auto ch2 = host->channel_to(2222).value_or(test::FakeJumpHost::Channel{});
    CHECK(ch2.written == "last words");
    CHECK(ch2.eof_got);
    host->with([](test::FakeJumpHost& h) {
        CHECK(h.logins == 1); // both on the one login
        CHECK(h.zero_writes == 0);
        CHECK(h.threads.size() == 1); // every call from the pump's thread
        CHECK_FALSE(h.threads.contains(std::this_thread::get_id()));
    });
}

TEST_CASE("jump: a stalled reader holds only its window while another tunnel keeps its speed") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->source = ~std::uint64_t{0};
    host->window = std::size_t{256} * 1024;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto stalled = jump::tunnel(j, "server.invalid", 1, 5s);
    const auto moving = jump::tunnel(j, "server.invalid", 2, 5s);
    std::uint64_t got = 0;
    const auto started = Clock::now();
    std::vector<char> buffer(1 << 20);
    std::uint64_t stalled_at_1s = 0;
    while (Clock::now() - started < 2s) {
        WSAPOLLFD fd{.fd = sock(moving), .events = POLLRDNORM, .revents = 0};
        if (WSAPoll(&fd, 1, 50) <= 0) continue;
        const int n = ::recv(sock(moving), buffer.data(), static_cast<int>(buffer.size()), 0);
        if (n <= 0) break;
        got += static_cast<std::uint64_t>(n);
        if (stalled_at_1s == 0 && Clock::now() - started >= 1s) stalled_at_1s = host->channel_to(1).value_or(test::FakeJumpHost::Channel{}).read_out;
    }
    const std::uint64_t stalled_out = host->channel_to(1).value_or(test::FakeJumpHost::Channel{}).read_out;
    MESSAGE("the moving tunnel got ", got >> 20, " MiB in 2 s; the stalled one's channel gave ", stalled_out >> 10,
            " KiB to the pump");
    CHECK(got > (std::uint64_t{64} << 20));
    // The stalled one took what its buffers hold (its tunnel's and the sockets'), then no more.
    CHECK(stalled_out < (std::uint64_t{32} << 20));
    CHECK(stalled_out - stalled_at_1s < (std::uint64_t{1} << 20));
    close_end(stalled);
    close_end(moving);
}

TEST_CASE("jump: bytes for one channel that come while the pump reads another are delivered at once") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto first = jump::tunnel(j, "server.invalid", 1, 5s);  // gets bytes while the second is read
    const auto second = jump::tunnel(j, "server.invalid", 2, 5s);
    host->with([](test::FakeJumpHost& h) {
        for (auto& [id, ch] : h.channels) {
            if (ch.port == 1) h.interleave_to = id;
            if (ch.port == 2) ch.inbox = "for the second";
        }
    });
    host->poke();
    CHECK(read_for(second, 14, 2s) == "for the second");
    // Nothing pokes for the first: it came in during the second's read, as libssh2 takes in every
    // channel's packets from one read of the socket.
    const auto asked = Clock::now();
    CHECK(read_for(first, 11, 2s) == "interleaved");
    CHECK(Clock::now() - asked < 200ms);
    close_end(first);
    close_end(second);
}

TEST_CASE("jump: a write caught half-sent is made again first, with no other send meanwhile and no busy loop") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->half_send_every = 8;
    host->hold_for = 150ms;
    host->source = ~std::uint64_t{0};
    host->window = std::size_t{64} * 1024;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto up = jump::tunnel(j, "server.invalid", 1, 5s);
    const auto down = jump::tunnel(j, "server.invalid", 2, 5s);
    const std::string data = random_bytes(std::size_t{1} << 20);
    std::jthread writer([&] { send_all(up, data); });
    std::atomic<std::uint64_t> downloaded{0};
    std::atomic<bool> reading{true};
    std::jthread reader([&] {
        std::vector<char> buffer(1 << 16);
        while (reading) {
            WSAPOLLFD fd{.fd = sock(down), .events = POLLRDNORM, .revents = 0};
            if (WSAPoll(&fd, 1, 50) <= 0) continue;
            const int n = ::recv(sock(down), buffer.data(), static_cast<int>(buffer.size()), 0);
            if (n <= 0) return;
            downloaded += static_cast<std::uint64_t>(n);
        }
    });
    const bool all = eventually(
        [&] { return host->channel_to(1).value_or(test::FakeJumpHost::Channel{}).written.size() == data.size(); }, 20s);
    writer.join();
    reading = false;
    reader.join();
    CHECK(all);
    CHECK(host->channel_to(1).value_or(test::FakeJumpHost::Channel{}).written == data);
    host->with([&](test::FakeJumpHost& h) {
        MESSAGE(h.holds, " writes caught half-sent, ", h.calls_while_holding, " calls while one waited, the longest ",
                h.longest_hold.count(), " ms; ", downloaded.load() >> 20, " MiB downloaded beside it");
        CHECK(h.holds >= 3);
        CHECK(h.violations == 0);  // nothing else was sent while a half-sent write waited
        CHECK(h.zero_writes == 0);
        CHECK(h.calls_while_holding < 60 * h.holds); // waited for the socket, never spun
        CHECK(h.longest_hold < 1000ms);              // and never stalled over a second
    });
    CHECK(downloaded.load() > (std::uint64_t{1} << 20));
    close_end(up);
    close_end(down);
}

TEST_CASE("jump: a write held half-sent on a channel the server closes meanwhile still goes again, so the others go on") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->half_send_every = 2;
    host->hold_for = 400ms;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto closing = jump::tunnel(j, "server.invalid", 1, 5s);
    const auto other = jump::tunnel(j, "server.invalid", 2, 5s);
    const std::string data = random_bytes(std::size_t{1} << 20);
    std::jthread writer([&] { send_all(closing, data); });
    REQUIRE(eventually([&] {
        int holds = 0;
        host->with([&](test::FakeJumpHost& h) { holds = h.holds; });
        return holds >= 1;
    }, 5s));
    // While the write waits half-sent: the server closes that channel, and bytes come for the other.
    host->with([](test::FakeJumpHost& h) {
        for (auto& [id, ch] : h.channels) {
            if (ch.port == 1) ch.eof = true;
            if (ch.port == 2) ch.inbox = "still here";
        }
    });
    host->poke();
    CHECK(read_for(other, 10, 3s) == "still here");
    CHECK(reads_end(closing, 3s));
    close_end(closing);
    writer = {};
    close_end(other);
    host->with([](test::FakeJumpHost& h) { CHECK(h.violations == 0); });
}

TEST_CASE("jump: more than 64 tunnels go through one pump at once") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->echo = true;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    constexpr int count = 70;
    std::vector<std::uintptr_t> ends;
    for (int i = 0; i < count; ++i) ends.push_back(jump::tunnel(j, "server.invalid", 1000 + i, 5s));
    // Each sends its own bytes at once; each gets them back.
    for (int i = 0; i < count; ++i) send_all(ends[static_cast<std::size_t>(i)], std::format("tunnel {:03}", i));
    int right = 0;
    for (int i = 0; i < count; ++i) right += read_for(ends[static_cast<std::size_t>(i)], 10, 5s) == std::format("tunnel {:03}", i);
    CHECK(right == count);
    CHECK(jump::running() == 1);
    host->with([&](test::FakeJumpHost& h) {
        CHECK(h.logins == 1);
        CHECK(h.opens_done == count);
    });
    for (const auto e : ends) close_end(e);
}

TEST_CASE("jump: a lost jump host ends every tunnel, told apart from a channel the server closed; the next request logs in once") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto closed = jump::tunnel(j, "server.invalid", 1, 5s);
    const auto a = jump::tunnel(j, "server.invalid", 2, 5s);
    const auto b = jump::tunnel(j, "server.invalid", 3, 5s);
    host->with([](test::FakeJumpHost& h) {
        for (auto& [id, ch] : h.channels) {
            if (ch.port == 1) ch.eof = true;
        }
    });
    host->poke();
    CHECK(reads_end(closed, 2s));
    CHECK(jump::ended(closed) != jump::Ended::lost);
    host->with([](test::FakeJumpHost& h) { h.lost = true; });
    host->poke();
    CHECK(reads_end(a, 2s));
    CHECK(reads_end(b, 2s));
    CHECK(jump::ended(a) == jump::Ended::lost);
    CHECK(jump::ended(b) == jump::Ended::lost);
    CHECK(eventually([] { return jump::running() == 0; }, 2s));
    close_end(closed);
    close_end(a);
    close_end(b);
    // Several requests after it: one new login carries them all.
    host->with([](test::FakeJumpHost& h) { h.lost = false; });
    std::vector<std::uintptr_t> again(3, jump::no_socket);
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < again.size(); ++i) {
            threads.emplace_back([&, i] { again[i] = jump::tunnel(j, "server.invalid", 10 + static_cast<int>(i), 5s); });
        }
    }
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 2); });
    // A cut link (the live checks' cut_logins) is a lost login too.
    jump::cut_logins();
    for (const auto e : again) {
        CHECK(reads_end(e, 2s));
        CHECK(jump::ended(e) == jump::Ended::lost);
        close_end(e);
    }
}

TEST_CASE("jump: a tunnel whose channel closed while its Connection keeps its end lets the login linger; it stays closed") {
    auto host = std::make_shared<test::FakeJumpHost>();
    auto opts = fake_options(host);
    opts.keepalive = 200ms;
    opts.dead_after = 800ms;
    opts.linger = 10s;
    JumpOptions o(std::move(opts));
    const auto j = fake_jump();
    const auto c = jump::tunnel(j, "server.invalid", 22, 5s);
    host->with([](test::FakeJumpHost& h) { h.channels.begin()->second.eof = true; });
    host->poke();
    CHECK(reads_end(c, 2s));
    CHECK(eventually([&] { return host->channel_to(22).value_or(test::FakeJumpHost::Channel{}).freed; }, 2s));
    // The Connection keeps its end (a pooled idle connection the server dropped): nothing waits
    // on the jump host, so no keepalive goes (none would be answered now) and silence past
    // dead_after loses nothing.
    int keepalives = 0;
    host->with([&](test::FakeJumpHost& h) {
        h.answer_keepalives = false;
        keepalives = h.keepalives;
    });
    std::this_thread::sleep_for(1500ms);
    CHECK(jump::ended(c) == jump::Ended::closed);
    CHECK(jump::running() == 1);
    host->with([&](test::FakeJumpHost& h) { CHECK(h.keepalives == keepalives); });
    // The login ending later doesn't change why that tunnel ended.
    jump::stop_all();
    CHECK(jump::ended(c) == jump::Ended::closed);
    close_end(c);
}

TEST_CASE("jump: nothing is kept for a tunnel once its Connection closed its end") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto c = jump::tunnel(j, "server.invalid", 22, 5s);
    close_end(c);
    CHECK(eventually([&] { return host->channel_to(22).value_or(test::FakeJumpHost::Channel{}).freed; }, 2s));
    std::this_thread::sleep_for(100ms);
    // The pump recorded the end on the tunnel's own request: a later socket with the same handle
    // starts with nothing said about it.
    CHECK(jump::ended(c) == jump::Ended::open);
}

TEST_CASE("jump: bytes an open or a free left in the session reach their channel at once") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto first = jump::tunnel(j, "server.invalid", 1, 5s);
    // The first's server answers; its bytes came in with what the second's open read for its own
    // answer, and nothing more comes from the jump host to wake the pump.
    host->with([](test::FakeJumpHost& h) {
        for (auto& [id, ch] : h.channels) {
            if (ch.port == 1) ch.buffered = "late reply";
        }
    });
    const auto second = jump::tunnel(j, "server.invalid", 2, 5s);
    const auto asked = Clock::now();
    CHECK(read_for(first, 10, 2s) == "late reply");
    CHECK(Clock::now() - asked < 200ms);
    close_end(first);
    close_end(second);
}

TEST_CASE("jump: a read that answers `again` with bytes there waits for the jump host's traffic, never spins") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto c = jump::tunnel(j, "server.invalid", 22, 5s);
    // libssh2 during a key exchange: the channel's window adjust is held back, so its read answers
    // `again` while its bytes wait there, until the key exchange's answer comes.
    host->with([](test::FakeJumpHost& h) {
        h.reads_wait_until = Clock::now() + 600ms;
        h.channels.begin()->second.inbox = "after the key exchange";
    });
    host->poke();
    std::this_thread::sleep_for(650ms);
    host->poke(); // the key exchange's answer
    CHECK(read_for(c, 22, 2s) == "after the key exchange");
    host->with([](test::FakeJumpHost& h) {
        MESSAGE(h.reads_waited, " reads answered `again` in 600 ms");
        CHECK(h.reads_waited >= 1);
        CHECK(h.reads_waited < 20);
    });
    close_end(c);
}

TEST_CASE("jump: keepalives go only while the jump host is silent; silence past dead_after is a lost login") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->echo = true;
    auto opts = fake_options(host);
    opts.keepalive = 300ms;
    opts.dead_after = 1200ms;
    JumpOptions o(std::move(opts));
    const auto j = fake_jump();
    const auto c = jump::tunnel(j, "server.invalid", 22, 5s);
    // Data flowing: never a keepalive.
    for (const auto until = Clock::now() + 1s; Clock::now() < until;) {
        send_all(c, "ping");
        CHECK(read_for(c, 4, 1s) == "ping");
        std::this_thread::sleep_for(20ms);
    }
    host->with([](test::FakeJumpHost& h) { CHECK(h.keepalives == 0); });
    // Silent, but each keepalive answered: the login stays.
    std::this_thread::sleep_for(1500ms);
    host->with([](test::FakeJumpHost& h) {
        CHECK(h.keepalives >= 2);
        h.answer_keepalives = false;
    });
    CHECK(jump::ended(c) == jump::Ended::open);
    // Nothing answers: lost after dead_after.
    CHECK(reads_end(c, 3s));
    CHECK(jump::ended(c) == jump::Ended::lost);
    close_end(c);
}

TEST_CASE("jump: an open whose requester gave up is driven to its end and its channel closed") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->open_after = Clock::now() + 700ms;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    const auto asked = Clock::now();
    try {
        (void)jump::tunnel(j, "10.0.0.5", 22, 200ms);
        FAIL("opened");
    } catch (const ssh::Error& e) {
        CHECK(e.kind == budget::Failure::other);
        CHECK(std::string(e.what()) == "Main didn't reach 10.0.0.5:22 within 200 ms");
    }
    CHECK(Clock::now() - asked < 600ms);
    CHECK(eventually([&] { return host->channel_to(22).value_or(test::FakeJumpHost::Channel{}).freed; }, 3s));
    // A refusal: its text and kind, the login kept for the next.
    host->with([](test::FakeJumpHost& h) { h.refuse = "Channel open failure (connect failed)"; });
    try {
        (void)jump::tunnel(j, "10.0.0.5", 23, 2s);
        FAIL("opened");
    } catch (const ssh::Error& e) {
        CHECK(e.kind == budget::Failure::other);
        CHECK(std::string(e.what()).starts_with("Main couldn't reach 10.0.0.5:23"));
    }
    // An open libssh2 stopped waiting for: only that open failed; the login carries the next.
    host->with([](test::FakeJumpHost& h) { h.refuse = std::string(jump::open_not_answered); });
    try {
        (void)jump::tunnel(j, "192.0.2.1", 22, 2s);
        FAIL("opened");
    } catch (const ssh::Error& e) {
        CHECK(e.kind == budget::Failure::other);
        CHECK(std::string(e.what()) == "Main didn't answer grab's request to connect onward to 192.0.2.1:22");
    }
    host->with([](test::FakeJumpHost& h) { h.refuse.clear(); });
    close_end(jump::tunnel(j, "10.0.0.5", 24, 2s));
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 1); });
}

TEST_CASE("jump: an address with a zone, a bad port or a control character is refused before anything is made") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    for (const auto& [host_name, port] : std::vector<std::pair<std::string, int>>{
             {"fe80::1%eth0", 22}, {"", 22}, {"a b", 22}, {"server", 0}, {"server", 70000}}) {
        CAPTURE(host_name);
        try {
            (void)jump::tunnel(j, host_name, port, 1s);
            FAIL("asked");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::fatal);
        }
    }
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 0); });
}

// ---- the registry ------------------------------------------------------------------------------

TEST_CASE("jump: requests during the login wait for that one login; a refused login is kept until forgotten") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->login_delay = 300ms;
    JumpOptions o(fake_options(host));
    const auto j = fake_jump();
    std::vector<std::uintptr_t> ends(3, jump::no_socket);
    {
        std::vector<std::jthread> threads;
        for (auto& end : ends) threads.emplace_back([&] { end = jump::tunnel(j, "server.invalid", 22, 5s); });
    }
    CHECK(std::ranges::none_of(ends, [](auto e) { return e == jump::no_socket; }));
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 1); });
    for (const auto e : ends) close_end(e);
    jump::stop_all();
    CHECK(jump::running() == 0);
    CHECK(jump::logins() == 0);

    // Refused: every request gets it without logging in again, until a Test, Trust or save.
    host->with([](test::FakeJumpHost& h) {
        h.login_delay = 0ms;
        h.login_errors = {ssh::Error(budget::Failure::fatal, "jump.invalid refused the login: it refused the password",
                                     std::nullopt, ssh::LoginStep::login)};
    });
    for (int i = 0; i < 3; ++i) {
        try {
            (void)jump::tunnel(j, "server.invalid", 22, 5s);
            FAIL("logged in");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::fatal);
            CHECK(std::string(e.what()) == "the jump host Main refused the login (u): it refused the password");
        }
    }
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 2); });
    CHECK(jump::logins() == 1); // the refusal, kept
    jump::forget_failure(j.target);
    const auto ok = jump::tunnel(j, "server.invalid", 22, 5s);
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 3); });
    close_end(ok);

    // Turned away before the login (MaxStartups): tried again with pauses, never kept.
    jump::stop_all();
    host->with([](test::FakeJumpHost& h) {
        h.login_errors = {ssh::Error(budget::Failure::refused, "SSH handshake with jump.invalid failed"),
                          ssh::Error(budget::Failure::refused, "SSH handshake with jump.invalid failed")};
    });
    const auto after = jump::tunnel(j, "server.invalid", 22, 5s);
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 6); });
    close_end(after);
}

TEST_CASE("jump: a jump host is one login per settings: another login, another pump") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    auto j = fake_jump();
    const auto a = jump::tunnel(j, "server.invalid", 22, 5s);
    auto other = j;
    other.target.password = "fake-other";
    const auto b = jump::tunnel(other, "server.invalid", 22, 5s);
    CHECK(jump::logins() == 2);
    CHECK(jump::running() == 2);
    close_end(a);
    close_end(b);
}

TEST_CASE("jump: a login with no tunnel lingers, then ends; stop_all ends one at once") {
    auto host = std::make_shared<test::FakeJumpHost>();
    auto opts = fake_options(host);
    opts.linger = 400ms;
    JumpOptions o(std::move(opts));
    const auto j = fake_jump();
    close_end(jump::tunnel(j, "server.invalid", 22, 5s));
    CHECK(jump::logins() == 1);
    CHECK(eventually([] { return jump::logins() == 0 && jump::running() == 0; }, 2s));
    // A long linger, stopped: at once.
    jump::set_options([&] {
        auto longer = fake_options(host);
        longer.linger = 60s;
        return longer;
    }());
    close_end(jump::tunnel(j, "server.invalid", 22, 5s));
    CHECK(jump::running() == 1);
    const auto stopped = Clock::now();
    jump::stop_all();
    CHECK(Clock::now() - stopped < 1s);
    CHECK(jump::running() == 0);
    CHECK(jump::logins() == 0);
}

// ---- quitting --------------------------------------------------------------------------------------

TEST_CASE("jump: closing grab ends a tunnel within a second at each stage: the login, the channel open, a transfer") {
    Allow allow;
    for (const std::string_view stage : {"login", "open", "transfer"}) {
        CAPTURE(stage);
        ssh::allow_connections();
        auto host = std::make_shared<test::FakeJumpHost>();
        host->login_until_closing = stage == "login";
        host->open_never = stage == "open";
        host->echo = true;
        JumpOptions o(fake_options(host));
        const auto j = fake_jump();
        std::atomic<bool> ended{false};
        std::string said;
        std::uintptr_t got = jump::no_socket;
        std::jthread requester([&] {
            try {
                got = jump::tunnel(j, "server.invalid", 22, 0ms);
                said = "open";
            } catch (const ssh::Error& e) {
                said = e.what();
            }
            ended = true;
        });
        if (stage == "transfer") {
            REQUIRE(eventually([&] { return ended.load(); }, 2s));
            REQUIRE(said == "open");
        } else {
            std::this_thread::sleep_for(300ms);
            REQUIRE_FALSE(ended.load());
        }
        std::jthread flowing;
        if (stage == "transfer") {
            flowing = std::jthread([&](const std::stop_token& stop) {
                const std::string piece(std::size_t{64} * 1024, 'x');
                std::vector<char> buffer(1 << 16);
                while (!stop.stop_requested()) {
                    if (::send(sock(got), piece.data(), static_cast<int>(piece.size()), 0) <= 0) return;
                    if (::recv(sock(got), buffer.data(), static_cast<int>(buffer.size()), 0) <= 0) return;
                }
            });
            std::this_thread::sleep_for(300ms);
        }
        const auto cut = Clock::now();
        ssh::close_all_connections();
        if (stage != "transfer") {
            CHECK(eventually([&] { return ended.load(); }, 1s));
            CHECK(said == ssh::closing_text);
        }
        CHECK(eventually([] { return jump::running() == 0; }, 1s));
        MESSAGE(stage, ": every thread ended ", std::chrono::duration_cast<milliseconds>(Clock::now() - cut).count(),
                " ms after the cut");
        flowing = {};
        requester = {};
        if (got != jump::no_socket) close_end(got);
        host->with([](test::FakeJumpHost& h) { CHECK(h.threads.size() <= 1); });
    }
}

// ---- grab's own connections through a jump host ------------------------------------------------

TEST_CASE("jump: the server's pin is checked before anything is dialled, the jump host's login included") {
    auto host = std::make_shared<test::FakeJumpHost>();
    JumpOptions o(fake_options(host));
    ssh::Target t;
    t.host = "10.0.0.5";
    t.port = 22;
    t.user = "u";
    t.agent = true;
    t.known_hosts = std::filesystem::temp_directory_path() / "grab-test-jump-no-known_hosts";
    t.jump = ssh::JumpRef(fake_jump());
    try {
        ssh::Connection c(t);
        FAIL("connected");
    } catch (const ssh::Error& e) {
        CHECK(e.kind == budget::Failure::fatal);
        CHECK(std::string(e.what()) == "10.0.0.5's host key isn't trusted yet");
        CHECK(e.step == ssh::LoginStep::host_key);
    }
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 0); });
    CHECK(jump::logins() == 0);
    // Directly too: a name nothing can look up isn't looked up.
    ssh::Target direct = t;
    direct.jump = {};
    direct.host = "nothing.invalid";
    try {
        ssh::Connection c(direct);
        FAIL("connected");
    } catch (const ssh::Error& e) {
        CHECK(std::string(e.what()) == "nothing.invalid's host key isn't trusted yet");
    }
}

TEST_CASE("jump: a Target's jump host is held by pointer and compared by value; routes are said") {
    ssh::Target a;
    a.host = "10.0.0.5";
    a.user = "giorgi";
    ssh::Target b = a;
    CHECK(a == b);
    CHECK_FALSE(ssh::routed(a));
    CHECK(ssh::route_said(a) == "directly");
    ssh::Target jt;
    jt.host = "65.21.224.123";
    jt.port = 39909;
    jt.user = "dragon";
    a.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jt});
    CHECK_FALSE(a == b);
    b.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jt}); // another pointer, the same value
    CHECK(a == b);
    jt.port = 22;
    b.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jt});
    CHECK_FALSE(a == b);
    CHECK(ssh::routed(a));
    CHECK(ssh::route_said(a) == "through the jump host Main (dragon@65.21.224.123:39909)");
    CHECK(engine::route_text(a) == ", through the jump host Main (dragon@65.21.224.123:39909)");
    // A proxy and a jump host together, or a bind beside a jump host: refused, never one ignored.
    for (const bool with_proxy : {true, false}) {
        ssh::Target both = a;
        if (with_proxy) both.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 1080, .user = {}, .password = {}};
        else both.bind = "127.0.0.1";
        both.known_hosts = std::filesystem::temp_directory_path() / "grab-test-jump-both-known_hosts";
        REQUIRE(util::write_file_atomic(both.known_hosts, "10.0.0.5 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq\n"));
        try {
            ssh::Connection c(both);
            FAIL("connected");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::fatal);
            CHECK(std::string(e.what()).find(with_proxy ? "both a proxy and a jump host" : "set bind on Main instead") !=
                  std::string::npos);
        }
        std::filesystem::remove(both.known_hosts);
    }
    CHECK(jump::logins() == 0);
}

TEST_CASE("jump: through the pump, the closed-before-the-banner rule names the jump host, and a lost login is said as lost") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->relay_to_localhost();
    JumpOptions o(fake_options(host));
    const auto known_hosts = std::filesystem::temp_directory_path() / "grab-test-jump-banner-known_hosts";
    const auto target_on = [&](int port) {
        ssh::Target t;
        t.host = "127.0.0.1";
        t.port = port;
        t.user = "u";
        t.agent = true;
        t.known_hosts = known_hosts;
        t.connect_timeout = 5s;
        t.timeout = 10s;
        t.jump = ssh::JumpRef(fake_jump());
        REQUIRE(util::write_file_atomic(known_hosts, std::format("[127.0.0.1]:{} ssh-ed25519 "
                                                                 "AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq\n",
                                                                 port)));
        return t;
    };
    {
        // OpenSSH confirms the channel once it reached the server; the server hangs up at once.
        test::OneShotServer dropping("", test::Shot::hang_up);
        const auto t = target_on(dropping.port);
        try {
            ssh::Connection c(t);
            FAIL("connected");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::refused);
            CHECK(e.proxied == budget::Failure::other);
            CHECK(std::string(e.what()) ==
                  std::format("Main connected onward, then the connection closed before 127.0.0.1 said anything: "
                              "is the server up on port {}?",
                              dropping.port));
        }
    }
    {
        // The jump host's login goes in the middle of the server's handshake.
        test::OneShotServer silent("", test::Shot::silent);
        const auto t = target_on(silent.port);
        std::jthread cutter([&] {
            std::this_thread::sleep_for(500ms);
            host->with([](test::FakeJumpHost& h) { h.lost = true; });
            host->poke();
        });
        try {
            ssh::Connection c(t);
            FAIL("connected");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::other);
            CHECK(std::string(e.what()) == "the connection to the jump host Main was lost");
        }
    }
    std::filesystem::remove(known_hosts);
}

namespace {

// `rclone serve sftp` on 127.0.0.1 with a throwaway host key and one user key, pinned as Trust
// would pin it.
struct ServeSftp {
    std::filesystem::path dir;
    std::filesystem::path known_hosts;
    std::string host_key; // its blob in base64
    int port = 0;
    std::optional<test::RcloneServe> server;

    explicit ServeSftp(const std::string& name) {
        const auto rclone = test::test_rclone();
        const auto keygen = test::ssh_keygen();
        if (!rclone || !keygen) return;
        dir = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "served");
        REQUIRE(util::write_file_atomic(dir / "served" / "hello.txt", "hello through the jump host\n"));
        test::make_key(*keygen, dir / "host", {"-t", "ed25519"}, "");
        test::make_key(*keygen, dir / "user", {"-t", "ed25519"}, "");
        REQUIRE(util::write_file_atomic(dir / "authorized_keys", util::read_file(dir / "user.pub").value_or("")));
        port = test::free_port();
        REQUIRE(port > 0);
        server.emplace(*rclone,
                       std::vector<std::string>{"serve", "sftp", util::path_to_utf8(dir / "served"), "--addr",
                                                std::format("127.0.0.1:{}", port), "--key", util::path_to_utf8(dir / "host"),
                                                "--authorized-keys", util::path_to_utf8(dir / "authorized_keys"),
                                                "--config", "NUL"},
                       dir);
        REQUIRE(server->started());
        for (int i = 0; i < 150 && !test::answers(port); ++i) std::this_thread::sleep_for(100ms);
        REQUIRE_MESSAGE(test::answers(port), util::read_file(dir / "serve.log").value_or(""));
        const auto pub = util::split(util::trim(util::read_file(dir / "host.pub").value_or("")), ' ');
        REQUIRE(pub.size() >= 2);
        host_key = pub[1];
        known_hosts = dir / "known_hosts";
        REQUIRE(util::write_file_atomic(known_hosts, std::format("[127.0.0.1]:{} {} {}\n", port, pub[0], pub[1])));
    }
    ~ServeSftp() {
        try {
            server.reset(); // before the folder: it holds its log open
            std::error_code ec;
            if (!dir.empty()) std::filesystem::remove_all(dir, ec);
        } catch (...) {
            std::fputs("rclone serve sftp's folder wasn't removed\n", stderr);
        }
    }
    ServeSftp(const ServeSftp&) = delete;
    ServeSftp& operator=(const ServeSftp&) = delete;
    [[nodiscard]] bool here() const { return server.has_value(); }
    [[nodiscard]] ssh::Target target() const {
        ssh::Target t;
        t.host = "127.0.0.1";
        t.port = port;
        t.user = "tester";
        t.key_file = dir / "user";
        t.known_hosts = known_hosts;
        t.connect_timeout = 10s;
        t.timeout = 10s;
        return t;
    }
};

} // namespace

TEST_CASE("jump: Trust's scan, a key login, SFTP and a read through the pump, to rclone serve sftp behind the jump host") {
    ServeSftp sftp_server("grab-test-jump-behind");
    if (!sftp_server.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto host = std::make_shared<test::FakeJumpHost>();
    host->relay_to_localhost();
    JumpOptions o(fake_options(host));
    auto t = sftp_server.target();
    t.jump = ssh::JumpRef(fake_jump());
    // Trust's scan: each handshake a channel of the one login.
    const ssh::Reach reach{.bind = "", .bind_from = "--bind", .connect_timeout = std::nullopt, .proxy = {}, .jump = t.jump};
    const auto keys = ssh::scan_host_keys(t.host, t.port, 10s, {}, reach);
    REQUIRE_MESSAGE(keys, keys.error_or(""));
    REQUIRE(keys->size() == 1);
    CHECK(keys->front().key == sftp_server.host_key);
    host->with([](test::FakeJumpHost& h) {
        CHECK(h.logins == 1);
        CHECK(h.opens_done == 2); // the key, then a handshake that can't agree on another type
    });
    // A login, a listing and the file's bytes.
    try {
        const auto session = ssh::open_session(t, "Behind");
        const auto listed = sftp::list(session->sftp(), ".");
        REQUIRE_MESSAGE(listed, sftp::describe(listed.error()));
        CHECK(listed->size() == 1);
        auto& s = session->sftp();
        const auto h = sftp::open_file(s, "hello.txt");
        REQUIRE(h);
        std::string got;
        const auto r = sftp::read_range(s, *h, 0, 28, [&](std::uint64_t, std::string_view bytes) { got.append(bytes); });
        CHECK(r);
        if (auto closed = sftp::close_file(s, *h); !closed) {
            // a handle that fails to close doesn't spoil what was read
        }
        CHECK(got == "hello through the jump host\n");
    } catch (const ssh::Error& e) {
        FAIL(e.what());
    }
    host->with([](test::FakeJumpHost& h) {
        CHECK(h.logins == 1);
        CHECK(h.opens_done == 3);
        CHECK(h.zero_writes == 0);
    });
}

TEST_CASE("jump: real libssh2 against rclone serve sftp as the jump host: a key login, then its refusal of the channel") {
    ServeSftp bastion("grab-test-jump-bastion");
    if (!bastion.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto opts = jump::options();
    opts.log_in = nullptr; // grab's own client
    opts.linger = 30s;
    JumpOptions o(std::move(opts));
    const ssh::Jump j{.name = "Fake", .target = bastion.target()};
    const auto asked = Clock::now();
    std::string what;
    auto kind = budget::Failure::other;
    try {
        close_end(jump::tunnel(j, "127.0.0.1", 9, 10s));
        what = "opened";
    } catch (const ssh::Error& e) {
        what = e.what();
        kind = e.kind;
    }
    MESSAGE("rclone serve sftp as a jump host: ", what, " (",
            std::chrono::duration_cast<milliseconds>(Clock::now() - asked).count(), " ms)");
    CHECK(kind == budget::Failure::fatal);
    CHECK(what == "Fake can't be a jump host: it doesn't forward connections (SFTP-only servers can't)");
    // The login itself worked and lingers for the next request; stop_all ends it at once.
    CHECK(jump::logins() == 1);
    CHECK(jump::running() == 1);
    const auto stopped = Clock::now();
    jump::stop_all();
    CHECK(Clock::now() - stopped < 2s);
    CHECK(jump::running() == 0);

    // A jump host whose key isn't pinned: refused before anything is dialled, the refusal kept.
    auto untrusted = j;
    untrusted.target.known_hosts = bastion.dir / "empty_known_hosts";
    for (int i = 0; i < 2; ++i) {
        try {
            close_end(jump::tunnel(untrusted, "127.0.0.1", 9, 10s));
            FAIL("opened");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::fatal);
            CHECK(std::string(e.what()) == "the jump host Fake's host key isn't trusted yet: trust Fake first (Trust on "
                                           "Fake's card, or grab server trust Fake)");
        }
    }
    CHECK(jump::logins() == 1);
    jump::forget_failures();
    CHECK(jump::logins() == 0);
}
#endif
