#include "jump.hpp"

#include "conn_budget.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "login_turn.hpp"
#include "proxy.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep
#include <ws2tcpip.h> // IWYU pragma: keep
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <libssh2.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace grab::jump {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

#ifdef _WIN32
using socket_t = SOCKET;
using pollfd_t = WSAPOLLFD;
constexpr socket_t bad_socket = INVALID_SOCKET;
constexpr int shut_send = SD_SEND;
constexpr int shut_both = SD_BOTH;
int socket_error() { return WSAGetLastError(); }
bool would_block(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
// WSAPoll, not select: Windows' select takes FD_SETSIZE sockets (64) and FD_SET drops the rest
// silently, and one jump host can carry more tunnels than that (JUMPHOSTS.md 3.3, 3.15).
int poll_sockets(std::vector<pollfd_t>& fds, milliseconds most) {
    return WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), static_cast<INT>(most.count()));
}
void set_nonblocking(socket_t s) {
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
}
void start_sockets() {
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}
#else
using socket_t = int;
using pollfd_t = pollfd;
constexpr socket_t bad_socket = -1;
constexpr int shut_send = SHUT_WR;
constexpr int shut_both = SHUT_RDWR;
int socket_error() { return errno; }
bool would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
int poll_sockets(std::vector<pollfd_t>& fds, milliseconds most) {
    return ::poll(fds.data(), static_cast<nfds_t>(fds.size()), static_cast<int>(most.count()));
}
void set_nonblocking(socket_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
void start_sockets() {}
#endif

socket_t raw(std::uintptr_t s) { return static_cast<socket_t>(s); }

void no_delay(std::uintptr_t s) {
    int one = 1;
    setsockopt(raw(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
}

// Closes a tracked socket (ssh's tracking: not one close_all_connections closed already).
void close_socket(std::uintptr_t& s) {
    if (s == no_socket) return;
    ssh::close_tracked_socket(s);
    s = no_socket;
}

// A new tracked socket, or no_socket; throws closing_error once the program is closing.
std::uintptr_t new_socket() {
    const socket_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == bad_socket) return no_socket;
    if (!ssh::track_socket(static_cast<std::uintptr_t>(s))) throw ssh::closing_error();
    return static_cast<std::uintptr_t>(s);
}

// Waits at most `most` for `s` to bring something (or to take more, `write`).
bool wait_for(std::uintptr_t s, bool write, milliseconds most) {
    std::vector<pollfd_t> fds(1);
    fds[0].fd = raw(s);
    fds[0].events = write ? POLLWRNORM : POLLRDNORM;
    return poll_sockets(fds, most) > 0;
}

std::string address_text(const sockaddr_in& a) {
    std::array<char, INET_ADDRSTRLEN> text{};
    inet_ntop(AF_INET, &a.sin_addr, text.data(), text.size());
    return std::format("{}:{}", text.data(), ntohs(a.sin_port));
}

} // namespace

// ---- the loopback pair -------------------------------------------------------------------------

Pair make_pair(const std::function<void(int port, int attempt)>& before_connect) {
    start_sockets();
    std::string why = "no try";
    for (int attempt = 1; attempt <= 3; ++attempt) {
        if (ssh::connections_closing()) throw ssh::closing_error();
        std::uintptr_t listener = no_socket;
        std::uintptr_t conn_end = no_socket;
        std::uintptr_t pump_end = no_socket;
        const auto drop = [&] {
            close_socket(pump_end);
            close_socket(conn_end);
            close_socket(listener);
        };
        try {
            listener = new_socket();
            if (listener == no_socket) {
                why = std::format("no socket ({})", socket_error());
                continue;
            }
#ifdef _WIN32
            // No other socket may take the port meanwhile, SO_REUSEADDR or not.
            const int one = 1;
            setsockopt(raw(listener), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#endif
            sockaddr_in at{};
            at.sin_family = AF_INET;
            at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            at.sin_port = 0;
            socklen_t length = sizeof at;
            if (::bind(raw(listener), reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0 ||
                ::listen(raw(listener), 1) != 0 ||
                ::getsockname(raw(listener), reinterpret_cast<sockaddr*>(&at), &length) != 0) {
                why = std::format("no listener on 127.0.0.1 ({})", socket_error());
                drop();
                continue;
            }
            if (before_connect) before_connect(ntohs(at.sin_port), attempt);
            conn_end = new_socket();
            if (conn_end == no_socket || ::connect(raw(conn_end), reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0) {
                why = std::format("can't connect on 127.0.0.1 ({})", socket_error());
                drop();
                continue;
            }
            sockaddr_in mine{};
            length = sizeof mine;
            ::getsockname(raw(conn_end), reinterpret_cast<sockaddr*>(&mine), &length);
            set_nonblocking(raw(listener));
            if (!wait_for(listener, false, milliseconds(2000))) {
                why = "nothing to accept";
                drop();
                continue;
            }
            sockaddr_in peer{};
            length = sizeof peer;
            const socket_t accepted = ::accept(raw(listener), reinterpret_cast<sockaddr*>(&peer), &length);
            if (accepted == bad_socket) {
                why = std::format("accept failed ({})", socket_error());
                drop();
                continue;
            }
            if (!ssh::track_socket(static_cast<std::uintptr_t>(accepted))) throw ssh::closing_error();
            pump_end = static_cast<std::uintptr_t>(accepted);
            close_socket(listener); // no port stays open
            // The accepted peer must be the socket grab connected: a stranger who connected
            // first is dropped, and the pair made again.
            if (peer.sin_family != AF_INET || peer.sin_addr.s_addr != mine.sin_addr.s_addr ||
                peer.sin_port != mine.sin_port) {
                why = std::format("{} connected before grab", address_text(peer));
                drop();
                continue;
            }
            // And the two ends must carry bytes to each other.
            std::array<char, 16> token{};
            std::random_device random;
            for (auto& c : token) c = static_cast<char>(random() & 0xFF);
            set_nonblocking(raw(pump_end));
            std::array<char, 16> got{};
            std::size_t have = 0;
            const bool sent = ::send(raw(conn_end), token.data(), static_cast<int>(token.size()), 0) ==
                              static_cast<int>(token.size());
            while (sent && have < got.size() && wait_for(pump_end, false, milliseconds(2000))) {
                const auto n = ::recv(raw(pump_end), got.data() + have, static_cast<int>(got.size() - have), 0);
                if (n <= 0) break;
                have += static_cast<std::size_t>(n);
            }
            if (have != got.size() || got != token) {
                why = "the two ends didn't carry the check's bytes";
                drop();
                continue;
            }
            no_delay(conn_end);
            no_delay(pump_end);
            return Pair{.conn_end = conn_end, .pump_end = pump_end};
        } catch (...) {
            drop();
            throw;
        }
    }
    if (ssh::connections_closing()) throw ssh::closing_error();
    throw ssh::Error(budget::Failure::other, std::format("can't make the jump host's tunnel on 127.0.0.1: {}", why));
}

// ---- texts -------------------------------------------------------------------------------------

std::string open_message(std::string_view host, int port) {
    std::string out;
    const auto u32 = [&out](std::uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((v >> shift) & 0xFF));
    };
    const auto str = [&](std::string_view s) {
        u32(static_cast<std::uint32_t>(s.size()));
        out.append(s);
    };
    str(host);
    u32(static_cast<std::uint32_t>(port));
    str("127.0.0.1");
    u32(65535);
    return out;
}

std::string lost_text(const ssh::Jump& jump) {
    return std::format("the connection to the jump host {} was lost", jump.name);
}

ssh::Error open_refused(const ssh::Jump& jump, std::string_view host, int port, std::string_view refusal) {
    const std::string at = proxy::address(host, port);
    const std::string& j = jump.name;
    // The jump host is there, the server behind it isn't: down, or away right now.
    const auto not_reached = [](std::string what) {
        return ssh::Error(budget::Failure::other,
                          ssh::Problem{.stage = ssh::Stage::reach, .kind = ssh::Kind::not_reached_onward, .what = std::move(what)});
    };
    if (refusal.find("administratively prohibited") != std::string_view::npos) {
        return {budget::Failure::fatal,
                std::format("{} doesn't let grab connect onward to {} (forwarding is off for this login there: "
                            "AllowTcpForwarding, PermitOpen or the key's restrictions; SFTP-only servers can't be "
                            "jump hosts)",
                            j, at)};
    }
    if (refusal.find("connect failed") != std::string_view::npos) {
        return not_reached(std::format("{} couldn't reach {} (is the server up, and is that its address as {} sees it?)", j, at, j));
    }
    if (refusal.find("unknown channel type") != std::string_view::npos) {
        return {budget::Failure::fatal,
                std::format("{} can't be a jump host: it doesn't forward connections (SFTP-only servers can't)", j)};
    }
    if (refusal == open_not_answered) {
        return not_reached(std::format("{} didn't answer grab's request to connect onward to {}", j, at));
    }
    if (refusal.find("resource shortage") != std::string_view::npos) {
        // A cap only beside a working connection to the server (Pool::beside_working).
        return {budget::Failure::refused, std::format("{} has no room for another forwarded connection right now", j),
                budget::Failure::other};
    }
    return {budget::Failure::other, std::format("{} didn't connect grab onward to {}: {}", j, at, refusal)};
}

std::string untrusted_text(std::string_view jump, std::string_view server) {
    const std::string j = local::shown(jump);
    const std::string first = std::format("trust {} first (Trust on {}'s card, or grab server trust {})", j, j, j);
    if (server.empty()) return std::format("the jump host {}'s host key isn't trusted yet: {}", j, first);
    return std::format("[{}] goes through {}, whose host key isn't trusted yet: {}", local::shown(server), j, first);
}

ssh::Error login_failed(const ssh::Jump& jump, const ssh::Error& error) {
    if (std::string_view(error.what()) == ssh::closing_text) return error;
    const std::string& j = jump.name;
    // By what it is, never by its words: a server's own can be quoted in them.
    ssh::Problem p = error.problem;
    const bool worded = !p.what.empty();
    auto kind = error.kind;
    if (p.kind == ssh::Kind::host_key_untrusted) {
        p.what = untrusted_text(j, jump.server);
    } else if (p.kind == ssh::Kind::host_key_changed) {
        p.what = std::format("the jump host {}'s host key has changed: grab won't log in to it until you trust it again", j);
    } else if (worded || kind != budget::Failure::refused) {
        // It couldn't be reached, isn't an SSH server, refused the login, or its login can't work on this PC
        // (ssh_words.hpp): the same words, for the jump host.
        p.what = std::format("the jump host {}: {}", j, error.what());
    } else {
        p.what = std::format("the jump host {} closed the connection before the login (too many connections to {}?)", j, j);
    }
    p.field = "jump";
    p.jump = j;
    // Never a cap of the server behind it, which the server's pool would learn.
    if (kind == budget::Failure::refused) kind = budget::Failure::other;
    ssh::Error e(kind, std::move(p));
    e.step = error.step;
    return e;
}

std::optional<std::string> onward_problem(const ssh::Jump& jump, std::string_view host, int port) {
    if (host.empty()) return std::format("no server address to ask the jump host {} for", jump.name);
    if (host.contains('%')) {
        return std::format("an address with a zone ({}) can't be reached through a jump host", host);
    }
    const bool plain = host.size() <= 255 && std::ranges::none_of(host, [](char c) {
                           const auto u = static_cast<unsigned char>(c);
                           return u <= ' ' || u == 0x7F;
                       });
    if (!plain) return std::format("the jump host {} can't be asked for a server named like that", jump.name);
    if (port < 1 || port > 65535) return std::format("port {} can't be reached through a jump host", port);
    return std::nullopt;
}

namespace {

// ---- the jump host's session over libssh2 -------------------------------------------------------

// Whether a failed call's code is the link's (the whole login is gone), not only the channel's.
bool link_error(long long code) {
    switch (code) {
    case LIBSSH2_ERROR_CHANNEL_FAILURE:
    case LIBSSH2_ERROR_CHANNEL_REQUEST_DENIED:
    case LIBSSH2_ERROR_CHANNEL_UNKNOWN:
    case LIBSSH2_ERROR_CHANNEL_WINDOW_EXCEEDED:
    case LIBSSH2_ERROR_CHANNEL_PACKET_EXCEEDED:
    case LIBSSH2_ERROR_CHANNEL_CLOSED:
    case LIBSSH2_ERROR_CHANNEL_EOF_SENT:
    case LIBSSH2_ERROR_BAD_USE:
    case LIBSSH2_ERROR_INVAL: return false;
    default: return true;
    }
}

// libssh2's session after the jump host's login, non-blocking, on the pump's thread. Its sends go
// through a buffer of its own (on_send): libssh2 never sees a socket that took only part of a
// packet, so it never keeps a half-sent one that would stall every other channel's sends (3.3,
// "one send at a time"); the pump flushes the buffer as the socket takes it, and stops adding
// channel data while it is large (backlogged), so it stays bounded.
class LibSession final : public Session {
public:
    explicit LibSession(const ssh::Connection::Released& raw)
        : session_(raw.session), owner_(std::this_thread::get_id()) {
        link_.socket = raw.socket;
        link_.received = raw.received;
        *libssh2_session_abstract(session_) = &link_;
        libssh2_session_callback_set2(session_, LIBSSH2_CALLBACK_RECV, reinterpret_cast<libssh2_cb_generic*>(&on_recv));
        libssh2_session_callback_set2(session_, LIBSSH2_CALLBACK_SEND, reinterpret_cast<libssh2_cb_generic*>(&on_send));
        libssh2_session_callback_set2(session_, LIBSSH2_CALLBACK_DISCONNECT, reinterpret_cast<libssh2_cb_generic*>(&on_end));
        libssh2_session_set_blocking(session_, 0);
        // With want_reply; the pump decides when (a non-blocking session sends none by itself).
        libssh2_keepalive_config(session_, 1, 1);
        // libssh2 gives up on a packet it waits for after 60 s (LIBSSH2_ERROR_TIMEOUT), also
        // without blocking: a channel open to an address that doesn't answer would end there,
        // while the jump host's own connect tries for about 2 minutes (Linux). The open waits for
        // the jump host's answer instead (3.3); the pump's silence rule catches a dead link.
        libssh2_session_set_read_timeout(session_, read_timeout_s);
    }
    ~LibSession() override {
        try {
            end();
        } catch (...) {
            link_.lost = true; // a lock that failed, no memory left: the session is let go, never the program
        }
    }
    LibSession(const LibSession&) = delete;
    LibSession& operator=(const LibSession&) = delete;

    [[nodiscard]] std::uintptr_t socket() const override { return link_.socket; }
    [[nodiscard]] std::uint64_t received() const override { return link_.received; }
    [[nodiscard]] bool lost() const override { return link_.lost; }
    [[nodiscard]] std::optional<ssh::Disconnect> ended() const override { return link_.ended; }
    [[nodiscard]] bool wants_write() const override { return link_.out_at < link_.out.size(); }
    [[nodiscard]] bool backlogged() const override { return link_.out.size() - link_.out_at > backlog; }
    Io flush() override { return flush_out() ? Io::done : Io::failed; }
    [[nodiscard]] bool holding() const override {
        mine();
        return (libssh2_session_block_directions(session_) & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;
    }

private:
    // Frees the channels left, disconnects (both sent within a second while the link works), frees
    // the session and closes its socket: free order far ends (the pump's), channels, session.
    void end() {
        mine();
        if (ssh::connections_closing()) link_.lost = true; // its socket is closed: never touched again
        if (!link_.lost) {
            // The channels' closes and the disconnect go out, for at most a second.
            const auto until = Clock::now() + milliseconds(1000);
            while (!channels_.empty() && !link_.lost && Clock::now() < until) {
                std::erase_if(channels_, [](LIBSSH2_CHANNEL* c) { return libssh2_channel_free(c) != LIBSSH2_ERROR_EAGAIN; });
                flush_out();
                if (!channels_.empty()) wait_for(link_.socket, link_.out_at < link_.out.size(), milliseconds(50));
            }
            if (!link_.lost) {
                libssh2_session_disconnect(session_, "grab is done");
                for (const auto stop = Clock::now() + milliseconds(200);
                     flush_out() && link_.out_at < link_.out.size() && Clock::now() < stop;) {
                    wait_for(link_.socket, true, milliseconds(50));
                }
            }
            // Whatever is left fails at once from here: nothing waits on the jump host.
            ::shutdown(raw(link_.socket), shut_both);
            link_.lost = true;
        }
        for (LIBSSH2_CHANNEL* c : channels_) libssh2_channel_free(c);
        channels_.clear();
        libssh2_session_free(session_);
        close_socket(link_.socket);
    }

public:
    Io read_in() override {
        mine();
        if (channels_.empty()) return Io::again;
        // A read of nothing: libssh2 takes in every packet the socket brought, for every channel.
        char none = 0;
        const auto n = libssh2_channel_read_ex(channels_.front(), 0, &none, 0);
        if (n >= 0 || n == LIBSSH2_ERROR_EAGAIN) return link_.lost ? Io::failed : Io::done;
        return failed(n);
    }
    Opened open(std::span<const char> message, std::uint32_t window_size) override {
        mine();
        LIBSSH2_CHANNEL* c = libssh2_channel_open_ex(session_, "direct-tcpip", 12, window_size,
                                                     LIBSSH2_CHANNEL_PACKET_DEFAULT, message.data(),
                                                     static_cast<unsigned>(message.size()));
        if (c) {
            channels_.push_back(c);
            // A tunnel carries one stream: extended data (none from OpenSSH) is dropped as it
            // comes, never left queued where it would look readable (with nothing to read).
            libssh2_channel_handle_extended_data2(c, LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
            return Opened{.io = Io::done, .channel = reinterpret_cast<ChannelId>(c), .refusal = {}};
        }
        const int code = libssh2_session_last_errno(session_);
        if (code == LIBSSH2_ERROR_EAGAIN && !link_.lost) return Opened{.io = Io::again, .channel = 0, .refusal = {}};
        if (code == LIBSSH2_ERROR_TIMEOUT && !link_.lost) {
            // Not answered within read_timeout_s: that open failed, the login works on.
            return Opened{.io = Io::failed, .channel = 0, .refusal = std::string(open_not_answered)};
        }
        if (code == LIBSSH2_ERROR_CHANNEL_FAILURE && !link_.lost) {
            // libssh2 keeps only the reason's text (channel.c).
            char* msg = nullptr;
            libssh2_session_last_error(session_, &msg, nullptr, 0);
            return Opened{.io = Io::failed, .channel = 0, .refusal = msg && *msg ? msg : "Channel open failure"};
        }
        link_.lost = true;
        return Opened{.io = Io::failed, .channel = 0, .refusal = {}};
    }
    Io write(ChannelId channel, std::span<const char> bytes, std::size_t& taken) override {
        mine();
        taken = 0;
        const auto n = libssh2_channel_write(of(channel), bytes.data(), bytes.size());
        if (n > 0) {
            taken = static_cast<std::size_t>(n);
            return Io::done;
        }
        // 0: the jump host's window for it is full (a window adjust comes as traffic).
        if (n == 0 || n == LIBSSH2_ERROR_EAGAIN) return link_.lost ? Io::failed : Io::again;
        return failed(n);
    }
    Io read(ChannelId channel, std::span<char> into, std::size_t& got) override {
        mine();
        got = 0;
        if (const Io grown = grow(of(channel), into.size()); grown != Io::done) return grown;
        const auto n = libssh2_channel_read(of(channel), into.data(), into.size());
        if (n >= 0) {
            got = static_cast<std::size_t>(n);
            return Io::done;
        }
        if (n == LIBSSH2_ERROR_EAGAIN) return link_.lost ? Io::failed : Io::again;
        return failed(n);
    }
    bool readable(ChannelId channel) override {
        mine();
        unsigned long queued = 0;
        libssh2_channel_window_read_ex(of(channel), &queued, nullptr);
        return queued > 0;
    }
    bool eof(ChannelId channel) override {
        mine();
        return libssh2_channel_eof(of(channel)) == 1;
    }
    Io send_eof(ChannelId channel) override {
        mine();
        const int rc = libssh2_channel_send_eof(of(channel));
        if (rc == 0) return Io::done;
        if (rc == LIBSSH2_ERROR_EAGAIN) return link_.lost ? Io::failed : Io::again;
        return failed(rc);
    }
    Io free(ChannelId channel) override {
        mine();
        LIBSSH2_CHANNEL* c = of(channel);
        // Gone once it answers anything but EAGAIN (libssh2 frees it whatever its close did).
        if (libssh2_channel_free(c) == LIBSSH2_ERROR_EAGAIN && !link_.lost) return Io::again;
        std::erase(channels_, c);
        adjusting_.erase(c);
        return Io::done;
    }
    Io keepalive() override {
        mine();
        int next = 0;
        const int rc = libssh2_keepalive_send(session_, &next);
        return rc == 0 ? Io::done : failed(rc);
    }

private:
    // A send buffer bigger than this takes no channel data (a channel write is at most 32 KiB).
    static constexpr std::size_t backlog = std::size_t{512} * 1024;
    // How long libssh2 waits for a packet (a channel open's answer) before LIBSSH2_ERROR_TIMEOUT.
    static constexpr long read_timeout_s = 24L * 60 * 60;
    // grow's rule keeps every channel's window at least 3/4 of its size after each read, so a
    // read of nothing (read_in) never adjusts it either.
    static_assert(buffer_size <= window / 4);

    // Makes the channel's window big enough for a read of `want` before the read, as libssh2's
    // own read would (channel.c: below 3/4 of the window plus the read, back up to the window
    // plus the read), so that libssh2's read never adjusts it itself. libssh2 builds a window
    // adjust's packet once and, while a key exchange holds every new packet back, keeps it until
    // a later call sends it; that call adds its OWN amount to libssh2's count of the window. A
    // read repeated with another size (or a read of nothing) would then make libssh2's count and
    // the jump host's differ: the jump host could send more than libssh2 takes (dropped: "window
    // is full, data ignored"), or the channel stall. So grab makes the adjust itself, and one
    // held back is made again with the same amount before anything else is read from that channel.
    Io grow(LIBSSH2_CHANNEL* c, std::size_t want) {
        std::uint32_t amount = 0;
        if (const auto held = adjusting_.find(c); held != adjusting_.end()) {
            amount = held->second;
        } else {
            unsigned long initial = 0;
            const std::uint64_t size = libssh2_channel_window_read_ex(c, nullptr, &initial);
            const std::uint64_t full = initial;
            if (size >= full / 4 * 3 + want) return Io::done;
            amount = static_cast<std::uint32_t>(full + want - size);
        }
        unsigned int now = 0;
        const int rc = libssh2_channel_receive_window_adjust2(c, amount, 1, &now);
        if (rc == 0) {
            adjusting_.erase(c);
            return Io::done;
        }
        if (rc == LIBSSH2_ERROR_EAGAIN && !link_.lost) {
            adjusting_[c] = amount;
            return Io::again;
        }
        return link_.lost ? Io::failed : failed(rc);
    }

    struct Link {
        std::uintptr_t socket = no_socket;
        std::string out;         // what libssh2 sent that the socket hasn't taken yet, from out_at
        std::size_t out_at = 0;
        std::uint64_t received = 0;
        bool lost = false;
        std::optional<ssh::Disconnect> ended; // the jump host ended the login itself
    };

    // libssh2's callbacks reach the Link through the session's abstract pointer.
    static LIBSSH2_RECV_FUNC(on_recv) {
        auto* l = static_cast<Link*>(*abstract);
        if (l->lost) return -EIO;
        const auto n = ::recv(raw(socket), static_cast<char*>(buffer), static_cast<int>(length), flags);
        if (n > 0) {
            l->received += static_cast<std::uint64_t>(n);
            return n;
        }
        if (n < 0 && would_block(socket_error())) return -EAGAIN;
        l->lost = true; // the jump host closed the link, or it failed
        return n == 0 ? 0 : -EIO;
    }
    static LIBSSH2_DISCONNECT_FUNC(on_end) {
        (void)session, (void)language, (void)language_len;
        auto* l = static_cast<Link*>(*abstract);
        l->ended = ssh::disconnect_of(reason, message, message_len);
        l->lost = true;
    }
    static LIBSSH2_SEND_FUNC(on_send) {
        auto* l = static_cast<Link*>(*abstract);
        if (l->lost) return -EIO;
        const auto* bytes = static_cast<const char*>(buffer);
        std::size_t sent = 0;
        if (l->out_at == l->out.size()) {
            l->out.clear();
            l->out_at = 0;
            const auto n = ::send(raw(socket), bytes, static_cast<int>(length), flags);
            if (n < 0 && !would_block(socket_error())) {
                l->lost = true;
                return -EIO;
            }
            sent = n > 0 ? static_cast<std::size_t>(n) : 0;
        }
        // Bytes leave in the order libssh2 made them: what the socket didn't take waits, whole.
        l->out.append(bytes + sent, length - sent);
        return static_cast<ssize_t>(length);
    }

    // Sends what waits; false once the link is lost.
    bool flush_out() {
        while (!link_.lost && link_.out_at < link_.out.size()) {
            const auto left = link_.out.size() - link_.out_at;
            const auto n = ::send(raw(link_.socket), link_.out.data() + link_.out_at,
                                  static_cast<int>(std::min<std::size_t>(left, std::size_t{1} << 20)), 0);
            if (n > 0) {
                link_.out_at += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && would_block(socket_error())) break;
            link_.lost = true;
        }
        if (link_.out_at == link_.out.size()) {
            link_.out.clear();
            link_.out_at = 0;
        }
        return !link_.lost;
    }
    // A call failed with `code`: the link's failure ends the login, a channel's only the channel.
    Io failed(long long code) {
        if (link_error(code)) link_.lost = true;
        return Io::failed;
    }
    static LIBSSH2_CHANNEL* of(ChannelId channel) { return reinterpret_cast<LIBSSH2_CHANNEL*>(channel); }
    // Every libssh2 call on a jump host's session comes from its pump thread (ssh.hpp: one thread
    // per session).
    void mine() const {
        assert(std::this_thread::get_id() == owner_ && "a jump host's session is used by its pump thread only");
    }

    LIBSSH2_SESSION* session_;
    Link link_;
    std::vector<LIBSSH2_CHANNEL*> channels_; // allocated: open, or being freed
    std::map<LIBSSH2_CHANNEL*, std::uint32_t> adjusting_; // window adjusts held back (grow)
    [[maybe_unused]] std::thread::id owner_;
};

// The jump-host login in the log's server column: "jump host Main for Box" (3.1).
std::string logged_as(const ssh::Jump& jump) {
    return jump.server.empty() ? "jump host " + jump.name : std::format("jump host {} for {}", jump.name, jump.server);
}

// Logs in to the jump host with grab's own client, as on its own: the log says so, never a secret.
// `stop`: given up while it is still being reached (stop_all, or nobody waits for it any more).
std::unique_ptr<Session> log_in_with_grab(const ssh::Jump& jump, const std::stop_token& stop) {
    const std::string who = ssh::login_said(jump.target);
    const std::string route = ssh::route_said(jump.target);
    const std::string server = logged_as(jump);
    try {
        ssh::Connection c(jump.target, {}, ssh::Watch{.stop = stop, .trying = {}, .once = true}, jump.name);
        const ssh::Agreed a = c.agreed();
        log::write("login", {server, who, route,
                             std::format("ok in {:.1f} s", static_cast<double>(c.login_time().count()) / 1000),
                             std::format("{} · {} · {}{}", a.kex, a.host_key, a.cipher, a.mac.empty() ? "" : " · " + a.mac),
                             c.hello()});
        return std::make_unique<LibSession>(c.release());
    } catch (const ssh::Error& e) {
        if (e.cancelled || e.remembered) throw; // given up, nothing failed; or refused on another path, and said there
        const char* kind = e.kind == budget::Failure::refused ? "refused"
                           : e.kind == budget::Failure::fatal ? "fatal"
                                                              : "other";
        std::vector<std::string> line{server, who, route};
        for (auto& field : ssh::log_fields(std::format("failed ({}): ", kind), ssh::problem_of(e))) {
            line.push_back(std::move(field));
        }
        log::write("login", line);
        throw;
    }
}

// ---- requests, tunnels and the pump ------------------------------------------------------------

struct Request {
    std::uintptr_t conn_end = no_socket;
    std::uintptr_t pump_end = no_socket; // the pump's once it is submitted
    std::string host;
    int port = 0;
    std::string message; // the channel open's, left as it is while the open is under way
    milliseconds connect_timeout{0};
    Clock::time_point queued;
    std::optional<Clock::time_point> deadline; // set once the login is ready
    // Under the bastion's mutex:
    enum class State { waiting, open, failed } state = State::waiting;
    std::optional<ssh::Error> error;
    bool again = false;        // failed with a lost login it may try once more on a new one
    bool abandoned = false;    // the requester gave up: what the pump opens for it is closed
    bool on_up_login = false;  // the login was up before it came
    // Why its tunnel ended (ended()): written by the pump only, which never writes the registry's
    // map, so nothing it writes outlives forget() or lands on a newer tunnel with the same socket.
    std::atomic<Ended> ended{Ended::open};
};

// One direction's bytes of a tunnel: [begin, end) wait in a fixed block, so bytes handed to a
// channel write that answered `again` stay where they are until it is made again.
struct Buffer {
    std::vector<char> bytes = std::vector<char>(buffer_size); // never resized: nothing moves
    std::size_t begin = 0;
    std::size_t end = 0;
    [[nodiscard]] std::size_t size() const { return end - begin; }
    [[nodiscard]] std::size_t room() const { return buffer_size - end; }
    [[nodiscard]] std::span<char> tail() { return {bytes.data() + end, room()}; }
    [[nodiscard]] std::span<const char> head() const { return {bytes.data() + begin, size()}; }
    void reset_if_empty() {
        if (begin == end) begin = end = 0;
    }
};

struct Tunnel {
    std::shared_ptr<Request> request; // none: an open its requester gave up, only to be freed
    std::uintptr_t pump_end = no_socket;
    ChannelId channel = 0;
    Buffer up;   // the far end (the server's Connection) to the channel
    Buffer down; // the channel to the far end
    bool far_readable = false;
    bool far_done = false;  // the far end read 0 or failed: the Connection is gone
    bool chan_done = false; // the channel's EOF or close came, and every byte before it was read
    bool eof_sent = false;
    bool far_shut = false;  // the far end's sending side was shut down after the channel's end
    bool freeing = false;   // the channel is being closed and freed
    bool read_waits = false; // its last read answered `again` (what the session holds stays there)
    std::optional<std::span<const char>> writing; // a write that answered `again`: the same bytes go again
};

// The call a session holds a half-sent packet for (Session::holding), repeated before any other.
struct Call {
    enum class What { read_in, open, write, read, send_eof, free, keepalive } what = What::read_in;
    ChannelId channel = 0;
    const char* data = nullptr;
    std::size_t size = 0;
    bool operator==(const Call&) const = default;
};

class Bastion;

struct Registry {
    std::mutex mutex;
    // One per jump-host Target and server behind it (decision 7): a server's connections share one
    // login, and an open to a server that never answers holds up only that server's.
    std::vector<std::shared_ptr<Bastion>> live;
    std::vector<std::shared_ptr<Bastion>> ended; // whose threads are to be joined
    Options options;
    std::mutex ends_mutex;
    // Each tunnel's request by its conn_end: put in by tunnel(), taken out by forget() (ended()).
    std::map<std::uintptr_t, std::shared_ptr<Request>> ends;
};

Registry& registry() {
    // Never destroyed: a joinable thread in a static destructor ends the program (std::terminate)
    // and the log may be gone by then; stop_all ends the logins where the program ends (3.3).
    static auto* r = new Registry;
    return *r;
}

// Why the tunnel of `r` ended; one recorded as closed (its channel closed while the login was up)
// stays so, whatever ends the login later.
void set_ended(Request& r, Ended why) {
    if (r.ended.load() != Ended::closed) r.ended.store(why);
}

std::atomic<int> threads_running{0};
std::atomic<int> logins_tried_{0};

class Bastion : public std::enable_shared_from_this<Bastion> {
public:
    // The login of `jump` for the server at host:port behind it (decision 7).
    Bastion(ssh::Jump jump, std::string_view host, int port, Options options, Pair wake)
        : jump_(std::move(jump)), onward_host_(host), onward_port_(port), options_(std::move(options)), wake_(wake) {
        set_nonblocking(raw(wake_.conn_end)); // a wake never waits
        set_nonblocking(raw(wake_.pump_end));
    }
    ~Bastion() {
        close_socket(wake_.conn_end);
        close_socket(wake_.pump_end);
    }
    Bastion(const Bastion&) = delete;
    Bastion& operator=(const Bastion&) = delete;

    void start() {
        ++threads_running;
        thread_ = std::thread([self = shared_from_this()] { self->run(); });
    }
    [[nodiscard]] const ssh::Jump& jump() const { return jump_; }
    // Whether it is the login of `jump` for host:port (decision 7: one per server behind it).
    [[nodiscard]] bool serves(const ssh::Target& jump, std::string_view host, int port) const {
        return jump_.target == jump && onward_host_ == host && onward_port_ == port;
    }
    [[nodiscard]] std::optional<ssh::Error> kept() {
        std::scoped_lock lock(mutex_);
        return kept_;
    }
    // How its login failed, once it did (kept or not).
    [[nodiscard]] std::optional<ssh::Error> login_failure() {
        std::scoped_lock lock(mutex_);
        return failed_;
    }
    // Whether its first login is under way: not up yet, no outcome yet, still taking requests.
    [[nodiscard]] bool logging_in() {
        std::scoped_lock lock(mutex_);
        return accepting_ && !up_ && !failed_;
    }
    [[nodiscard]] int onlookers() {
        std::scoped_lock lock(mutex_);
        return onlookers_;
    }
    // Whether its login is up: logged in, still taking requests.
    [[nodiscard]] bool up() {
        std::scoped_lock lock(mutex_);
        return accepting_ && up_;
    }
    // Waits for its first login's outcome, or for `stop`; looks at the program closing every 250 ms.
    void await_login(const std::stop_token& stop) {
        const std::stop_callback woken(stop, [this] { tell(); });
        std::unique_lock lock(mutex_);
        ++onlookers_;
        while (accepting_ && !up_ && !failed_ && !stop_.load()) {
            const bool closing = ssh::connections_closing();
            if (closing || stop.stop_requested()) {
                --onlookers_;
                give_up_unwanted();
                throw closing ? ssh::closing_error() : ssh::cancelled_error();
            }
            changed_.wait_for(lock, milliseconds(250));
        }
        --onlookers_;
    }
    [[nodiscard]] bool finished() const { return finished_.load(); }
    void join() {
        std::call_once(joined_, [this] {
            if (thread_.joinable()) thread_.join();
        });
    }
    void stop() {
        {
            std::scoped_lock lock(mutex_); // a login's retry pause waits on changed_
            stop_ = true;
            reaching_.request_stop();
        }
        changed_.notify_all();
        wake();
    }
    // Shuts the login's socket down, as a network dropping it would (cut_logins). Never one
    // closed meanwhile: the pump lets go of it under the same lock first.
    void cut() {
        {
            std::scoped_lock lock(mutex_);
            if (link_ == no_socket) return;
            ::shutdown(raw(link_), shut_both);
        }
        // A local shutdown wakes no poll until the jump host answers it: the pump is told.
        cut_ = true;
        wake();
    }

    // Hands the pump a request; false when it is ending (the caller closes both ends).
    bool submit(const std::shared_ptr<Request>& r) {
        {
            std::scoped_lock lock(mutex_);
            if (!accepting_) return false;
            r->on_up_login = up_;
            queue_.push_back(r);
        }
        wake();
        return true;
    }
    // Waits for the request's answer, or for `stop`; looks at the program closing every 250 ms.
    void await(Request& r, const std::stop_token& stop) {
        const std::stop_callback woken(stop, [this] { tell(); });
        std::unique_lock lock(mutex_);
        while (r.state == Request::State::waiting) {
            const bool closing = ssh::connections_closing();
            if (closing || stop.stop_requested()) {
                r.abandoned = true;
                give_up_unwanted();
                lock.unlock();
                wake();
                throw closing ? ssh::closing_error() : ssh::cancelled_error();
            }
            changed_.wait_for(lock, milliseconds(250));
        }
    }

private:
    void wake() {
        const char one = 1;
        ::send(raw(wake_.conn_end), &one, 1, 0); // a full buffer has a wake in it already
    }
    // Wakes whoever waits on changed_, without a wake-up lost between its look and its wait.
    void tell() {
        { std::scoped_lock lock(mutex_); }
        changed_.notify_all();
    }
    [[nodiscard]] bool stopping() const { return stop_.load() || ssh::connections_closing(); }
    // Under mutex_: whether anyone still waits for its first login.
    [[nodiscard]] bool wanted() const {
        return onlookers_ > 0 || std::ranges::any_of(queue_, [](const auto& r) { return !r->abandoned; });
    }
    // Under mutex_, by whoever stops waiting: a login still reaching the jump host for nobody is given up
    // (ADD-SERVER.md 5.3: Cancel leaves no connection). One already begun goes on, as what it comes to
    // counts at the jump host: it is kept for the next request, and so is its refusal.
    void give_up_unwanted() {
        if (up_ || wanted()) return;
        reaching_.request_stop();
        changed_.notify_all(); // its pause before a next try
    }
    [[nodiscard]] std::stop_token reaching() {
        std::scoped_lock lock(mutex_);
        return reaching_.get_token();
    }
    // Its thread, before each try and after one given up: whether it ends without a login, as nobody
    // waits. It takes no request from then on; one that came meanwhile gets a login after all.
    [[nodiscard]] bool ends_unwanted() {
        std::scoped_lock lock(mutex_);
        if (stop_) return false; // the program's end, said as that
        if (wanted()) {
            if (reaching_.stop_requested()) reaching_ = std::stop_source();
            return false;
        }
        accepting_ = false;
        return true;
    }

    void run();
    void pump(Session& s);
    void pass(Session& s, bool jump_readable, bool& lost);
    void finish(bool keep);
    void answer(Request& r, std::optional<ssh::Error> error, bool again = false);
    void take_requests();
    void expire(Clock::time_point now);
    void teardown(Ended why, const std::optional<ssh::Disconnect>& ended = std::nullopt);

    // The pump's one-send-at-a-time rule (Session's): whether `c` may be made now, and what it left.
    [[nodiscard]] bool may(const Call& c) const { return !pending_ || *pending_ == c; }
    void after(Session& s, const Call& c, Io io) {
        pending_ = io == Io::again && s.holding() ? std::optional<Call>(c) : std::nullopt;
    }

    const ssh::Jump jump_;
    const std::string onward_host_; // the server behind it, as its requests name it
    const int onward_port_;
    const Options options_;
    Pair wake_;
    std::thread thread_;
    std::once_flag joined_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> finished_{false};
    std::atomic<bool> cut_{false}; // cut(): the login is lost

    std::mutex mutex_;
    std::condition_variable changed_;
    // Under mutex_:
    std::uintptr_t link_ = no_socket; // the login's socket while the pump runs (cut)
    std::deque<std::shared_ptr<Request>> queue_;
    bool accepting_ = true;
    bool up_ = false; // logged in
    int onlookers_ = 0;         // other servers' requests waiting for its first login (await_login)
    std::stop_source reaching_; // ends a login still reaching the jump host (stop, give_up_unwanted)
    std::optional<ssh::Error> kept_;
    std::optional<ssh::Error> failed_;
    Clock::time_point ready_at_;

    // The pump's own (its thread only):
    std::deque<std::shared_ptr<Request>> opens_; // waiting for their turn to open
    std::shared_ptr<Request> opening_;           // the open under way
    bool opening_answered_ = false;              // its requester got an answer already (deadline)
    std::vector<std::unique_ptr<Tunnel>> tunnels_;
    std::optional<Call> pending_;
    std::vector<char> scratch_ = std::vector<char>(std::size_t{16} * 1024); // a far end's bytes thrown away
};

void Bastion::answer(Request& r, std::optional<ssh::Error> error, bool again) {
    {
        std::scoped_lock lock(mutex_);
        if (r.state != Request::State::waiting) return;
        r.state = error ? Request::State::failed : Request::State::open;
        r.error = std::move(error);
        r.again = again;
    }
    changed_.notify_all();
}

void Bastion::run() {
    std::unique_ptr<Session> session;
    std::optional<ssh::Error> failure;
    bool keep = false;
    bool given_up = false; // nobody waits for it: no failure, so a request that comes now logs in itself
    for (std::size_t attempt = 0;; ++attempt) {
        if (stopping()) {
            failure = ssh::closing_error();
            break;
        }
        if (ends_unwanted()) {
            given_up = true;
            break;
        }
        try {
            ++logins_tried_;
            session = options_.log_in ? options_.log_in(jump_) : log_in_with_grab(jump_, reaching());
            break;
        } catch (const ssh::Error& e) {
            if (ssh::connections_closing()) {
                failure = ssh::closing_error();
                break;
            }
            if (e.cancelled) { // the program's end, nobody waiting, or someone who came since: looked at above
                --attempt;
                continue;
            }
            // Turned away before the login (MaxStartups): tried again with Pool's pauses while the
            // requests wait; never a cap of the server behind it.
            if (e.kind == budget::Failure::refused && attempt < options_.retry_refused.size()) {
                std::unique_lock lock(mutex_);
                changed_.wait_for(lock, options_.retry_refused[attempt], [this] { return stop_.load() || !wanted(); });
                continue;
            }
            failure = login_failed(jump_, e);
            if (ssh::held(e.problem)) failure->refused_at = e.refused_at.value_or(std::chrono::system_clock::now());
            if (e.remembered) { // the jump host's own pool met it: none was made here
                failure->remembered = true;
                --logins_tried_;
            }
            // A refused login is kept: several servers' downloads must not each try it again on a
            // bastion with fail2ban (3.3), until a Test, Trust or save (forget_failure). Never one on
            // this PC (the agent, a key file, a passphrase): the next request logs in (5.9).
            keep = failure->kind == budget::Failure::fatal && std::string_view(failure->what()) != ssh::closing_text &&
                   e.problem.stage != ssh::Stage::this_pc;
            break;
        } catch (const std::exception& e) {
            failure = ssh::Error(budget::Failure::other, std::format("the jump host {}: {}", jump_.name, e.what()));
            break;
        } catch (...) {
            failure = ssh::Error(budget::Failure::other, std::format("the jump host {}: the login failed", jump_.name));
            break;
        }
    }
    if (session) {
        try {
            pump(*session);
        } catch (...) {
            teardown(Ended::lost); // out of memory: the login is given up, never the program
        }
        session.reset(); // its channels, its disconnect and its socket, on this thread
        finish(false);
        return;
    }
    std::vector<std::shared_ptr<Request>> waiting;
    {
        std::scoped_lock lock(mutex_);
        accepting_ = false;
        failed_ = failure;
        if (keep) kept_ = failure;
        waiting.assign(queue_.begin(), queue_.end());
        queue_.clear();
    }
    for (const auto& r : waiting) {
        close_socket(r->pump_end);
        answer(*r, given_up ? ssh::cancelled_error() : failure);
    }
    finish(keep);
}

void Bastion::take_requests() {
    std::vector<std::shared_ptr<Request>> taken;
    {
        std::scoped_lock lock(mutex_);
        taken.assign(queue_.begin(), queue_.end());
        queue_.clear();
    }
    for (auto& r : taken) {
        // The server's connect_timeout covers the onward hop from the login being ready (3.7).
        if (r->connect_timeout.count() > 0) r->deadline = std::max(r->queued, ready_at_) + r->connect_timeout;
        opens_.push_back(std::move(r));
    }
}

void Bastion::expire(Clock::time_point now) {
    const auto too_late = [&](const Request& r) { return r.deadline && now >= *r.deadline; };
    std::erase_if(opens_, [&](const std::shared_ptr<Request>& r) {
        bool abandoned = false;
        {
            std::scoped_lock lock(mutex_);
            abandoned = r->abandoned;
        }
        if (!abandoned && !too_late(*r)) return false;
        close_socket(r->pump_end);
        if (!abandoned) {
            answer(*r, ssh::Error(budget::Failure::other,
                                  std::format("{} didn't reach {} within {}", jump_.name, proxy::address(r->host, r->port),
                                              proxy::say_time(r->connect_timeout))));
        }
        return true;
    });
    if (opening_ && !opening_answered_) {
        bool abandoned = false;
        {
            std::scoped_lock lock(mutex_);
            abandoned = opening_->abandoned;
        }
        if (abandoned || too_late(*opening_)) {
            // libssh2 can't abandon an open: it is driven to its end and its channel closed then.
            opening_answered_ = true;
            close_socket(opening_->pump_end);
            if (!abandoned) {
                answer(*opening_,
                       ssh::Error(budget::Failure::other,
                                  std::format("{} didn't reach {} within {}", jump_.name,
                                              proxy::address(opening_->host, opening_->port),
                                              proxy::say_time(opening_->connect_timeout))));
            }
        }
    }
}

void Bastion::pass(Session& s, bool jump_readable, bool& lost) {
    const std::span<char> scratch(scratch_);
    const auto any_channel = [&] {
        return std::ranges::any_of(tunnels_, [](const auto& t) { return t->channel != 0; });
    };

    // What the far ends brought (no call on the session).
    for (auto& t : tunnels_) {
        if (t->pump_end == no_socket || !t->far_readable) continue;
        t->far_readable = false;
        const bool keeps = t->channel != 0 && !t->freeing && !t->eof_sent;
        for (;;) {
            const std::span<char> into = keeps ? t->up.tail() : scratch;
            if (into.empty()) break;
            const auto n = ::recv(raw(t->pump_end), into.data(), static_cast<int>(into.size()), 0);
            if (n > 0) {
                if (keeps) t->up.end += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && would_block(socket_error())) break;
            // The server's Connection closed its end (or it failed): nothing more comes, and
            // nothing more can be delivered to it.
            t->far_done = true;
            close_socket(t->pump_end);
            break;
        }
    }

    // The jump host's traffic, for every channel (the open under way reads it by itself).
    const auto take_in = [&] {
        const Call c{.what = Call::What::read_in, .channel = 0, .data = nullptr, .size = 0};
        if (!any_channel() || !may(c)) return;
        const Io io = s.read_in();
        after(s, c, io);
        if (io == Io::failed) lost = true;
    };
    if (jump_readable) take_in();
    // An open or a free reads the socket until its own answer and leaves the rest of what it read
    // in the session, where no poll sees it: taken in at the end of the pass.
    bool took_partly = false;
    if (lost || s.lost()) {
        lost = true;
        return;
    }

    // The one channel open under way, the next one in line once it ended (3.3).
    if (!opening_ && !opens_.empty() && tunnels_.size() < max_tunnels) {
        opening_ = std::move(opens_.front());
        opens_.pop_front();
        opening_answered_ = false;
    }
    if (opening_) {
        const Call c{.what = Call::What::open, .channel = 0, .data = opening_->message.data(),
                     .size = opening_->message.size()};
        if (may(c)) {
            const Opened o = s.open(opening_->message, window);
            after(s, c, o.io);
            took_partly = true;
            if (o.io == Io::done) {
                auto t = std::make_unique<Tunnel>();
                t->channel = o.channel;
                bool open = false;
                {
                    std::scoped_lock lock(mutex_);
                    open = !opening_answered_ && !opening_->abandoned && opening_->state == Request::State::waiting;
                    if (open) opening_->state = Request::State::open;
                }
                if (open) {
                    changed_.notify_all();
                    t->request = opening_;
                    t->pump_end = opening_->pump_end;
                    opening_->pump_end = no_socket;
                } else {
                    close_socket(opening_->pump_end);
                    t->freeing = true; // its requester gave up: closed at once
                }
                tunnels_.push_back(std::move(t));
                opening_.reset();
            } else if (o.io == Io::failed) {
                if (o.refusal.empty() || s.lost()) {
                    lost = true;
                    return;
                }
                close_socket(opening_->pump_end);
                if (!opening_answered_) answer(*opening_, open_refused(jump_, opening_->host, opening_->port, o.refusal));
                opening_.reset();
            }
        }
    }

    // The channels' bytes into their buffers: every channel with room, not only those whose
    // socket woke: one channel's read takes in what came for the others too (libssh#319's stall:
    // data for one arriving while another is read). What one read brought for a channel read
    // before it waits for the next pass, which comes at once (pump: bytes the session holds).
    for (auto& t : tunnels_) {
        if (t->channel == 0 || t->freeing || t->chan_done) continue;
        while (t->down.room() > 0 && s.readable(t->channel)) {
            const auto into = t->down.tail();
            const Call c{.what = Call::What::read, .channel = t->channel, .data = into.data(), .size = into.size()};
            if (!may(c)) break;
            std::size_t got = 0;
            const Io io = s.read(t->channel, into, got);
            after(s, c, io);
            t->read_waits = io == Io::again;
            if (io == Io::failed) {
                if (s.lost()) {
                    lost = true;
                    return;
                }
                t->chan_done = true; // the channel failed: it ends as the server closing it
                break;
            }
            if (io == Io::again || got == 0) break;
            t->down.end += got;
        }
        if (!t->chan_done && s.eof(t->channel)) t->chan_done = true;
    }

    // The far ends' bytes into their channels, while the session isn't backlogged; never a
    // 0-byte write (libscrapli#45's busy loop).
    for (auto& t : tunnels_) {
        if (t->channel == 0) continue;
        while (t->writing || t->up.size() > 0) {
            // A write the session holds half-sent goes again whatever else happened to its tunnel:
            // until it does, nothing else is sent (and its channel isn't freed).
            const bool held = pending_ && pending_->what == Call::What::write && pending_->channel == t->channel;
            if (!held && (t->freeing || t->eof_sent || s.backlogged())) break;
            // At most what one channel write sends (libssh2 takes 32700 bytes a call).
            const std::span<const char> bytes =
                t->writing ? *t->writing : t->up.head().first(std::min(t->up.size(), std::size_t{32} * 1024));
            const Call c{.what = Call::What::write, .channel = t->channel, .data = bytes.data(), .size = bytes.size()};
            if (!may(c)) break;
            std::size_t taken = 0;
            const Io io = s.write(t->channel, bytes, taken);
            after(s, c, io);
            if (io == Io::again) {
                t->writing = bytes;
                break;
            }
            t->writing.reset();
            if (io == Io::failed) {
                if (s.lost()) {
                    lost = true;
                    return;
                }
                // The channel is gone: so is what waited for it, and the Connection is told as
                // when the server closes it.
                t->up.begin = t->up.end;
                t->chan_done = true;
                break;
            }
            t->up.begin += std::min(taken, bytes.size());
        }
        if (!t->writing) t->up.reset_if_empty();
    }

    // Ends: the Connection gone (its last bytes sent, then the channel's EOF and close), or the
    // server's side over (its bytes delivered, then the far end's sending side shut down, so the
    // Connection reads 0 and its link-lost rules work as today).
    for (auto& t : tunnels_) {
        if (t->channel != 0 && !t->freeing && !t->eof_sent && t->far_done && t->up.size() == 0 && !t->writing) {
            const Call c{.what = Call::What::send_eof, .channel = t->channel, .data = nullptr, .size = 0};
            if (may(c)) {
                const Io io = s.send_eof(t->channel);
                after(s, c, io);
                if (io != Io::again) {
                    t->eof_sent = true;
                    t->freeing = true;
                }
            }
        }
        if (t->chan_done && t->down.size() == 0 && !t->far_shut) {
            // Recorded before the Connection can read its end (3.3): the channel closed, the
            // jump host's login still up.
            if (t->request) set_ended(*t->request, Ended::closed);
            if (t->pump_end != no_socket) ::shutdown(raw(t->pump_end), shut_send);
            t->far_shut = true;
            t->freeing = true;
        }
        if (t->freeing && t->channel != 0) {
            const Call c{.what = Call::What::free, .channel = t->channel, .data = nullptr, .size = 0};
            if (may(c)) {
                const Io io = s.free(t->channel);
                after(s, c, io);
                took_partly = true;
                if (io != Io::again) t->channel = 0;
            }
        }
    }

    // The channels' bytes to the far ends.
    for (auto& t : tunnels_) {
        while (t->pump_end != no_socket && t->down.size() > 0) {
            const auto bytes = t->down.head();
            const auto n = ::send(raw(t->pump_end), bytes.data(), static_cast<int>(bytes.size()), 0);
            if (n > 0) {
                t->down.begin += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && would_block(socket_error())) break;
            t->far_done = true; // the Connection is gone
            close_socket(t->pump_end);
        }
        if (t->pump_end == no_socket) t->down.begin = t->down.end;
        // Not under a read the session holds half-done: it goes again into the same place.
        if (!pending_ || pending_->what != Call::What::read || pending_->channel != t->channel) t->down.reset_if_empty();
    }

    // Tunnels over: the channel freed and the far end closed. After the server's side ended, the
    // far end stays (what it brings thrown away) until the Connection closes its own.
    std::erase_if(tunnels_, [](const std::unique_ptr<Tunnel>& t) {
        if (t->channel != 0 || (t->pump_end != no_socket && !t->far_done)) return false;
        if (t->request) set_ended(*t->request, Ended::closed);
        close_socket(t->pump_end);
        return true;
    });

    // What an open or a free left in the session: the channels it is for read it next pass (no
    // wait: pump, bytes the session holds).
    if (took_partly) take_in();
    if (s.wants_write() && s.flush() == Io::failed) lost = true;
}

void Bastion::pump(Session& s) {
    {
        std::scoped_lock lock(mutex_);
        up_ = true;
        ready_at_ = Clock::now();
        link_ = s.socket();
    }
    changed_.notify_all();
    auto idle_since = Clock::now();
    auto heard = Clock::now();
    auto pinged = heard;
    std::uint64_t seen = s.received();
    Ended why = Ended::closed;
    bool jump_readable = false;
    std::vector<pollfd_t> fds;
    std::vector<Tunnel*> owners; // the tunnel of each far end in fds, after the first two
    for (;;) {
        const auto now = Clock::now();
        if (stopping()) {
            why = Ended::quit;
            break;
        }
        take_requests();
        expire(now);
        bool lost = false;
        pass(s, jump_readable, lost);
        jump_readable = false;
        if (lost || s.lost() || cut_) {
            why = Ended::lost;
            break;
        }

        // Silence: a keepalive once the jump host has sent nothing for a while and nothing is
        // pending (never on a timer while data flows); nothing for dead_after is a dead link.
        if (const auto r = s.received(); r != seen) {
            seen = r;
            heard = now;
        }
        // Busy: a channel, or an open under way or waiting. A tunnel whose channel is gone (its far
        // end waits for the Connection to close it) needs nothing from the jump host: the login
        // lingers, and nothing that would read a keepalive's answer is waited for (below).
        const bool busy = opening_ != nullptr || !opens_.empty() ||
                          std::ranges::any_of(tunnels_, [](const auto& t) { return t->channel != 0; });
        if (busy) {
            idle_since = now;
            if (now - heard >= options_.dead_after) {
                why = Ended::lost;
                break;
            }
            const Call c{.what = Call::What::keepalive, .channel = 0, .data = nullptr, .size = 0};
            if (now - std::max(heard, pinged) >= options_.keepalive && !pending_ && !s.wants_write() && may(c)) {
                const Io io = s.keepalive();
                after(s, c, io);
                pinged = now;
                if (io == Io::failed) {
                    why = Ended::lost;
                    break;
                }
            }
        } else if (now - idle_since >= options_.linger) {
            // The linger is over: the login ends unless a request came meanwhile.
            std::scoped_lock lock(mutex_);
            if (queue_.empty()) {
                accepting_ = false;
                why = Ended::closed;
                break;
            }
        }

        // Wait for something to do: at most 250 ms, so closing and the timers are looked at.
        auto most = milliseconds(250);
        if (busy) {
            const auto due = std::min(std::max(heard, pinged) + options_.keepalive, heard + options_.dead_after);
            most = std::min(most, std::chrono::duration_cast<milliseconds>(due - now));
        } else {
            most = std::min(most, std::chrono::duration_cast<milliseconds>(idle_since + options_.linger - now));
        }
        if (opening_ && opening_->deadline) {
            most = std::min(most, std::chrono::duration_cast<milliseconds>(*opening_->deadline - now));
        }
        most = std::clamp(most, milliseconds(1), milliseconds(250));
        // Bytes the session holds for a tunnel that has room again (its far end took some): no
        // wait, or they would stay until the next tick, the jump host sending nothing more while
        // the channel's window is full. Not for one whose last read answered `again` with bytes
        // there (its window adjust waits for a key exchange): that waits for the jump host's
        // traffic, or the pump would spin until the key exchange's answer came.
        if (!pending_ && std::ranges::any_of(tunnels_, [&](const auto& t) {
                return t->channel != 0 && !t->freeing && !t->chan_done && !t->read_waits &&
                       t->pump_end != no_socket && t->down.room() > 0 && s.readable(t->channel);
            })) {
            most = milliseconds(0);
        }
        fds.clear();
        owners.clear();
        fds.push_back(pollfd_t{.fd = raw(wake_.pump_end), .events = POLLRDNORM, .revents = 0});
        // What the jump host sends is waited for when something can read it: a channel or the
        // open under way. Not while the session holds a half-sent packet (only that call goes,
        // once the socket takes more), nor with no channel (a lingering login): polling for it then
        // would never rest; what came waits for the next open, which reads it (a link lost
        // meanwhile fails that open, which a new login then tries once more).
        const bool readers = opening_ != nullptr ||
                             std::ranges::any_of(tunnels_, [](const auto& t) { return t->channel != 0; });
        const bool read_jump = !pending_ && readers;
        const auto jump_events = static_cast<short>((read_jump ? POLLRDNORM : 0) | (s.wants_write() ? POLLWRNORM : 0));
        const bool jump_polled = jump_events != 0;
        if (jump_polled) fds.push_back(pollfd_t{.fd = raw(s.socket()), .events = jump_events, .revents = 0});
        const std::size_t first_far = fds.size();
        for (auto& t : tunnels_) {
            if (t->pump_end == no_socket) continue;
            short events = 0;
            const bool keeps = t->channel != 0 && !t->freeing && !t->eof_sent;
            if (!t->far_done && (!keeps || t->up.room() > 0)) events = static_cast<short>(events | POLLRDNORM);
            if (t->down.size() > 0) events = static_cast<short>(events | POLLWRNORM);
            if (events == 0) continue;
            fds.push_back(pollfd_t{.fd = raw(t->pump_end), .events = events, .revents = 0});
            owners.push_back(t.get());
        }
        const int ready = poll_sockets(fds, most);
        if (ready < 0) {
            if (stopping()) {
                why = Ended::quit;
                break;
            }
            why = Ended::lost; // never a busy loop on a poll that fails
            break;
        }
        constexpr short in = POLLRDNORM | POLLHUP | POLLERR | POLLNVAL;
        if (fds[0].revents != 0) {
            std::array<char, 256> drained{};
            while (::recv(raw(wake_.pump_end), drained.data(), static_cast<int>(drained.size()), 0) > 0) {
                // a wake is only a wake
            }
        }
        if (jump_polled) {
            if ((fds[1].revents & POLLNVAL) != 0 && !stopping()) {
                why = Ended::lost;
                break;
            }
            jump_readable = (fds[1].revents & in) != 0;
        }
        for (std::size_t i = 0; i < owners.size(); ++i) {
            if ((fds[first_far + i].revents & in) != 0) owners[i]->far_readable = true;
        }
    }
    teardown(why, s.ended());
}

void Bastion::teardown(Ended why, const std::optional<ssh::Disconnect>& ended) {
    {
        std::scoped_lock lock(mutex_);
        accepting_ = false;
        up_ = false;
        link_ = no_socket;
    }
    // Why each tunnel ended, before its far end goes: a Connection in its handshake asks once it
    // reads 0 (3.3); one whose channel had closed already stays closed. Then every far end is shut,
    // so each Connection sees its link lost.
    const bool closing = ssh::connections_closing();
    for (auto& t : tunnels_) {
        if (t->request) set_ended(*t->request, why);
        if (t->pump_end != no_socket && !closing) ::shutdown(raw(t->pump_end), shut_both);
        close_socket(t->pump_end);
    }
    tunnels_.clear(); // the session's destructor frees the channels left
    // What waits gets the reason: a lost login, closing; one on a login that was up before it may
    // try once more on a new one.
    std::vector<std::shared_ptr<Request>> waiting(opens_.begin(), opens_.end());
    opens_.clear();
    if (opening_) {
        if (!opening_answered_) waiting.push_back(opening_);
        else close_socket(opening_->pump_end);
        opening_.reset();
    }
    {
        std::scoped_lock lock(mutex_);
        waiting.insert(waiting.end(), queue_.begin(), queue_.end());
        queue_.clear();
    }
    for (const auto& r : waiting) {
        close_socket(r->pump_end);
        if (why == Ended::lost) answer(*r, ssh::Error(budget::Failure::other, lost_text(jump_)), r->on_up_login);
        else if (why == Ended::quit || ssh::connections_closing()) answer(*r, ssh::closing_error());
        else answer(*r, ssh::Error(budget::Failure::other, lost_text(jump_)), true);
    }
    pending_.reset();
    if (why == Ended::lost) {
        std::vector<std::string> line{logged_as(jump_), ssh::login_said(jump_.target), ssh::route_said(jump_.target), "lost"};
        if (ended) line.push_back("details: " + ssh::disconnect_detail(*ended));
        log::write("login", line);
    }
}

void retire(Bastion* b, bool keep);

void Bastion::finish(bool keep) {
    close_socket(wake_.pump_end);
    retire(this, keep);
    --threads_running;
    finished_ = true;
}

// The bastions whose threads ended: joined, outside the registry's lock.
void reap() {
    auto& r = registry();
    std::vector<std::shared_ptr<Bastion>> done;
    {
        std::scoped_lock lock(r.mutex);
        std::erase_if(r.ended, [&](const std::shared_ptr<Bastion>& b) {
            if (!b->finished()) return false;
            done.push_back(b);
            return true;
        });
    }
    for (const auto& b : done) b->join();
}

void drop_from_registry(const std::shared_ptr<Bastion>& b);

// The login of `jump` for host:port the registry holds now, if any.
std::shared_ptr<Bastion> find_live(const ssh::Jump& jump, std::string_view host, int port) {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    const auto it = std::ranges::find_if(r.live, [&](const auto& b) { return b->serves(jump.target, host, port); });
    return it == r.live.end() ? nullptr : *it;
}

// A refused login of `jump` kept for any server behind it: several servers' requests must not
// each try it again on a bastion with fail2ban (3.3), one login per server or not (decision 7).
std::optional<ssh::Error> kept_for(const ssh::Target& jump) {
    std::vector<std::shared_ptr<Bastion>> all;
    {
        auto& r = registry();
        std::scoped_lock lock(r.mutex);
        all = r.live;
    }
    for (const auto& b : all) {
        if (b->jump().target != jump) continue;
        if (auto kept = b->kept()) {
            kept->remembered = true; // no login is made for whoever gets it
            kept->from = budget::From::jump_host;
            return kept;
        }
    }
    return std::nullopt;
}

// Hands `request` to the login of `jump` for host:port: the one the registry holds, else a new one
// with the request queued before its thread starts, so a new login never ends (its linger) or
// fails before its first request is in. Throws a refusal kept, or the login failure a request that
// came during that login gets (the caller still owns the pair then).
std::shared_ptr<Bastion> submit_to(const ssh::Jump& jump, std::string_view host, int port,
                                   const std::shared_ptr<Request>& request, const std::stop_token& stop) {
    auto& r = registry();
    for (;;) {
        if (auto kept = kept_for(jump.target)) throw *kept;
        if (auto b = find_live(jump, host, port)) {
            if (b->submit(request)) return b;
            if (auto failed = b->login_failure()) throw *failed;
            drop_from_registry(b); // its linger ended, or its login was lost: a new one
            continue;
        }
        Pair wake = make_pair(); // outside the lock: it waits on sockets
        std::shared_ptr<Bastion> first;
        {
            std::scoped_lock lock(r.mutex);
            if (std::ranges::none_of(r.live, [&](const auto& b) { return b->serves(jump.target, host, port); })) {
                // Another server's first login of this jump host under way while none is up yet: its
                // outcome first, so that servers starting together try a refused login once, not
                // once each (3.3, decision 7). Once one is up the login works: the others log in at
                // once, not one after another. Looked at under the lock: two of them never both log
                // in while none is up.
                const auto of_jump = [&](const auto& b) { return b->jump().target == jump.target; };
                const bool working = std::ranges::any_of(r.live, [&](const auto& b) { return of_jump(b) && b->up(); });
                const auto it = working ? r.live.end() : std::ranges::find_if(r.live, [&](const auto& b) {
                    return of_jump(b) && b->logging_in();
                });
                if (it == r.live.end()) {
                    auto b = std::make_shared<Bastion>(jump, host, port, r.options, wake);
                    if (!b->submit(request)) continue; // never: a new one takes it
                    r.live.push_back(b);
                    b->start();
                    return b;
                }
                first = *it;
            }
        }
        close_socket(wake.conn_end);
        close_socket(wake.pump_end);
        if (first) first->await_login(stop);
    }
}

// A bastion ending: out of the registry unless its refused login is kept; its thread joined later
// (also when stop_all, a request or forget_failure took it out of the registry already).
void retire(Bastion* b, bool keep) {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    if (std::ranges::none_of(r.ended, [&](const auto& p) { return p.get() == b; })) {
        r.ended.push_back(b->shared_from_this());
    }
    const auto it = std::ranges::find_if(r.live, [&](const auto& p) { return p.get() == b; });
    if (it != r.live.end() && !keep) r.live.erase(it);
}

// A bastion that stopped taking requests leaves the registry (a request then makes a new one).
void drop_from_registry(const std::shared_ptr<Bastion>& b) {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    const auto it = std::ranges::find(r.live, b);
    if (it == r.live.end()) return;
    if (std::ranges::find(r.ended, b) == r.ended.end()) r.ended.push_back(b);
    r.live.erase(it);
}

// ---- tunnels -----------------------------------------------------------------------------------

std::uintptr_t tunnel_for(const ssh::Jump& jump, std::string_view host, int port, milliseconds connect_timeout,
                          const std::stop_token& stop) {
    if (ssh::connections_closing()) throw ssh::closing_error();
    if (const auto bad = onward_problem(jump, host, port)) throw ssh::Error(budget::Failure::fatal, *bad);
    reap();
    for (int attempt = 0;; ++attempt) {
        // A refusal kept costs no pair.
        if (auto kept = kept_for(jump.target)) throw *kept;
        Pair pair = make_pair();
        auto r = std::make_shared<Request>();
        r->conn_end = pair.conn_end;
        r->pump_end = pair.pump_end;
        r->host = std::string(host);
        r->port = port;
        r->message = open_message(host, port);
        r->connect_timeout = connect_timeout;
        r->queued = Clock::now();
        const auto give_up = [&] {
            forget(pair.conn_end);
            close_socket(pair.conn_end);
        };
        std::shared_ptr<Bastion> b;
        try {
            {
                auto& reg = registry();
                std::scoped_lock lock(reg.ends_mutex);
                reg.ends[pair.conn_end] = r; // ended() asks it until forget()
            }
            b = submit_to(jump, host, port, r, stop); // the pump owns pump_end from here
        } catch (...) {
            close_socket(pair.pump_end);
            give_up();
            throw;
        }
        try {
            b->await(*r, stop);
        } catch (...) {
            give_up();
            throw;
        }
        if (r->state == Request::State::open) return pair.conn_end;
        give_up();
        // A login that was up before this request and was lost meanwhile may have been a stale
        // one: one more try, on a new login (which every such request shares).
        if (r->again && attempt == 0) {
            drop_from_registry(b);
            continue;
        }
        throw *r->error;
    }
}

} // namespace

std::uintptr_t tunnel(const ssh::Jump& jump, std::string_view host, int port, milliseconds connect_timeout,
                      const std::stop_token& stop) {
    try {
        return tunnel_for(jump, host, port, connect_timeout, stop);
    } catch (const ssh::Error& e) {
        // A login is shared by every request for host:port: its words name the server asking.
        if (e.problem.kind != ssh::Kind::host_key_untrusted) throw;
        ssh::Problem p = e.problem;
        p.what = untrusted_text(jump.name, jump.server);
        ssh::Error said(e.kind, std::move(p));
        said.step = e.step;
        throw said;
    }
}

Ended ended(std::uintptr_t conn_end) {
    auto& r = registry();
    std::scoped_lock lock(r.ends_mutex);
    const auto it = r.ends.find(conn_end);
    return it == r.ends.end() ? Ended::open : it->second->ended.load();
}

void forget(std::uintptr_t conn_end) {
    auto& r = registry();
    std::scoped_lock lock(r.ends_mutex);
    r.ends.erase(conn_end);
}

// The kept refusals `which` picks leave the registry. Such a login's thread has ended or is ending: it is
// among the ended ones at once, as in drop_from_registry, so that stop_all waits for it too.
template <typename Which>
static void drop_kept(Which which) {
    auto& r = registry();
    {
        std::scoped_lock lock(r.mutex);
        std::erase_if(r.live, [&](const std::shared_ptr<Bastion>& b) {
            if (!b->kept().has_value() || !which(*b)) return false;
            if (std::ranges::find(r.ended, b) == r.ended.end()) r.ended.push_back(b);
            return true;
        });
    }
    reap();
}

void forget_failure(const ssh::Target& jump) {
    ssh::forget_refusal(jump); // what its own pool, or a Test, was told too
    // Whichever server's request it came with (decision 7), it goes for every one.
    drop_kept([&](const Bastion& b) { return b.jump().target == jump; });
}

std::optional<ssh::Error> kept_failure(const ssh::Target& jump) { return kept_for(jump); }

void forget_failures() {
    drop_kept([](const Bastion&) { return true; });
}

void stop_all() {
    auto& r = registry();
    std::vector<std::shared_ptr<Bastion>> all;
    {
        std::scoped_lock lock(r.mutex);
        all = r.live;
        for (const auto& b : r.ended) {
            if (std::ranges::find(all, b) == all.end()) all.push_back(b);
        }
        r.live.clear();
        r.ended.clear();
    }
    for (const auto& b : all) b->stop();
    const auto until = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < until && !std::ranges::all_of(all, [](const auto& b) { return b->finished(); })) {
        std::this_thread::sleep_for(milliseconds(20));
    }
    // A login waiting for its answer looks at no flag: its socket is cut.
    if (!std::ranges::all_of(all, [](const auto& b) { return b->finished(); })) ssh::close_all_connections();
    for (const auto& b : all) b->join();
    // Each put itself among the ended ones as its thread ended (retire), after the lists were
    // emptied above: let go of here, their sockets with them.
    reap();
}

void set_options(Options options) {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    r.options = std::move(options);
}

Options options() {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    return r.options;
}

int running() { return threads_running.load(); }

int onlookers() {
    std::vector<std::shared_ptr<Bastion>> all;
    {
        auto& r = registry();
        std::scoped_lock lock(r.mutex);
        all = r.live;
    }
    int n = 0;
    for (const auto& b : all) n += b->onlookers();
    return n;
}

int logins_tried() { return logins_tried_.load(); }

void cut_logins() {
    auto& r = registry();
    std::vector<std::shared_ptr<Bastion>> all;
    {
        std::scoped_lock lock(r.mutex);
        all = r.live;
    }
    for (const auto& b : all) b->cut();
}

int logins() {
    auto& r = registry();
    std::scoped_lock lock(r.mutex);
    return static_cast<int>(r.live.size());
}

} // namespace grab::jump
