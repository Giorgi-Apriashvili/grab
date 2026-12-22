#pragma once

// Jump hosts (JUMPHOSTS.md): a server reached through another SSH server, in grab's own client.
// One login on the jump host per server behind it (decisions 3 and 7) carries every connection of
// the program to that server; a server that never answers holds up only its own connections. A
// pump thread owns that login's libssh2 session and copies bytes between each
// connection's direct-tcpip channel (RFC 4254 7.2) and one end of a checked loopback socket pair
// (3.2); the server's Connection gets the other end, a real socket, so nothing above connect_tcp
// changes and close_all_connections cuts it as any other. The jump host forwards encrypted bytes
// only: the server's own SSH session runs end to end inside the channel.
//
// Threads: the jump host's session is only ever touched by its pump thread (a debug assertion
// checks every libssh2 call on it); requests come from any thread through a queue and a wake pair.
// The registry of jump-host logins lives for the whole program and is stopped explicitly
// (stop_all: App::close after close_all_connections, the end of the command line's main), never by
// a static destructor.

#include "ssh.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace grab::jump {

// ---- the loopback pair (3.2) -------------------------------------------------------------------

inline constexpr std::uintptr_t no_socket = ~std::uintptr_t{0};

// (Not near and far: Windows' headers define those as macros.)
struct Pair {
    std::uintptr_t conn_end = no_socket; // the server's Connection's end (blocking)
    std::uintptr_t pump_end = no_socket; // the pump's end (non-blocking)
};

// Two connected TCP sockets on 127.0.0.1 (Windows has no socketpair), as curl's lib/socketpair.c
// makes them: a listener on 127.0.0.1 port 0 (SO_EXCLUSIVEADDRUSE, a backlog of 1), a connect, an
// accept, then two checks: the accepted peer is that very socket (its address and port are the
// connecting socket's own), and 16 random bytes sent on one end arrive on the other. The listener
// is closed at once, so no port stays open. A stranger who connected first fails the check: its
// connection is closed and the pair made again (3 tries). Both ends are tracked from their creation
// (close_all_connections cuts them), with TCP_NODELAY. Throws ssh::Error: other when no pair could
// be made, closing_error once the program is closing. `before_connect` (tests): called on each try
// with the listening port and the try's number (1-3), before grab connects to it.
[[nodiscard]] Pair make_pair(const std::function<void(int port, int attempt)>& before_connect = {});

// ---- the jump host's session as the pump drives it (3.3) ----------------------------------------

// What a call did: done; again (nothing changed: call it again later); failed.
enum class Io { done, again, failed };
using ChannelId = std::uintptr_t; // 0: none

struct Opened {
    Io io = Io::again;
    ChannelId channel = 0; // when done
    // When failed: what the jump host answered ("Channel open failure (connect failed)"); empty
    // when the link itself failed.
    std::string refusal;
};

// A logged-in jump host: libssh2's session over its socket (grab's own), or an in-memory one in
// tests. Called from the pump's thread only. Calls that send (all but socket, received, lost,
// wants_write, backlogged, flush, holding, readable and eof) follow libssh2's rule for a
// non-blocking session: once one answered `again` while holding() is true, the session keeps a
// half-sent packet and answers `again` to every other one until that same call is made again with
// the same arguments (transport.c's transport_send_existing); the pump does so before any other.
class Session {
public:
    Session() = default;
    virtual ~Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // The socket the pump waits on for the jump host's traffic.
    [[nodiscard]] virtual std::uintptr_t socket() const = 0;
    // Bytes taken off that socket so far: the jump host's traffic, which keepalives wait for.
    [[nodiscard]] virtual std::uint64_t received() const = 0;
    // The link is gone: the jump host closed it, a send or a read failed.
    [[nodiscard]] virtual bool lost() const = 0;
    // The jump host ended the login itself, with this (for the log).
    [[nodiscard]] virtual std::optional<ssh::Disconnect> ended() const { return std::nullopt; }
    // Bytes wait for the socket to take them: the pump waits for it to be writable.
    [[nodiscard]] virtual bool wants_write() const = 0;
    // So many wait that no channel's data is added now: what the session holds stays bounded.
    [[nodiscard]] virtual bool backlogged() const = 0;
    // Sends what waits, as much as the socket takes now.
    virtual Io flush() = 0;
    // The last call that sent answered `again` and keeps a half-sent packet (see above).
    [[nodiscard]] virtual bool holding() const = 0;

    // Takes in what the socket brought, for every channel (the pump then drains each one with
    // room); `again` when there is no channel to read with.
    virtual Io read_in() = 0;
    // Starts, or goes on with, the one channel open under way: a direct-tcpip channel offering
    // `window`, `message` (open_message) left as it is until the open ends.
    virtual Opened open(std::span<const char> message, std::uint32_t window) = 0;
    // Hands the channel at most `bytes` (never empty): `taken` once done. After `again` the same
    // bytes, at the same place, go again.
    virtual Io write(ChannelId channel, std::span<const char> bytes, std::size_t& taken) = 0;
    // What the channel holds, at most `into`'s size: `got` once done (0: nothing now). May answer
    // `again` while readable (libssh2: the channel's window adjust waits for a key exchange to
    // end): the pump then waits for the jump host's traffic rather than call it again at once.
    virtual Io read(ChannelId channel, std::span<char> into, std::size_t& got) = 0;
    // The session holds bytes for the channel (read would get some).
    [[nodiscard]] virtual bool readable(ChannelId channel) = 0;
    // The jump host sent the channel's EOF or close, and every byte before it was read.
    [[nodiscard]] virtual bool eof(ChannelId channel) = 0;
    virtual Io send_eof(ChannelId channel) = 0;
    // Closes the channel (our EOF and close, then the jump host's close) and frees it: done once
    // it is gone.
    virtual Io free(ChannelId channel) = 0;
    // A keepalive that wants an answer (the jump host's answer is traffic).
    virtual Io keepalive() = 0;
};

// The channel open's message (RFC 4254 7.2, as channel.c's channel_direct_tcpip builds it): the
// server's host as written and its port, then the originator, the constant 127.0.0.1 port 65535
// (what OpenSSH's -W sends), never this PC's address.
[[nodiscard]] std::string open_message(std::string_view host, int port);

// The window each tunnel's channel offers (section 2: 8 MiB, chosen by arithmetic: about 80 MiB/s
// per connection at 100 ms, and a stalled one holds at most that much) and each tunnel's buffer
// each way. More than max_tunnels tunnels at once wait for a place.
inline constexpr std::uint32_t window = 8 * 1024 * 1024;
inline constexpr std::size_t buffer_size = std::size_t{256} * 1024;
inline constexpr std::size_t max_tunnels = 256;
// A channel open the jump host didn't answer while libssh2 waited (Opened::refusal): only that
// open failed, never the login.
inline constexpr std::string_view open_not_answered = "Channel open not answered";

// ---- texts (3.13) ----------------------------------------------------------------------------------

// The jump host's refusal of a channel to host:port, as libssh2 keeps it ("Channel open failure
// (connect failed)"), in grab's words and kind (3.6): administratively prohibited and unknown
// channel type fatal, connect failed and not answered (open_not_answered) other, resource shortage
// refused (proxied other).
[[nodiscard]] ssh::Error open_refused(const ssh::Jump& jump, std::string_view host, int port,
                                      std::string_view refusal);
// The jump host's own login failing, in grab's words, with its Problem (stage, kind and hint; the field is
// the form's "jump"): its host key not trusted or changed and its login refused fatal, turned away before
// the login other (never a cap of the server behind it), anything else as it came, said to be the jump
// host's: "the jump host Main: gate.example didn't accept this user name and password".
[[nodiscard]] ssh::Error login_failed(const ssh::Jump& jump, const ssh::Error& error);
// "the connection to the jump host Main was lost".
[[nodiscard]] std::string lost_text(const ssh::Jump& jump);
// The jump host's host key not trusted yet (3.13), for the server going through it: "[Box] goes
// through Main, whose host key isn't trusted yet: trust Main first (Trust on Main's card, or grab
// server trust Main)"; with no server named, "the jump host Main's host key isn't trusted yet: ...".
[[nodiscard]] std::string untrusted_text(std::string_view jump, std::string_view server);
// Why host:port can't be asked of the jump host at all (an address with a zone, an empty name or
// one with spaces or control characters, a port out of range), checked before anything is made;
// nothing when it can be.
[[nodiscard]] std::optional<std::string> onward_problem(const ssh::Jump& jump, std::string_view host, int port);

// ---- tunnels -----------------------------------------------------------------------------------

// A connected socket to host:port through `jump` (a pair's conn_end): the program's one login on
// the jump host for host:port (decision 7; made by the first request, which those coming meanwhile
// wait for; kept after the last tunnel for the linger) opens a direct-tcpip channel to host:port,
// one open at a time, and its pump copies the pair's pump_end to and from it. An open to another
// server goes through a login of its own, so one that never answers holds up no other server's;
// that login waits for another server's first login only while none of that jump host is up yet, so
// servers starting together try a refused login once; once one is up the others log in at once.
// `connect_timeout` covers the onward hop, from the moment the jump host's login is ready until the
// channel is open (0: no limit). Throws ssh::Error (3.6, 3.13): the jump host's own login failing
// (a fatal one kept until forget_failure: every request, for any server behind it, gets it without
// a new login; an untrusted host key named for `jump.server`), the channel refused, not answered in
// time, the login lost (a request on a login that was up before it is tried once more on a new
// one), closing_error once the program is closing, cancelled_error at once on `stop`: what was opened for
// it is closed, and a jump host's login nobody else waits for is given up within a quarter of a second
// while that host is still being reached, else goes on for the next request. An address with a zone is
// refused.
[[nodiscard]] std::uintptr_t tunnel(const ssh::Jump& jump, std::string_view host, int port,
                                    std::chrono::milliseconds connect_timeout, const std::stop_token& stop = {});

// Why the tunnel whose conn_end is `conn_end` ended: open (not yet, or not a tunnel), closed (its
// channel closed: the server, the jump host or the Connection ended it), lost (the jump host's
// login was lost: Connection::open says so rather than "closed before the banner"), quit (grab is
// closing, or stop_all).
enum class Ended { open, closed, lost, quit };
[[nodiscard]] Ended ended(std::uintptr_t conn_end);
// The Connection closes `conn_end`: what was kept for it goes.
void forget(std::uintptr_t conn_end);

// A Test, Trust or save of the jump host or of a server through it, or a click (a Retry, Browse's
// refresh) on such a server: a login of `jump` refused
// before (kept, see tunnel) is tried again by the next request. forget_failures: every one.
void forget_failure(const ssh::Target& jump);
void forget_failures();
// The refused login of `jump` kept now (see tunnel), as a request gets it (Error::remembered);
// nullopt: none.
[[nodiscard]] std::optional<ssh::Error> kept_failure(const ssh::Target& jump);

// Stops every jump-host login now and joins its thread: tunnels end, nothing lingers (a command's
// end never waits for the linger), a login still reaching the jump host given up. One that doesn't end
// within 3 s (its login's answer awaited) is cut with close_all_connections. Called explicitly where the
// program ends.
void stop_all();

// ---- for tests -----------------------------------------------------------------------------------

struct Options {
    // How long a login stays with no tunnel (Trust's handshakes come one after another; a pool's
    // retries wait up to 8 s).
    std::chrono::milliseconds linger{30'000};
    // A keepalive once the jump host has sent nothing for this long, with nothing pending; nothing
    // for dead_after is a dead link (grab's command rule, ssh.hpp's ExecOptions).
    std::chrono::milliseconds keepalive{15'000};
    std::chrono::milliseconds dead_after{45'000};
    // Pauses before each new try of a login the jump host turned away (Pool's).
    std::vector<std::chrono::milliseconds> retry_refused{
        std::chrono::milliseconds{500}, std::chrono::seconds{1}, std::chrono::seconds{2}, std::chrono::seconds{4},
        std::chrono::seconds{8}};
    // Logs in to the jump host, on the pump's thread: grab's own client when empty.
    std::function<std::unique_ptr<Session>(const ssh::Jump&)> log_in;
};
// Taken by every jump-host login made after (tests set them, then set them back).
void set_options(Options options);
[[nodiscard]] Options options();
// Pump threads that haven't ended yet.
[[nodiscard]] int running();
// Jump-host logins the registry holds now (working, lingering, or a refusal kept).
[[nodiscard]] int logins();
// Jump-host logins tried since the program started (each try, refused ones too).
[[nodiscard]] int logins_tried();
// Requests that wait for another server's first login of the same jump host (for tests).
[[nodiscard]] int onlookers();
// Cuts every jump-host login's link now (its socket shut down), as a network that drops it would
// (the live checks' "login cut mid-transfer").
void cut_logins();

} // namespace grab::jump
