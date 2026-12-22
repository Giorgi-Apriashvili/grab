#pragma once

// A jump host in memory, for the pump's tests (test_jump.cpp, JUMPHOSTS.md chunk 0): jump::Session's
// calls on channels whose server side the test plays (an echo, a source of bytes, or a relay to a
// real socket on 127.0.0.1, such as `rclone serve sftp`), libssh2's one-send-at-a-time trap on
// demand, and counters of every call. Its "socket" is a loopback pair: the test (or the relay's
// thread) pokes one end, the pump waits on the other.

#ifdef _WIN32
#include "jump.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"

#include <winsock2.h> // IWYU pragma: keep (the socket API)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace grab::test {

class FakeJumpHost : public std::enable_shared_from_this<FakeJumpHost> {
public:
    using Clock = std::chrono::steady_clock;
    struct Channel {
        std::string host;
        int port = 0;
        std::string inbox;   // the server's bytes, for the pump
        std::string written; // the pump's bytes, for the server
        bool eof = false;    // the server's EOF, after inbox
        bool eof_got = false;
        bool freed = false;
        std::uint64_t source = 0;   // bytes the server still sends, as `window` allows
        std::uint64_t read_out = 0; // bytes the pump read
        std::uintptr_t relay = jump::no_socket;
        // Bytes the session took off the socket but hasn't sorted into packets yet (libssh2's input
        // buffer after an open or a free read its own answer): read_in moves them to inbox.
        std::string buffered;
        // lose_after_newkeys: the client's bytes until its NEWKEYS, whether that came, and the
        // client's writes since.
        std::string handshake;
        bool keyed = false;
        int after_keys = 0;
    };

    FakeJumpHost() {
        link_ = jump::make_pair();
        u_long on = 1;
        ioctlsocket(static_cast<SOCKET>(link_.pump_end), FIONBIO, &on);
        ioctlsocket(static_cast<SOCKET>(link_.conn_end), FIONBIO, &on);
    }
    ~FakeJumpHost() {
        relaying_ = false;
        if (relay_thread_.joinable()) relay_thread_.join();
        for (auto& [id, c] : channels) {
            if (c.relay != jump::no_socket) ssh::close_tracked_socket(c.relay);
        }
        ssh::close_tracked_socket(link_.conn_end);
        ssh::close_tracked_socket(link_.pump_end);
    }
    FakeJumpHost(const FakeJumpHost&) = delete;
    FakeJumpHost& operator=(const FakeJumpHost&) = delete;

    // The way to log in to it, for jump::Options::log_in.
    std::function<std::unique_ptr<jump::Session>(const ssh::Jump&)> log_in();

    // Makes the pump's end readable: something came from the jump host.
    void poke() {
        const char one = 1;
        ::send(static_cast<SOCKET>(link_.conn_end), &one, 1, 0);
    }
    // The channel opened to host:port the n-th time (0 first), when there is one.
    std::optional<Channel> channel_to(int port, std::size_t nth = 0) {
        std::scoped_lock lock(mutex);
        std::size_t seen = 0;
        for (const auto& [id, c] : channels) {
            if (c.port == port && seen++ == nth) return c;
        }
        return std::nullopt;
    }
    template <class F> void with(F&& f) {
        std::scoped_lock lock(mutex);
        f(*this);
    }
    // Relays the channels of new opens to 127.0.0.1:<their port>, a real socket each.
    void relay_to_localhost() {
        relaying_ = true;
        relay_thread_ = std::thread([this] { relay_loop(); });
    }

    std::mutex mutex;
    std::map<jump::ChannelId, Channel> channels;
    // How it behaves (under mutex).
    bool echo = false;                  // a new channel sends back what it gets
    std::uint64_t source = 0;           // a new channel sends this many bytes
    std::size_t window = std::size_t{64} * 1024; // a source's bytes unread at most
    std::chrono::milliseconds login_delay{0};
    bool login_until_closing = false;   // a login that only ends when grab closes
    std::vector<ssh::Error> login_errors; // the next logins throw these, in turn
    std::optional<ssh::Disconnect> ended; // the words it ended its connection with, beside `lost`
    std::string refuse;                 // the opens' answer: "Channel open failure (...)"
    Clock::time_point open_after{};     // the opens answer `again` until then
    bool open_never = false;            // the opens never answer
    int open_never_port = 0;            // the opens to this port never answer (a filtered address)
    // The login is lost with a channel's client's n-th write after its NEWKEYS (a relayed SSH
    // session; 0: never). libssh2 waits for each answer: the 1st is the handshake's own request
    // for the login service, the 2nd the server's login's first request.
    int lose_after_newkeys = 0;
    jump::ChannelId interleave_to = 0;  // a read of another channel brings this one bytes too
    int half_send_every = 0;            // every n-th write is caught half-sent (libssh2's trap)
    std::chrono::milliseconds hold_for{100};
    bool lost = false;
    bool answer_keepalives = true;
    // Reads answer `again` until then, bytes there or not (libssh2: a window adjust held back by a
    // key exchange).
    Clock::time_point reads_wait_until{};
    // What happened (under mutex).
    int reads_waited = 0; // reads that answered `again` (reads_wait_until)
    int logins = 0;
    int logging_in = 0;      // logins under way now
    int most_logging_in = 0; // the most under way at once
    int opens_done = 0;
    std::vector<std::pair<std::string, int>> asked; // each open answered (done or refused): host, port
    int bad_windows = 0; // opens that didn't offer jump::window
    int keepalives = 0;
    int zero_writes = 0;
    int violations = 0;          // calls that send while a half-sent write waits (other than it)
    int holds = 0;
    int calls_while_holding = 0;
    std::chrono::milliseconds longest_hold{0};
    std::uint64_t received = 0;
    std::set<std::thread::id> threads;

private:
    friend class FakeJumpSession;
    void relay_loop();

    jump::Pair link_;
    std::atomic<bool> relaying_{false};
    std::thread relay_thread_;
};

class FakeJumpSession final : public jump::Session {
public:
    using Clock = std::chrono::steady_clock;
    explicit FakeJumpSession(std::shared_ptr<FakeJumpHost> host) : host_(std::move(host)) {}

    [[nodiscard]] std::uintptr_t socket() const override { return host_->link_.pump_end; }
    [[nodiscard]] std::uint64_t received() const override {
        std::scoped_lock lock(host_->mutex);
        return host_->received;
    }
    [[nodiscard]] bool lost() const override {
        std::scoped_lock lock(host_->mutex);
        return host_->lost;
    }
    [[nodiscard]] std::optional<ssh::Disconnect> ended() const override {
        std::scoped_lock lock(host_->mutex);
        return host_->ended;
    }
    [[nodiscard]] bool wants_write() const override { return false; }
    [[nodiscard]] bool backlogged() const override { return false; }
    jump::Io flush() override { return jump::Io::done; }
    [[nodiscard]] bool holding() const override {
        std::scoped_lock lock(host_->mutex);
        return hold_.has_value();
    }

    jump::Io read_in() override {
        std::array<char, 256> drained{};
        int n = 0;
        while ((n = ::recv(static_cast<SOCKET>(host_->link_.pump_end), drained.data(), static_cast<int>(drained.size()), 0)) > 0) {
        }
        // The link cut (jump::cut_logins shuts it down): the jump host is gone.
        const bool cut = n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK);
        std::scoped_lock lock(host_->mutex);
        if (cut) host_->lost = true;
        if (!called()) return jump::Io::again;
        for (auto& [id, c] : host_->channels) {
            c.inbox += c.buffered;
            c.buffered.clear();
        }
        return host_->lost ? jump::Io::failed : jump::Io::done;
    }
    jump::Opened open(std::span<const char> message, std::uint32_t window) override {
        std::scoped_lock lock(host_->mutex);
        if (!called()) return jump::Opened{.io = jump::Io::again, .channel = 0, .refusal = {}};
        if (host_->lost) return jump::Opened{.io = jump::Io::failed, .channel = 0, .refusal = {}};
        if (window != jump::window) ++host_->bad_windows;
        // The message as RFC 4254 7.2 has it: host, port, originator, its port.
        const std::string_view m(message.data(), message.size());
        const auto u32 = [&](std::size_t at) {
            std::uint32_t v = 0;
            for (std::size_t i = 0; i < 4; ++i) v = (v << 8) | static_cast<unsigned char>(m[at + i]);
            return v;
        };
        FakeJumpHost::Channel c;
        const std::uint32_t host_len = u32(0);
        c.host = std::string(m.substr(4, host_len));
        c.port = static_cast<int>(u32(4 + host_len));
        if (host_->open_never || Clock::now() < host_->open_after ||
            (host_->open_never_port != 0 && c.port == host_->open_never_port)) {
            return jump::Opened{.io = jump::Io::again, .channel = 0, .refusal = {}};
        }
        host_->asked.emplace_back(c.host, c.port);
        if (!host_->refuse.empty()) return jump::Opened{.io = jump::Io::failed, .channel = 0, .refusal = host_->refuse};
        c.source = host_->source;
        if (host_->relaying_) {
            c.relay = connect_relay(c.port);
            if (c.relay == jump::no_socket) {
                return jump::Opened{.io = jump::Io::failed, .channel = 0, .refusal = "Channel open failure (connect failed)"};
            }
        }
        const jump::ChannelId id = next_++;
        host_->channels[id] = std::move(c);
        ++host_->opens_done;
        refill(host_->channels[id]);
        return jump::Opened{.io = jump::Io::done, .channel = id, .refusal = {}};
    }
    jump::Io write(jump::ChannelId channel, std::span<const char> bytes, std::size_t& taken) override {
        taken = 0;
        std::unique_lock lock(host_->mutex);
        host_->threads.insert(std::this_thread::get_id());
        if (bytes.empty()) ++host_->zero_writes;
        const Call me{.channel = channel, .data = bytes.data(), .size = bytes.size()};
        if (hold_) {
            ++host_->calls_while_holding;
            if (!(hold_->call == me)) {
                ++host_->violations;
                return jump::Io::again;
            }
            if (Clock::now() < hold_->until) return jump::Io::again;
            host_->longest_hold = std::max(host_->longest_hold, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                    Clock::now() - hold_->since));
            hold_.reset();
        } else if (host_->half_send_every > 0 && ++writes_ % host_->half_send_every == 0) {
            hold_ = Hold{.call = me, .since = Clock::now(), .until = Clock::now() + host_->hold_for};
            ++host_->holds;
            ++host_->calls_while_holding;
            return jump::Io::again;
        }
        if (host_->lost) return jump::Io::failed;
        auto& c = host_->channels.at(channel);
        const std::string_view data(bytes.data(), bytes.size());
        taken = bytes.size();
        if (host_->lose_after_newkeys > 0 && lose_now(c, data, host_->lose_after_newkeys)) {
            // Lost with that write: nothing of it goes on.
            host_->lost = true;
            const char one = 1;
            ::send(static_cast<SOCKET>(host_->link_.conn_end), &one, 1, 0);
            return jump::Io::done;
        }
        if (c.relay != jump::no_socket) {
            lock.unlock();
            for (std::size_t at = 0; at < data.size();) {
                const int n = ::send(static_cast<SOCKET>(c.relay), data.data() + at, static_cast<int>(data.size() - at), 0);
                if (n <= 0) break;
                at += static_cast<std::size_t>(n);
            }
            return jump::Io::done;
        }
        c.written.append(data);
        if (host_->echo) {
            c.inbox.append(data);
            const char one = 1;
            ::send(static_cast<SOCKET>(host_->link_.conn_end), &one, 1, 0);
        }
        return jump::Io::done;
    }
    jump::Io read(jump::ChannelId channel, std::span<char> into, std::size_t& got) override {
        got = 0;
        std::scoped_lock lock(host_->mutex);
        if (!called()) return jump::Io::again;
        if (host_->lost) return jump::Io::failed;
        if (Clock::now() < host_->reads_wait_until) {
            ++host_->reads_waited;
            return jump::Io::again;
        }
        auto& c = host_->channels.at(channel);
        got = std::min(into.size(), c.inbox.size());
        std::memcpy(into.data(), c.inbox.data(), got);
        c.inbox.erase(0, got);
        c.read_out += got;
        host_->received += got;
        refill(c);
        if (host_->interleave_to != 0 && host_->interleave_to != channel && got > 0) {
            auto& other = host_->channels.at(host_->interleave_to);
            other.inbox.append("interleaved");
            host_->interleave_to = 0; // once
        }
        return jump::Io::done;
    }
    bool readable(jump::ChannelId channel) override {
        std::scoped_lock lock(host_->mutex);
        return !host_->channels.at(channel).inbox.empty();
    }
    bool eof(jump::ChannelId channel) override {
        std::scoped_lock lock(host_->mutex);
        const auto& c = host_->channels.at(channel);
        return c.eof && c.inbox.empty() && c.source == 0;
    }
    jump::Io send_eof(jump::ChannelId channel) override {
        std::scoped_lock lock(host_->mutex);
        if (!called()) return jump::Io::again;
        auto& c = host_->channels.at(channel);
        c.eof_got = true;
        if (c.relay != jump::no_socket) ::shutdown(static_cast<SOCKET>(c.relay), SD_SEND);
        return jump::Io::done;
    }
    jump::Io free(jump::ChannelId channel) override {
        std::scoped_lock lock(host_->mutex);
        if (!called()) return jump::Io::again;
        auto& c = host_->channels.at(channel);
        c.freed = true;
        if (c.relay != jump::no_socket) {
            ssh::close_tracked_socket(c.relay);
            c.relay = jump::no_socket;
        }
        return jump::Io::done;
    }
    jump::Io keepalive() override {
        std::scoped_lock lock(host_->mutex);
        if (!called()) return jump::Io::again;
        ++host_->keepalives;
        if (host_->answer_keepalives) {
            host_->received += 1;
            const char one = 1;
            ::send(static_cast<SOCKET>(host_->link_.conn_end), &one, 1, 0);
        }
        return jump::Io::done;
    }

private:
    struct Call {
        jump::ChannelId channel = 0;
        const char* data = nullptr;
        std::size_t size = 0;
        bool operator==(const Call&) const = default;
    };
    struct Hold {
        Call call;
        Clock::time_point since;
        Clock::time_point until;
    };
    // A call that sends: a violation while a half-sent write waits (it answers `again`). Under the
    // host's mutex.
    bool called() {
        host_->threads.insert(std::this_thread::get_id());
        if (!hold_) return true;
        ++host_->calls_while_holding;
        ++host_->violations;
        return false;
    }
    // Whether the client's `data` on channel `c` is (or holds) its n-th write after its NEWKEYS:
    // its version line, then unencrypted packets (length, padding length, the message's number),
    // until NEWKEYS (21); then a write at a time, each an answer libssh2 waits for.
    static bool lose_now(FakeJumpHost::Channel& c, std::string_view data, int n) {
        if (c.keyed) return ++c.after_keys >= n;
        c.handshake.append(data);
        const std::string_view s = c.handshake;
        const auto line = s.find("\r\n");
        if (line == std::string_view::npos) return false;
        std::size_t at = line + 2;
        while (at + 6 <= s.size()) {
            std::uint32_t length = 0;
            for (std::size_t i = 0; i < 4; ++i) length = (length << 8) | static_cast<unsigned char>(s[at + i]);
            if (at + 4 + length > s.size()) return false;
            const auto type = static_cast<unsigned char>(s[at + 5]);
            at += 4 + length;
            if (type == 21) {
                c.keyed = true;
                if (at < s.size()) ++c.after_keys; // more came with it
                return c.after_keys >= n;
            }
        }
        return false;
    }
    void refill(FakeJumpHost::Channel& c) const {
        if (c.source == 0 || c.inbox.size() >= host_->window) return;
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(c.source, host_->window - c.inbox.size()));
        c.inbox.append(n, static_cast<char>('a' + c.port % 26));
        c.source -= n;
    }
    static std::uintptr_t connect_relay(int port) {
        const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == ~SOCKET{0}) return jump::no_socket; // INVALID_SOCKET
        if (!ssh::track_socket(static_cast<std::uintptr_t>(s))) return jump::no_socket;
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        at.sin_port = htons(static_cast<u_short>(port));
        if (::connect(s, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0) {
            ssh::close_tracked_socket(static_cast<std::uintptr_t>(s));
            return jump::no_socket;
        }
        return static_cast<std::uintptr_t>(s);
    }

    std::shared_ptr<FakeJumpHost> host_;
    jump::ChannelId next_ = 1;
    int writes_ = 0;
    std::optional<Hold> hold_;
};

inline std::function<std::unique_ptr<jump::Session>(const ssh::Jump&)> FakeJumpHost::log_in() {
    std::weak_ptr<FakeJumpHost> weak = shared_from_this();
    return [weak](const ssh::Jump&) -> std::unique_ptr<jump::Session> {
        auto host = weak.lock();
        if (!host) throw ssh::Error(budget::Failure::other, "no fake jump host any more");
        std::chrono::milliseconds delay{0};
        bool until_closing = false;
        std::optional<ssh::Error> error;
        {
            std::scoped_lock lock(host->mutex);
            ++host->logins;
            host->most_logging_in = std::max(host->most_logging_in, ++host->logging_in);
            delay = host->login_delay;
            until_closing = host->login_until_closing;
            if (!host->login_errors.empty()) {
                error = host->login_errors.front();
                host->login_errors.erase(host->login_errors.begin());
            }
        }
        const auto until = FakeJumpHost::Clock::now() + delay;
        while ((until_closing || FakeJumpHost::Clock::now() < until) && !ssh::connections_closing()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        {
            std::scoped_lock lock(host->mutex);
            --host->logging_in;
        }
        if (ssh::connections_closing()) throw ssh::closing_error();
        if (error) throw *error;
        return std::make_unique<FakeJumpSession>(host);
    };
}

// A login of the jump host (jump.invalid, as `user`) that ended as `facts` say, as grab's client throws it.
inline ssh::Error failed_login(ssh::LoginFacts facts, std::string_view user = "u") {
    return ssh::login_error({.server = {}, .user = user, .host = "jump.invalid", .port = 22, .edit = "Main"},
                            std::make_shared<const ssh::LoginFacts>(std::move(facts)));
}
// ... that refused its password.
inline ssh::Error refused_login(std::string_view user = "u") {
    ssh::LoginFacts facts;
    facts.ways.push_back({.kind = ssh::Kind::password_refused});
    return failed_login(std::move(facts), user);
}

// The relay's own thread: what the real sockets bring goes to their channels' inboxes (at most a
// window's worth unread each), and the pump is poked.
inline void FakeJumpHost::relay_loop() {
    std::vector<char> buffer(std::size_t{64} * 1024);
    while (relaying_) {
        std::vector<WSAPOLLFD> fds;
        std::vector<jump::ChannelId> ids;
        {
            std::scoped_lock lock(mutex);
            for (const auto& [id, c] : channels) {
                if (c.relay == jump::no_socket || c.eof || c.inbox.size() >= window) continue;
                fds.push_back(WSAPOLLFD{.fd = static_cast<SOCKET>(c.relay), .events = POLLRDNORM, .revents = 0});
                ids.push_back(id);
            }
        }
        if (fds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        if (WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), 20) <= 0) continue;
        bool moved = false;
        for (std::size_t i = 0; i < fds.size(); ++i) {
            if (fds[i].revents == 0) continue;
            std::scoped_lock lock(mutex);
            auto& c = channels.at(ids[i]);
            if (c.relay == jump::no_socket) continue;
            const int n = ::recv(static_cast<SOCKET>(c.relay), buffer.data(), static_cast<int>(buffer.size()), 0);
            if (n > 0) c.inbox.append(buffer.data(), static_cast<std::size_t>(n));
            else c.eof = true; // the server closed (or the connection failed)
            moved = true;
        }
        if (moved) poke();
    }
}

} // namespace grab::test
#endif
