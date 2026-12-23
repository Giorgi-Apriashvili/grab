#include "ssh.hpp"

#include "conn_budget.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "key_file.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "login_turn.hpp"
#include "proxy.hpp"
#include "ssh_agent.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep
#include <ws2tcpip.h> // IWYU pragma: keep
// Whether this PC has a network (online; winsock2.h and ws2tcpip.h have the types these need).
#include <ifdef.h>
#include <iphlpapi.h> // IWYU pragma: keep
#include <ipifcons.h>
#include <iptypes.h>
#include <ws2ipdef.h>
// HeadRead's overlapped receive (winsock2.h brings windows.h in first).
#include <ioapiset.h>
#include <minwindef.h>
#include <winerror.h>
#include <winnt.h>
#else
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <libssh2.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <format>
#include <ios>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace grab::ssh {

namespace {

#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t no_socket = INVALID_SOCKET;
void close_socket(socket_t s) { closesocket(s); }
int last_socket_error() { return WSAGetLastError(); }
#else
using socket_t = int;
constexpr socket_t no_socket = -1;
void close_socket(socket_t s) { ::close(s); }
int last_socket_error() { return errno; }
#endif

// The sockets of the connections open now, for close_all_connections, and whether the program is
// closing. A socket is in `open` from its creation until just before it is closed, so a cut never
// reaches a socket number the system has given out again since. `closed` holds the ones
// close_all_connections closed itself (Windows), which their threads then leave alone.
struct Sockets {
    std::mutex mutex;
    std::vector<socket_t> open;
    std::vector<socket_t> closed;
    std::atomic<bool> closing{false};
};

Sockets& sockets() {
    static Sockets s;
    return s;
}

bool closing() { return sockets().closing.load(); }

// `s` joins the open sockets; once the program is closing it is closed instead (false).
bool track(socket_t s) {
    auto& all = sockets();
    {
        std::scoped_lock lock(all.mutex);
        if (!all.closing) {
            all.open.push_back(s);
            return true;
        }
    }
    close_socket(s);
    return false;
}

// Closes `s`, which leaves the open sockets first; not when close_all_connections closed it already.
void close_tracked(socket_t s) {
    auto& all = sockets();
    {
        std::scoped_lock lock(all.mutex);
        if (auto at = std::ranges::find(all.closed, s); at != all.closed.end()) {
            all.closed.erase(at);
            return;
        }
        std::erase(all.open, s);
    }
    close_socket(s);
}

// Every wait of a connection being made looks at its Watch and at the program closing this often.
constexpr std::chrono::milliseconds slice{250};

// Whether nobody waits for a connection any more.
bool given_up(const std::stop_token& stop) { return closing() || stop.stop_requested(); }

// What such a wait then ends with.
void check_wanted(const std::stop_token& stop) {
    if (closing()) throw closing_error();
    if (stop.stop_requested()) throw cancelled_error();
}

void set_blocking(socket_t s, bool blocking) {
#ifdef _WIN32
    u_long nonblocking = blocking ? 0 : 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
#else
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK));
#endif
}

// How the tests reach the network in place of this PC's own (set_network).
struct NetworkHook {
    std::mutex mutex;
    std::shared_ptr<const Network> network = std::make_shared<const Network>();
};

NetworkHook& network_hook() {
    static NetworkHook h;
    return h;
}

std::shared_ptr<const Network> network() {
    auto& h = network_hook();
    std::scoped_lock lock(h.mutex);
    return h.network;
}

// One address a name has: as connect and bind take it, and as numbers.
struct Address {
    sockaddr_storage at{};
    socklen_t length = 0;
    std::string text;
    [[nodiscard]] int family() const { return at.ss_family; }
    [[nodiscard]] const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&at); }
};

// The addresses of `name` with `port` (0: to bind to), in the system's order; `error`: why there are
// none, in getaddrinfo's codes.
struct Addresses {
    int error = 0;
    std::vector<Address> all;
};

Addresses system_addresses(const std::string& name, int port, int flags) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = flags | (port == 0 ? AI_PASSIVE : 0);
    addrinfo* first = nullptr;
    Addresses out{.error = getaddrinfo(name.c_str(), std::to_string(port).c_str(), &hints, &first), .all = {}};
    for (const addrinfo* a = first; out.error == 0 && a != nullptr; a = a->ai_next) {
        if (a->ai_addrlen > sizeof(sockaddr_storage)) continue;
        Address one;
        std::memcpy(&one.at, a->ai_addr, a->ai_addrlen);
        one.length = static_cast<socklen_t>(a->ai_addrlen);
        std::array<char, 128> text{};
        if (getnameinfo(a->ai_addr, one.length, text.data(), static_cast<socklen_t>(text.size()), nullptr, 0,
                        NI_NUMERICHOST) == 0) {
            one.text = text.data();
        }
        out.all.push_back(std::move(one));
    }
    if (first != nullptr) freeaddrinfo(first);
    if (out.error == 0 && out.all.empty()) out.error = EAI_NONAME;
    return out;
}

#ifndef NDEBUG
// Debug builds, GRAB_TEST_LOOKUP=<name>[@<ms>]=<address>[,<address>...][;...]: that name's lookup in the
// live checks (a dead first address, a slow lookup), where the hosts file and this PC's DNS stay as they are.
std::optional<Network::Looked> test_lookup(const std::string& name) {
    const auto set = util::getenv_utf8("GRAB_TEST_LOOKUP");
    if (!set) return std::nullopt;
    for (const auto& one : util::split(*set, ';')) {
        const auto eq = one.find('=');
        if (eq == std::string::npos) continue;
        const std::string_view key = std::string_view(one).substr(0, eq);
        const auto at = key.find('@');
        if (key.substr(0, at) != name) continue;
        if (at != std::string_view::npos) {
            int ms = 0;
            std::from_chars(key.data() + at + 1, key.data() + key.size(), ms);
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
        return Network::Looked{.error = 0, .addresses = util::split(std::string_view(one).substr(eq + 1), ',')};
    }
    return std::nullopt;
}
#endif

Addresses ask_addresses(const Network& net, const std::string& name, int port) {
    auto told = net.look_up ? net.look_up(name) : std::nullopt;
#ifndef NDEBUG
    if (!told) told = test_lookup(name);
#endif
    if (!told) return system_addresses(name, port, 0);
    Addresses out{.error = told->error, .all = {}};
    for (const auto& text : told->addresses) {
        for (auto& a : system_addresses(text, port, AI_NUMERICHOST).all) out.all.push_back(std::move(a));
    }
    if (out.error == 0 && out.all.empty()) out.error = EAI_NONAME;
    return out;
}

// The addresses of `name`, looked up on a thread of its own: getaddrinfo can't be interrupted (up to
// about 12 s with a DNS that doesn't answer), so whoever gives up leaves that thread to end by itself,
// its answer thrown away. An address needs no lookup, nor a thread. Throws as check_wanted.
Addresses look_up(const std::shared_ptr<const Network>& net, const std::string& name, int port,
                  const std::stop_token& stop) {
    if (!net->look_up) {
        if (auto numeric = system_addresses(name, port, AI_NUMERICHOST); numeric.error == 0) return numeric;
    }
    struct Asked {
        std::mutex mutex;
        std::condition_variable answered;
        std::optional<Addresses> found;
    };
    const auto asked = std::make_shared<Asked>();
    try {
        std::thread([asked, net, name = std::string(name), port] {
            Addresses found{.error = EAI_FAIL, .all = {}};
            try {
                found = ask_addresses(*net, name, port);
            } catch (...) { // NOLINT(bugprone-empty-catch): no memory left: said as a lookup that failed
            }
            {
                std::scoped_lock lock(asked->mutex);
                asked->found = std::move(found);
            }
            asked->answered.notify_all();
        }).detach();
    } catch (const std::system_error&) {
        return ask_addresses(*net, name, port); // no thread to be had: waited out here
    }
    std::unique_lock lock(asked->mutex);
    while (!asked->answered.wait_for(lock, slice, [&] { return asked->found.has_value(); })) check_wanted(stop);
    return std::move(*asked->found);
}

// Whether this PC has a network: an adapter that is up with a gateway or a DNS server. Asked only once
// a name wasn't found, as Windows says "no such host" with nothing to ask too.
bool online(const Network& net) {
    if (net.online) return net.online();
#ifdef _WIN32
    constexpr ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                            GAA_FLAG_SKIP_FRIENDLY_NAME;
    std::vector<IP_ADAPTER_ADDRESSES> room;
    ULONG bytes = 32 * 1024;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; rc == ERROR_BUFFER_OVERFLOW && tries < 4; ++tries) {
        room.resize(bytes / sizeof(IP_ADAPTER_ADDRESSES) + 1);
        bytes = static_cast<ULONG>(room.size() * sizeof(IP_ADAPTER_ADDRESSES));
        rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, room.data(), &bytes);
    }
    if (rc == ERROR_NO_DATA) return false; // no adapter has an address
    if (rc != NO_ERROR) return true;       // not known: as the lookup said it
    // The addresses Windows gives every adapter without a DNS server of its own (fec0:0:0:ffff::1).
    const auto real_dns = [](const IP_ADAPTER_DNS_SERVER_ADDRESS* d) {
        const auto* at = reinterpret_cast<const sockaddr_in6*>(d->Address.lpSockaddr);
        return at->sin6_family != AF_INET6 || !IN6_IS_ADDR_SITELOCAL(&at->sin6_addr);
    };
    for (const auto* a = room.data(); a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (a->FirstGatewayAddress != nullptr) return true;
        for (const auto* d = a->FirstDnsServerAddress; d != nullptr; d = d->Next) {
            if (real_dns(d)) return true;
        }
    }
    return false;
#else
    return true;
#endif
}

// A time in ms as Winsock's select and libssh2 take it (32 bits): one longer than that is no limit
// (0) rather than one wrapped round to something short (parse_duration already maps these).
std::int32_t ms_or_none(std::chrono::milliseconds t) {
    const auto ms = t.count();
    return ms > 0 && ms <= std::numeric_limits<std::int32_t>::max() ? static_cast<std::int32_t>(ms) : 0;
}

#ifdef _WIN32
constexpr int connection_refused = WSAECONNREFUSED;
#else
constexpr int connection_refused = ECONNREFUSED;
#endif

// What `t`'s route can't do, before anything else (its pin, a lookup, a dial): a request its proxy
// or jump host can't take (a name with control characters, an address with a zone), or a route
// that can't be followed (a proxy and a jump host together, a bind beside a jump host: refused,
// never one of them ignored). Throws Error(fatal).
void check_route(const Target& t) {
    if (t.jump) {
        if (t.proxy.kind != proxy::Kind::none) {
            throw Error(budget::Failure::fatal,
                        std::format("{} has both a proxy and a jump host: choose one (a jump host's own proxy "
                                    "carries the first step)",
                                    t.host));
        }
        if (!t.bind.empty()) {
            throw Error(budget::Failure::fatal,
                        std::format("{} ({}): the connections leave this PC through the jump host {}: set bind "
                                    "on {} instead",
                                    t.bind, t.bind_from, t.jump->name, t.jump->name));
        }
        if (auto bad = jump::onward_problem(*t.jump, t.host, t.port)) throw Error(budget::Failure::fatal, *bad);
    } else if (t.proxy.kind != proxy::Kind::none) {
        if (auto bad = proxy::check_request(t.proxy, t.host, t.port)) throw Error(budget::Failure::fatal, *bad);
    }
}

using Deadline = std::chrono::steady_clock::time_point;

// What dialling one address came to: the connected socket (non-blocking, tracked), or the system's
// code (0: no answer by the deadline).
struct Dialled {
    socket_t socket = no_socket;
    int error = 0;
    bool bind_failed = false; // it can't connect from the bind address: `error`
};

// One address dialled, from `from` when it is set, until `until` at most (max: as long as the system
// tries). Throws as check_wanted, its socket closed.
Dialled dial(const Address& a, const Address* from, Deadline until, const std::stop_token& stop) {
    const socket_t c = ::socket(a.family(), SOCK_STREAM, IPPROTO_TCP);
    if (c == no_socket) return {.socket = no_socket, .error = last_socket_error()};
    if (!track(c)) throw closing_error();
    if (from != nullptr && ::bind(c, from->get(), from->length) != 0) {
        const int e = last_socket_error();
        close_tracked(c);
        return {.socket = no_socket, .error = e, .bind_failed = true};
    }
    set_blocking(c, false);
    if (::connect(c, a.get(), a.length) == 0) return {.socket = c};
    int e = last_socket_error();
#ifdef _WIN32
    const bool in_progress = e == WSAEWOULDBLOCK;
#else
    const bool in_progress = e == EINPROGRESS;
#endif
    if (in_progress) {
        // A slice at a time, so that neither Cancel nor the program closing waits out connect_timeout.
        // No limit: as long as the system tries. A refusal comes as an exception (Windows).
        int ready = 0;
        fd_set w;
        fd_set x;
        for (;;) {
            FD_ZERO(&w);
            FD_ZERO(&x);
            FD_SET(c, &w);
            FD_SET(c, &x);
            auto most = slice;
            if (until != Deadline::max()) {
                const auto left =
                    std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
                if (left.count() <= 0) break;
                most = std::min(most, left);
            }
            timeval tv{.tv_sec = 0, .tv_usec = static_cast<long>(most.count() * 1000)};
            ready = select(static_cast<int>(c + 1), nullptr, &w, &x, &tv);
            if (ready != 0 || given_up(stop)) break;
        }
        if (given_up(stop)) {
            close_tracked(c);
            check_wanted(stop);
        }
        e = ready < 0 ? last_socket_error() : 0;
        if (ready > 0) {
            int err = 0;
            socklen_t len = sizeof err;
            getsockopt(c, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            if (err == 0 && FD_ISSET(c, &w)) return {.socket = c};
            e = err;
        }
    }
    close_tracked(c);
    return {.socket = no_socket, .error = e};
}

// A TCP connection to host:port within `connect_timeout`, from the `bind` address when one is set
// (an address of the same family as the server's). Of several addresses, each but the last is waited
// for address_wait at most; the one in `answered`, when it is given, goes first (the one that took the
// scan's last connection: a dead one before it is waited for once) with all of the time, as it is known
// to work, and the one that takes this connection is put there. Through a proxy it is one to the proxy (only
// the proxy's name is looked up here: the proxy looks up the server's), which its handshake then
// turns into a tunnel to host:port, all within connect_timeout from the dial; `bind` is checked
// against the proxy's addresses. A proxy that fails fails it: nothing is tried directly.
// Through a jump host it is a tunnel's near end (JUMPHOSTS.md 3.1): nothing is looked up or dialled
// here for the server, whose name goes to the jump host as written; a jump host that fails fails it.
// `about`: the server, for the words of one that can't be reached (ssh_words.hpp). `watch`: whoever
// waits for it; every wait here ends with it (check_wanted).
socket_t connect_tcp(const Target& t, const About& about, const Watch& watch, std::string* answered = nullptr) {
    check_wanted(watch.stop);
    check_route(t);
    if (t.jump) {
        socket_t s = no_socket;
        try {
            s = static_cast<socket_t>(jump::tunnel(*t.jump, t.host, t.port, t.connect_timeout, watch.stop));
        } catch (Error& e) {
            // Turned away here is the jump host's own answer ("resource shortage"), never the
            // server's: its own login turned away is `other` already (jump::login_failed). Any
            // failure here is the jump host's, which jump.cpp remembers itself: a server's pool
            // doesn't hold it too (Pool::Remembered).
            e.from = budget::From::jump_host;
            throw;
        }
        if (t.send_buffer > 0) {
            setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&t.send_buffer), sizeof t.send_buffer);
        }
        return s;
    }
    const proxy::Proxy& via = t.proxy;
    const bool proxied = via.kind != proxy::Kind::none;
    const std::string proxy_at = proxied ? proxy::address(via.host, via.port) : std::string();
    const auto net = network();
    const Addresses found = look_up(net, proxied ? via.host : t.host, proxied ? via.port : t.port, watch.stop);
    if (found.error != 0) {
        if (proxied) throw about_field({budget::Failure::other, std::format("can't find the proxy {}", via.host)}, "proxy");
        throw Error(budget::Failure::other, lookup_problem(about, found.error, online(*net)));
    }
    Addresses local;
    if (!t.bind.empty()) {
        local = look_up(net, t.bind, 0, watch.stop);
        if (local.error != 0) {
            throw Error(budget::Failure::fatal,
                        std::format("can't find the address {} to connect from ({})", t.bind, t.bind_from));
        }
    }
    auto from_for = [&](const Address& a) -> const Address* {
        const auto it = std::ranges::find(local.all, a.family(), &Address::family);
        return it == local.all.end() ? nullptr : &*it;
    };
    std::vector<const Address*> to_try; // those the bind address can reach
    for (const Address& a : found.all) {
        if (local.all.empty() || from_for(a) != nullptr) to_try.push_back(&a);
    }
    if (to_try.empty()) {
        throw Error(budget::Failure::fatal,
                    std::format("{} ({}) and {} have no address of the same kind (IPv4, IPv6)", t.bind, t.bind_from,
                                proxied ? "the proxy " + via.host : t.host));
    }
    if (!proxied && answered != nullptr && !answered->empty()) {
        std::ranges::stable_partition(to_try, [&](const Address* a) { return a->text == *answered; });
    }
    const std::int32_t ms = ms_or_none(t.connect_timeout);
    // Through a proxy one deadline covers every address tried and the proxy's handshake.
    const auto dialled = std::chrono::steady_clock::now();
    std::vector<Attempt> tried;
    socket_t s = no_socket;
    for (std::size_t i = 0; i < to_try.size(); ++i) {
        check_wanted(watch.stop);
        const Address& a = *to_try[i];
        auto limit = std::chrono::milliseconds(ms); // 0: none
        const bool known = answered != nullptr && *answered == a.text;
        if (i + 1 < to_try.size() && !known && !proxied && (ms == 0 || limit > address_wait)) limit = address_wait;
        if (!proxied && to_try.size() > 1 && watch.trying) watch.trying(a.text);
        const auto began = std::chrono::steady_clock::now();
        if (const auto told = net->dial ? net->dial(a.text, proxied ? via.port : t.port, limit) : std::nullopt) {
            tried.push_back(Attempt{.address = a.text, .error = told->error, .waited = told->waited});
            continue;
        }
        const auto got =
            dial(a, from_for(a), limit.count() > 0 ? (proxied ? dialled : began) + limit : Deadline::max(), watch.stop);
        if (got.bind_failed) {
            throw Error(budget::Failure::fatal,
                        std::format("can't connect from {} ({}): error {}", t.bind, t.bind_from, got.error));
        }
        if (got.socket != no_socket) {
            s = got.socket;
            if (answered != nullptr) *answered = a.text;
            break;
        }
        auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
        if (limit.count() > 0) waited = std::min(waited, limit); // its whole time is said as that time, not a few ms more
        tried.push_back(Attempt{.address = a.text, .error = got.error, .waited = waited});
    }
    if (s == no_socket) {
        check_wanted(watch.stop);
        if (!proxied) {
            throw Error(budget::Failure::other, connect_problem(about, tried, refused_lately(t.host, t.port)));
        }
        const int failed_with = tried.empty() ? 0 : tried.back().error;
        if (!tried.empty() && failed_with == 0) {
            throw about_field({budget::Failure::other, std::format("the proxy {} didn't answer within {}", proxy_at,
                                                                   proxy::say_time(std::chrono::milliseconds(ms)))},
                              "proxy");
        }
        const std::string why = tried.empty() ? "no address" : std::format("connection failed ({})", failed_with);
        const std::string from = t.bind.empty() ? std::string() : std::format(" from {} ({})", t.bind, t.bind_from);
        const bool refused = failed_with == connection_refused;
        throw about_field({budget::Failure::other, std::format("can't reach the proxy {}{}: {}", proxy_at, from,
                                                               refused ? "connection refused (is it running?)" : why)},
                          refused ? "proxyPort" : "proxy");
    }
    if (!proxied) set_blocking(s, true); // a proxy's handshake runs non-blocking first
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    if (proxied) {
        // With connect_timeout off the handshake still gets the io timeout: the OS bounds a
        // direct dial and libssh2 the banner's wait, but nothing would bound a silent proxy.
        const std::int32_t handshake_ms = ms > 0 ? ms : ms_or_none(t.timeout);
        const proxy::Wait wait{.started = ms > 0 ? dialled : std::chrono::steady_clock::now(),
                               .limit = std::chrono::milliseconds(handshake_ms),
                               .cancelled = [&watch] { return given_up(watch.stop); }};
        try {
            if (via.kind == proxy::Kind::socks5) proxy::socks5_connect(s, via, t.host, t.port, wait);
            else proxy::http_connect(s, via, t.host, t.port, wait);
        } catch (Error& e) {
            close_tracked(s);
            check_wanted(watch.stop);
            // The proxy's own answer (SOCKS 02, HTTP 403 or 405, a close before it answered).
            if (e.kind == budget::Failure::refused) e.from = budget::From::proxy;
            // About the proxy, but for a server it couldn't reach.
            if (e.problem.field.empty() && e.problem.kind != Kind::not_reached_onward) e.problem.field = "proxy";
            throw;
        } catch (...) {
            close_tracked(s);
            check_wanted(watch.stop);
            throw;
        }
        set_blocking(s, true);
    }
    if (t.send_buffer > 0) {
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&t.send_buffer), sizeof t.send_buffer);
    }
    return s;
}

// Through a proxy, the tunnel closing before the server said a word: a server that is down looks
// like that when the proxy answers success before it connects, and so does one turning grab away
// (PROXIES.md 3.4, 3.8).
std::string closed_before_banner(const Target& t) {
    // Through a jump host: OpenSSH confirms a channel only once its own connect worked (3.6, 3.13).
    if (t.jump) {
        return std::format("{} connected onward, then the connection closed before {} said anything: is the server "
                           "up on port {}?",
                           t.jump->name, t.host, t.port);
    }
    return std::format("the proxy connected, then the connection closed before {} said anything: is the server up on "
                       "port {}?",
                       t.host, t.port);
}

// Until the server's hello is whole, the connection's bytes are read up to head_read at a time, and
// at most head_most of them kept (Connection::Wire).
constexpr std::size_t head_read = 4096;
constexpr std::size_t head_most = 8192;

// Whether `head` holds a whole hello: a line starting "SSH-" that ended. A line's leading CRs are
// skipped, as libssh2 skips them.
bool hello_in(std::string_view head) {
    for (std::size_t at = 0; at < head.size();) {
        const auto end = head.find('\n', at);
        if (end == std::string_view::npos) return false;
        if (const auto text = head.find_first_not_of('\r', at); text < end && head.substr(text).starts_with("SSH-")) {
            return true;
        }
        at = end + 1;
    }
    return false;
}

// The server's words before its hello, or before it closed without one, as plain text for messages
// and the log: the lines up to one starting "SSH-", printable ASCII only, a space between lines, at
// most 120 characters.
std::string words_before_hello(std::string_view head) {
    std::string out;
    for (std::size_t at = 0; at < head.size();) {
        const auto end = std::min(head.find('\n', at), head.size());
        const std::string_view line = head.substr(at, end - at);
        if (line.substr(std::min(line.find_first_not_of('\r'), line.size())).starts_with("SSH-")) break; // as hello_in
        std::string plain;
        for (const char c : line) {
            if (c >= ' ' && c < 0x7F) plain += c;
        }
        if (const auto words = util::trim(plain); !words.empty()) {
            if (!out.empty()) out += ' ';
            out += words;
        }
        at = end + 1;
    }
    if (out.size() > 120) out.resize(120);
    return out;
}

// Through a jump host, a tunnel whose jump-host login was lost (the pump says so, JUMPHOSTS.md 3.3):
// never "closed before the banner", whatever the handshake saw.
std::optional<Error> jump_lost(const Target& t, socket_t s) {
    if (!t.jump || jump::ended(static_cast<std::uintptr_t>(s)) != jump::Ended::lost) return std::nullopt;
    return Error(budget::Failure::other, jump::lost_text(*t.jump));
}

// libssh2's last error as a Problem's detail: "libssh2 -13: Failed getting banner".
std::string library_text(LIBSSH2_SESSION* s) {
    char* msg = nullptr;
    const int code = libssh2_session_last_error(s, &msg, nullptr, 0);
    return std::format("libssh2 {}: {}", code, msg && *msg ? msg : "no text");
}

std::string last_error(LIBSSH2_SESSION* s) {
    char* msg = nullptr;
    int code = libssh2_session_last_error(s, &msg, nullptr, 0);
    return msg && *msg ? std::string(msg) : std::format("libssh2 error {}", code);
}

// Why a call on a logged-in connection's session (whose abstract is its Wire) failed: the server's own words
// when it ended the connection, else libssh2's.
std::string why_failed(LIBSSH2_SESSION* s) {
    const auto* wire = static_cast<const Connection::Wire*>(*libssh2_session_abstract(s));
    return wire != nullptr && wire->ended ? ended_connection(*wire->ended) : last_error(s);
}

// libssh2's own words for its last error, as they are ("" for none): what key_failure and
// password_failure tell apart.
std::string last_message(LIBSSH2_SESSION* s) {
    char* msg = nullptr;
    libssh2_session_last_error(s, &msg, nullptr, 0);
    return msg ? std::string(msg) : std::string();
}

// An Error with its stage and kind.
Error with_problem(Error e, Stage stage, Kind kind) {
    e.problem = Problem{.stage = stage, .kind = kind};
    return e;
}

// The error of a login none of whose ways worked (ssh_words.hpp).
Error not_logged_in(const About& about, LoginFacts facts) {
    if (facts.ways.empty() && facts.here.empty()) facts.here.push_back(no_secret_problem(about));
    return login_error(about, std::make_shared<const LoginFacts>(std::move(facts)));
}

// Waits at most `most` (at most 1 s) for the socket to bring something, or to take what libssh2
// is blocked on sending (non-blocking mode).
void wait_socket(socket_t s, LIBSSH2_SESSION* session, std::chrono::milliseconds most) {
    fd_set r;
    fd_set w;
    FD_ZERO(&r);
    FD_ZERO(&w);
    FD_SET(s, &r);
    if (libssh2_session_block_directions(session) & LIBSSH2_SESSION_BLOCK_OUTBOUND) FD_SET(s, &w);
    auto ms = std::clamp<long long>(most.count(), 0, 1000);
    timeval tv{.tv_sec = static_cast<long>(ms / 1000), .tv_usec = static_cast<long>((ms % 1000) * 1000)};
    select(static_cast<int>(s + 1), &r, &w, nullptr, &tv);
}

// Ends the TCP connection under libssh2, so whatever it still sends or awaits fails at once.
void cut(socket_t s) {
#ifdef _WIN32
    ::shutdown(s, SD_BOTH);
#else
    ::shutdown(s, SHUT_RDWR);
#endif
}

// What a connection through a jump host says when its link fails because the jump host's login was
// lost (the pump says so, JUMPHOSTS.md 3.3): that loss, never the generic failure. Empty: directly.
struct JumpLoss {
    std::uintptr_t socket = ~std::uintptr_t{0};
    std::string text; // jump::lost_text
    [[nodiscard]] bool happened() const { return !text.empty() && jump::ended(socket) == jump::Ended::lost; }
};

// An SSH channel as the byte stream an sftp::Client reads and writes.
class ChannelStream : public sftp::Channel {
public:
    ChannelStream(LIBSSH2_SESSION* session, LIBSSH2_CHANNEL* channel, JumpLoss loss)
        : session_(session), channel_(channel), loss_(std::move(loss)) {}
    ~ChannelStream() override { libssh2_channel_free(channel_); }
    ChannelStream(const ChannelStream&) = delete;
    ChannelStream& operator=(const ChannelStream&) = delete;

    void write(std::string_view bytes) override {
        while (!bytes.empty()) {
            auto n = libssh2_channel_write(channel_, bytes.data(), bytes.size());
            if (n < 0) broken("sending to the server failed: " + why_failed(session_));
            bytes.remove_prefix(static_cast<std::size_t>(n));
        }
    }
    std::size_t read(std::span<char> buffer) override {
        auto n = libssh2_channel_read(channel_, buffer.data(), buffer.size());
        if (n < 0) broken("reading from the server failed: " + why_failed(session_));
        if (n == 0) broken("the server closed the SFTP channel");
        return static_cast<std::size_t>(n);
    }
    // What libssh2 took off the socket for this channel and holds (it reads whatever came while it
    // sends, and while a write waits for the server's window). Its stderr is thrown away as it
    // comes (open_sftp), so these are the SFTP stream's.
    bool readable() override {
        unsigned long queued = 0;
        libssh2_channel_window_read_ex(channel_, &queued, nullptr);
        return queued > 0;
    }

private:
    [[noreturn]] void broken(std::string what) const {
        if (loss_.happened()) throw sftp::Broken(loss_.text);
        throw sftp::Broken(std::move(what));
    }

    LIBSSH2_SESSION* session_;
    LIBSSH2_CHANNEL* channel_;
    JumpLoss loss_;
};

// The receive window offered per channel: more than the 64 READs of 255 KiB a connection keeps in
// flight (sftp.hpp), so the window never holds the server back.
constexpr unsigned window_size = 32 * 1024 * 1024;
// A command's: plenty for find's output, and little still on its way when a command is dropped
// (the drop reads it while it waits for the server's close).
constexpr unsigned command_window = 2 * 1024 * 1024;

// A command's channel on a libssh2 session, which is non-blocking while it lives.
class SshCommand final : public CommandChannel {
public:
    SshCommand(LIBSSH2_SESSION* session, socket_t socket, const std::atomic<std::uint64_t>& received, bool& dropped,
               JumpLoss loss)
        : session_(session), socket_(socket), received_(received), dropped_(dropped), loss_(std::move(loss)) {
        libssh2_session_set_blocking(session_, 0);
        libssh2_keepalive_config(session_, 1, 1); // with want_reply; 1 is libssh2's least, 2 s
    }
    ~SshCommand() override {
        if (channel_) drop(true); // left by an exception: the connection is done for
        // Keepalives off again: in blocking mode libssh2's waits would send one every 2 s and give
        // up after a second or two of silence instead of the session's timeout.
        libssh2_keepalive_config(session_, 0, 0);
        libssh2_session_set_blocking(session_, 1);
    }
    SshCommand(const SshCommand&) = delete;
    SshCommand& operator=(const SshCommand&) = delete;

    std::optional<bool> start(std::string_view command) override {
        if (!channel_) {
            channel_ = libssh2_channel_open_ex(session_, "session", 7, command_window, LIBSSH2_CHANNEL_PACKET_DEFAULT,
                                               nullptr, 0);
            if (!channel_) {
                int code = libssh2_session_last_errno(session_);
                if (code == LIBSSH2_ERROR_EAGAIN) return std::nullopt;
                if (code == LIBSSH2_ERROR_CHANNEL_FAILURE) { // the server refused the channel (MaxSessions 1)
                    refusal_ = last_error(session_);
                    return false;
                }
                fail("can't open a channel");
            }
        }
        int rc = libssh2_channel_process_startup(channel_, "exec", 4, command.data(),
                                                 static_cast<unsigned>(command.size()));
        if (rc == LIBSSH2_ERROR_EAGAIN) return std::nullopt;
        if (rc == LIBSSH2_ERROR_CHANNEL_REQUEST_DENIED) return false;
        if (rc != 0) fail("the server didn't run the command");
        ran_ = true;
        return true;
    }
    bool send_eof() override {
        int rc = libssh2_channel_send_eof(channel_);
        if (rc == LIBSSH2_ERROR_EAGAIN) return false;
        if (rc != 0) fail("ending the command's input failed");
        return true;
    }
    std::size_t read(bool err, std::span<char> buffer) override {
        auto n = libssh2_channel_read_ex(channel_, err ? SSH_EXTENDED_DATA_STDERR : 0, buffer.data(), buffer.size());
        if (n == LIBSSH2_ERROR_EAGAIN) return 0;
        if (n < 0) fail("reading the command's output failed");
        return static_cast<std::size_t>(n);
    }
    bool ended() override { return libssh2_channel_eof(channel_) != 0; }
    bool close() override {
        if (!channel_) return true; // refused at the open: there is nothing to close
        // Sends our close (0 at once on later calls), but returns after any one packet, which may
        // be a keepalive's answer. The server's close comes after the exit status (OpenSSH), so it
        // is awaited too; not after a refused exec request, which sent no EOF (wait_closed wants one).
        int rc = libssh2_channel_close(channel_);
        if (rc == LIBSSH2_ERROR_EAGAIN) return false;
        if (rc != 0) fail("closing the command's channel failed");
        if (ran_) {
            rc = libssh2_channel_wait_closed(channel_);
            if (rc == LIBSSH2_ERROR_EAGAIN) return false;
            if (rc != 0) fail("closing the command's channel failed");
        }
        char* name = nullptr;
        std::size_t len = 0;
        libssh2_channel_get_exit_signal(channel_, &name, &len, nullptr, nullptr, nullptr, nullptr);
        if (name) {
            signal_.assign(name, len);
            libssh2_free(session_, name);
        }
        // libssh2 says 0 when no status came: -1 then.
        status_ = signal_.empty() && libssh2_channel_has_exit_status(channel_) != 0
                      ? libssh2_channel_get_exit_status(channel_)
                      : -1;
        libssh2_channel_free(channel_); // closed both ways, or refused (a late close is ignored)
        channel_ = nullptr;
        return true;
    }
    int exit_status() override { return status_; }
    std::string exit_signal() override { return signal_; }
    std::string refusal() override { return refusal_; }
    void terminate() override {
        if (!channel_) return;
        auto until = Clock::now() + std::chrono::seconds(1);
        while (libssh2_channel_signal_ex(channel_, "TERM", 4) == LIBSSH2_ERROR_EAGAIN && Clock::now() < until)
            wait(std::chrono::milliseconds(100));
    }
    void drop(bool dead) override {
        dropped_ = true;
        if (dead) cut(socket_);
        if (!channel_) return; // still opening: it goes with the session
        // The server's close is awaited a little, reading what is still on its way; past that the
        // link is cut, so that the channel goes at once.
        auto until = Clock::now() + std::chrono::seconds(2);
        for (int after_cut = 0; libssh2_channel_free(channel_) == LIBSSH2_ERROR_EAGAIN && after_cut < 3;) {
            if (Clock::now() < until) {
                wait(std::chrono::milliseconds(100));
            } else {
                cut(socket_);
                ++after_cut;
            }
        }
        channel_ = nullptr; // freed, or else freed with the session
    }
    void keepalive() override {
        int next = 0;
        if (libssh2_keepalive_send(session_, &next) != 0) fail("sending a keepalive failed");
    }
    std::uint64_t received() override { return received_.load(std::memory_order_relaxed); }
    void wait(std::chrono::milliseconds most) override { wait_socket(socket_, session_, most); }

private:
    using Clock = std::chrono::steady_clock;
    // The link failed: the connection is dropped and cut, so that nothing waits on it.
    [[noreturn]] void fail(std::string_view what) {
        std::string why = loss_.happened() ? loss_.text : std::format("{}: {}", what, why_failed(session_));
        dropped_ = true;
        cut(socket_);
        throw Error(budget::Failure::other, why);
    }

    LIBSSH2_SESSION* session_;
    socket_t socket_;
    const std::atomic<std::uint64_t>& received_;
    bool& dropped_;
    JumpLoss loss_;
    LIBSSH2_CHANNEL* channel_ = nullptr;
    bool ran_ = false; // the server took the exec request
    int status_ = -1;
    std::string signal_;
    std::string refusal_;
};

} // namespace

std::string pinned_algorithms(std::string_view known_hosts_text, std::string_view host, int port) {
    std::string want = port == 22 ? std::string(host) : std::format("[{}]:{}", host, port);
    std::string out;
    std::istringstream lines{std::string(known_hosts_text)};
    std::string line;
    auto add = [&out](std::string_view algs) {
        if (out.find(algs) != std::string::npos) return;
        if (!out.empty()) out += ',';
        out += algs;
    };
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == '@') continue;
        std::istringstream fields(line);
        std::string hosts, type;
        fields >> hosts >> type;
        bool match = false;
        for (std::size_t b = 0; b <= hosts.size() && !match;) {
            std::size_t e = std::min(hosts.find(',', b), hosts.size());
            match = std::string_view(hosts).substr(b, e - b) == want;
            b = e + 1;
        }
        if (!match) continue;
        if (type == "ssh-ed25519" || type.starts_with("ecdsa-sha2-nistp")) add(type);
        else if (type == "ssh-rsa") add("rsa-sha2-512,rsa-sha2-256"); // the key, with SHA-2 signatures
    }
    return out;
}

// ---- host keys -------------------------------------------------------------------------------

std::string key_type(std::string_view blob) {
    if (blob.size() < 4) return {};
    std::size_t len = 0;
    for (int i = 0; i < 4; ++i) len = (len << 8) | static_cast<unsigned char>(blob[static_cast<std::size_t>(i)]);
    if (len == 0 || len > 64 || len > blob.size() - 4) return {};
    std::string type(blob.substr(4, len));
    const bool plain = std::ranges::all_of(type, [](char c) { return c > ' ' && c < 0x7F; });
    return plain ? type : std::string();
}

std::optional<std::string_view> take_string(std::string_view& in) {
    if (in.size() < 4) return std::nullopt;
    std::size_t len = 0;
    for (const char c : in.substr(0, 4)) len = (len << 8) | static_cast<unsigned char>(c);
    if (in.size() - 4 < len) return std::nullopt;
    const std::string_view out = in.substr(4, len);
    in.remove_prefix(4 + len);
    return out;
}

void start_library() {
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        libssh2_init(0);
    });
}

std::string fingerprint(std::string_view blob) {
    std::array<unsigned char, 32> digest{};
    unsigned int len = 0;
    EVP_Digest(blob.data(), blob.size(), digest.data(), &len, EVP_sha256(), nullptr);
    std::string hash = util::base64_encode(std::string_view(reinterpret_cast<const char*>(digest.data()), len));
    while (hash.ends_with('=')) hash.pop_back();
    return "SHA256:" + hash;
}

std::optional<HostKey> host_key(std::string_view blob) {
    std::string type = key_type(blob);
    if (type.empty()) return std::nullopt;
    return HostKey{.type = std::move(type), .key = util::base64_encode(blob), .fingerprint = fingerprint(blob)};
}

std::string known_host_line(std::string_view host, int port, const HostKey& key) {
    const std::string name = port == 22 ? std::string(host) : std::format("[{}]:{}", host, port);
    return std::format("{} {} {}", name, key.type, key.key);
}

namespace {

int knownhost_key_bit(std::string_view type) {
    if (type == "ssh-rsa") return LIBSSH2_KNOWNHOST_KEY_SSHRSA;
    if (type == "ecdsa-sha2-nistp256") return LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
    if (type == "ecdsa-sha2-nistp384") return LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
    if (type == "ecdsa-sha2-nistp521") return LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
    if (type == "ssh-ed25519") return LIBSSH2_KNOWNHOST_KEY_ED25519;
    return 0;
}

// check_known_host on a session's known-hosts store (libssh2 needs a session for one).
KnownHost check_known(LIBSSH2_SESSION* session, std::string_view text, std::string_view host, int port,
                      std::string_view blob) {
    const int keybit = knownhost_key_bit(key_type(blob));
    if (keybit == 0) return KnownHost::unknown;
    LIBSSH2_KNOWNHOSTS* known = libssh2_knownhost_init(session);
    if (!known) throw Error(budget::Failure::other, "can't check the host key");
    for (std::size_t start = 0; start < text.size();) {
        std::size_t end = std::min(text.find('\n', start), text.size());
        std::string line(text.substr(start, end - start));
        start = end + 1;
        if (line.ends_with('\r')) line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        // A line libssh2 can't read (a key type it doesn't know) holds nothing it could match.
        (void)libssh2_knownhost_readline(known, line.c_str(), line.size(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    }
    libssh2_knownhost* match = nullptr;
    const int check = libssh2_knownhost_checkp(known, std::string(host).c_str(), port, blob.data(), blob.size(),
                                               LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW | keybit, &match);
    libssh2_knownhost_free(known);
    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH) return KnownHost::match;
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) return KnownHost::mismatch;
    return KnownHost::unknown;
}

} // namespace

KnownHost check_known_host(std::string_view known_hosts_text, std::string_view host, int port, std::string_view blob) {
    start_library();
    LIBSSH2_SESSION* session = libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr);
    if (!session) throw Error(budget::Failure::other, "can't check the host key");
    try {
        const KnownHost known = check_known(session, known_hosts_text, host, port, blob);
        libssh2_session_free(session);
        return known;
    } catch (...) {
        libssh2_session_free(session);
        throw;
    }
}

#ifdef _WIN32
// One receive of up to head_read bytes, posted (overlapped) before it is needed, so that it is
// already waiting when the bytes come and a reset right behind them can't drop them first
// (LIMITS.md 3.3, 8): the connection's first is posted before grab's hello goes out (open), as a
// gate writes its words and resets as soon as that hello arrives. A select that woke and then a recv
// lost the words about once in 20; a receive posted after the hello was sent, about once in 200.
struct HeadRead {
    explicit HeadRead(socket_t s) : socket(s) {
        o.hEvent = WSACreateEvent();
        if (o.hEvent == WSA_INVALID_EVENT) return;
        WSABUF into{.len = static_cast<ULONG>(buffer.size()), .buf = buffer.data()};
        DWORD flags = 0;
        if (WSARecv(socket, &into, 1, &got, &flags, &o, nullptr) == 0) {
            state = State::done;
        } else if (const int e = WSAGetLastError(); e == WSA_IO_PENDING) {
            state = State::pending;
        } else {
            state = State::failed;
            error = e;
        }
    }
    ~HeadRead() {
        if (state == State::pending) {
            CancelIoEx(reinterpret_cast<HANDLE>(socket), &o);
            DWORD flags = 0;
            WSAGetOverlappedResult(socket, &o, &got, TRUE, &flags); // the buffer is in use until then
        }
        if (o.hEvent != WSA_INVALID_EVENT) WSACloseEvent(o.hEvent);
    }
    HeadRead(const HeadRead&) = delete;
    HeadRead& operator=(const HeadRead&) = delete;

    [[nodiscard]] bool taken() const { return state == State::taken; }
    // Its bytes into `into` (at most `size`; the rest of a read is libssh2's later, Head::piece):
    // what recv returns, -1 with the error in WSAGetLastError (WSAEWOULDBLOCK when it gave up at
    // `until`, once `stop` is requested, or as the program closes). One that couldn't be posted is a
    // plain recv.
    long long take(char* into, std::size_t size, std::chrono::steady_clock::time_point until, const std::stop_token& stop) {
        if (state == State::none) return ::recv(socket, into, static_cast<int>(size), 0);
        if (state == State::pending && !wait(until, stop)) return -1;
        if (state == State::failed) {
            state = State::taken;
            WSASetLastError(error);
            return -1;
        }
        state = State::taken;
        const std::size_t n = std::min<std::size_t>(got, size);
        std::memcpy(into, buffer.data(), n);
        return static_cast<long long>(n);
    }

private:
    // Until it completed (state done or failed); false when it gave up instead (cancelled).
    bool wait(std::chrono::steady_clock::time_point until, const std::stop_token& stop) {
        const bool limited = until != std::chrono::steady_clock::time_point::max();
        for (;;) {
            auto most = slice;
            if (limited) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
                most = std::clamp(left, std::chrono::milliseconds(0), most);
            }
            const bool came =
                WSAWaitForMultipleEvents(1, &o.hEvent, FALSE, static_cast<DWORD>(most.count()), FALSE) == WSA_WAIT_EVENT_0;
            const bool give_up = !came && (given_up(stop) || (limited && std::chrono::steady_clock::now() >= until));
            if (give_up) CancelIoEx(reinterpret_cast<HANDLE>(socket), &o);
            if (came || give_up) {
                // What ended it: its bytes, the server's close, a cut socket, or the cancel.
                DWORD flags = 0;
                if (WSAGetOverlappedResult(socket, &o, &got, TRUE, &flags)) {
                    state = State::done;
                    return true;
                }
                const int e = WSAGetLastError();
                state = State::failed;
                error = e;
                if (e != WSA_OPERATION_ABORTED) return true;
                state = State::taken;
                WSASetLastError(WSAEWOULDBLOCK);
                return false;
            }
        }
    }

    enum class State { none, pending, done, failed, taken };
    socket_t socket;
    WSAOVERLAPPED o{};
    std::array<char, head_read> buffer{};
    DWORD got = 0;
    State state = State::none;
    int error = 0;
};
#endif

// The keys of a login that are on this PC (a key file, the one kept in grab's store), each opened once to
// see that it can log in (key_file::look): before the connection when no cheaper way can, else at the login.
struct LoginKeys {
    [[nodiscard]] const key_file::Look& file(const Target& target) {
        if (!file_) file_ = key_file::look(target.key_file, target.key_passphrase);
        return *file_;
    }
    [[nodiscard]] const key_file::Look& stored(const Target& target) {
        if (!stored_) stored_ = key_file::look_in(target.key_pem, target.key_passphrase);
        return *stored_;
    }

private:
    std::optional<key_file::Look> file_;
    std::optional<key_file::Look> stored_;
};

namespace {

// Why the agent can't log in `target`: none answers, it holds no keys, or not the one the server uses.
std::optional<Problem> agent_problem(const Target& target, AgentKeys& agent) {
    const AgentStatus& held = agent.look();
    if (held.state == AgentStatus::State::unreachable) return agent_unreachable_problem(held.detail);
    if (!target.agent_key.empty()) {
        if (agent_offer(held.keys, target.agent_key, {}).keys.empty()) return agent_key_missing_problem(target.agent_key);
        return std::nullopt;
    }
    if (held.state == AgentStatus::State::keys) return std::nullopt;
    const auto found = key_file::find_keys(key_file::usual_folder());
    return agent_empty_problem(found.empty() ? std::filesystem::path() : found.front(), held.detail);
}

// Why `target`'s login can't work on this PC, whatever the server answers (5.9): no agent that holds a
// key, no key that opens, no password; nothing when one of its ways can (its cheap ones first: the agent
// is asked only when no other can). A server that uses one key of the agent's needs that one, whatever
// else it has. The error is the one the login itself would end with, its words and its Problem.
std::optional<Error> no_way_in(const Target& target, const About& about, AgentKeys& agent, LoginKeys& keys) {
    using enum key_file::State;
    const bool only_agent = target.agent && !target.agent_key.empty();
    if (!only_agent && (!target.password.empty() || (!target.key_pem.empty() && keys.stored(target).state == opens) ||
                        (!target.key_file.empty() && keys.file(target).state == opens))) {
        return std::nullopt;
    }
    LoginFacts none;
    if (target.agent) {
        auto why = agent_problem(target, agent);
        if (!why) return std::nullopt;
        none.here.push_back(std::move(*why));
    }
    if (!only_agent && !target.key_file.empty()) none.here.push_back(key_problem(about, target.key_file, keys.file(target)));
    if (!only_agent && !target.key_pem.empty()) none.here.push_back(stored_key_problem(about, keys.stored(target)));
    return not_logged_in(about, std::move(none));
}

} // namespace

// libssh2 callbacks reach the socket's Wire through the session's abstract pointer.
struct SessionAccess {
    static LIBSSH2_RECV_FUNC(recv) {
        auto& head = *static_cast<Connection::Wire*>(*abstract);
        // The rest of a read taken before the hello was whole, in order.
        if (head.given < head.piece.size()) {
            const std::size_t n = std::min(length, head.piece.size() - head.given);
            std::memcpy(buffer, head.piece.data() + head.given, n);
            head.given += n;
            head.heard = true;
            return static_cast<ssize_t>(n);
        }
        if (!head.done) {
            // libssh2 asks for the hello one byte at a time: one read, waiting as the bytes come,
            // takes all that came, so the words of a server that closes without reading grab's
            // hello are in before its reset. Past the session's time it is shake_hands' to give up.
            std::array<char, head_read> got{};
#ifdef _WIN32
            long long n = 0;
            if (std::chrono::steady_clock::now() >= head.until) {
                n = ::recv(static_cast<socket_t>(socket), got.data(), static_cast<int>(got.size()), flags);
            } else if (head.first != nullptr && !head.first->taken()) {
                n = head.first->take(got.data(), got.size(), head.until, head.stop); // posted before grab's hello went out
            } else {
                n = HeadRead(static_cast<socket_t>(socket)).take(got.data(), got.size(), head.until, head.stop);
            }
#else
            const auto n = ::recv(static_cast<socket_t>(socket), got.data(), got.size(), flags);
#endif
            if (n < 0) return head.failed();
            if (n == 0) {
                head.lost = true;
                return 0;
            }
            head.received.fetch_add(static_cast<std::uint64_t>(n), std::memory_order_relaxed);
            head.heard = true;
            const std::string_view piece(got.data(), static_cast<std::size_t>(n));
            head.kept.append(piece.substr(0, head_most - std::min(head_most, head.kept.size())));
            head.done = head.kept.size() >= head_most || hello_in(head.kept);
            head.piece.assign(piece);
            head.given = std::min(length, piece.size());
            std::memcpy(buffer, piece.data(), head.given);
            return static_cast<ssize_t>(head.given);
        }
        auto n = ::recv(static_cast<socket_t>(socket), static_cast<char*>(buffer), static_cast<int>(length), flags);
        if (n < 0) return head.failed();
        if (n == 0) head.lost = true; // the server closed the link
        head.received.fetch_add(static_cast<std::uint64_t>(n), std::memory_order_relaxed);
        head.heard = true;
        return n;
    }
    // libssh2's own send, but a failed one marks the link lost (a reset can fail a send before
    // any recv sees it).
    static LIBSSH2_SEND_FUNC(send) {
        static_cast<Connection::Wire*>(*abstract)->heard = false; // the server's answer is waited for next
        auto n = ::send(static_cast<socket_t>(socket), static_cast<const char*>(buffer), static_cast<int>(length),
                        flags);
        return n < 0 ? static_cast<Connection::Wire*>(*abstract)->failed() : n;
    }
    static LIBSSH2_USERAUTH_KBDINT_RESPONSE_FUNC(answer) {
        (void)name, (void)name_len, (void)instruction, (void)instruction_len;
        auto* self = static_cast<Connection::Wire*>(*abstract)->login;
        std::vector<Prompt> asked;
        for (int i = 0; i < num_prompts; ++i) {
            const auto* text = reinterpret_cast<const char*>(prompts[i].text);
            asked.push_back(Prompt{.text = std::string_view(text, prompts[i].length), .echo = prompts[i].echo != 0});
        }
        if (num_prompts > 0) ++self->kbdint_rounds_;
        // The password only where password_answers says; everything else gets an empty answer.
        const bool give = password_answers(self->kbdint_rounds_, asked);
        if (!give && num_prompts > 0 && !self->kbdint_more_) {
            self->kbdint_more_ = true;
            for (const auto& p : asked) self->kbdint_prompts_.emplace_back(p.text.substr(0, 4 * prompt_most)); // bytes
        }
        const std::string_view said = give ? std::string_view(self->password_) : std::string_view();
        for (int i = 0; i < num_prompts; ++i) {
            // libssh2 frees each answer with its allocator (malloc by default).
            auto* text = static_cast<char*>(std::malloc(said.size() + 1));
            if (!text) continue;
            if (!said.empty()) std::memcpy(text, said.data(), said.size());
            text[said.size()] = '\0';
            responses[i].text = text;
            responses[i].length = static_cast<unsigned int>(said.size());
        }
    }
    // The server wants a new password (it has expired). libssh2 says so (LIBSSH2_ERROR_PASSWORD_EXPIRED) only
    // when it asked for one and got none: without this callback it calls the password refused.
    static LIBSSH2_PASSWD_CHANGEREQ_FUNC(no_new_password) {
        (void)session, (void)abstract;
        *newpw = nullptr;
        *newpw_len = 0;
    }
    // The server ends the connection by itself, which libssh2 then calls lost; only here does it say why.
    static LIBSSH2_DISCONNECT_FUNC(ended) {
        (void)session, (void)language, (void)language_len;
        static_cast<Connection::Wire*>(*abstract)->ended = disconnect_of(reason, message, message_len);
    }
};

long long Connection::Wire::failed() {
    heard = false;
    const int e = last_socket_error();
#ifdef _WIN32
    if (e == WSAEWOULDBLOCK || e == WSAEINTR) return -EAGAIN;
    if (!lost) error = e; // what ended it first
    lost = true;
    return -EIO;
#else
    if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) return -EAGAIN;
    if (!lost) error = e; // what ended it first
    lost = true;
    return -e;
#endif
}

namespace {

// The handshake of `session`, whose abstract is `wire`, over socket `s`: grab's own callbacks in
// place, all of it within `timeout`, and the bytes before the server's hello kept (Wire::kept). As
// libssh2_session_handshake returns, but for LIBSSH2_ERROR_EAGAIN: given up (given_up). libssh2 waits
// for all of its time in one go, so the waiting is done here, a slice at a time.
int shake_hands(LIBSSH2_SESSION* session, socket_t s, Connection::Wire& wire, std::chrono::milliseconds timeout,
                const std::stop_token& stop) {
    libssh2_session_callback_set2(session, LIBSSH2_CALLBACK_RECV,
                                  reinterpret_cast<libssh2_cb_generic*>(&SessionAccess::recv));
    libssh2_session_callback_set2(session, LIBSSH2_CALLBACK_SEND,
                                  reinterpret_cast<libssh2_cb_generic*>(&SessionAccess::send));
    libssh2_session_callback_set2(session, LIBSSH2_CALLBACK_DISCONNECT,
                                  reinterpret_cast<libssh2_cb_generic*>(&SessionAccess::ended));
    libssh2_session_set_blocking(session, 0);
    libssh2_session_set_timeout(session, ms_or_none(timeout));
    // The reads before the hello wait for the session's time too, from here. The first is posted now,
    // before grab's hello goes out (HeadRead).
    if (const std::int32_t ms = ms_or_none(timeout); ms > 0) {
        wire.until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    }
    wire.stop = stop;
#ifdef _WIN32
    HeadRead first(s);
    wire.first = &first;
    struct Unhook {
        Connection::Wire& wire;
        ~Unhook() { wire.first = nullptr; }
    } const unhook{.wire = wire};
#endif
    int rc = LIBSSH2_ERROR_EAGAIN;
    while ((rc = libssh2_session_handshake(session, s)) == LIBSSH2_ERROR_EAGAIN && !given_up(stop)) {
        auto most = slice;
        if (wire.until != std::chrono::steady_clock::time_point::max()) {
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(wire.until - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                rc = libssh2_session_set_last_error(session, LIBSSH2_ERROR_TIMEOUT, "Timed out waiting on socket");
                break;
            }
            most = std::min(most, left);
        }
        wait_socket(s, session, most);
    }
    libssh2_session_set_blocking(session, 1);
    return rc;
}

// The algorithms grab offers beside the host key's (exposed in ssh.hpp).
void offer_algorithms(LIBSSH2_SESSION* session) {
    libssh2_session_method_pref(session, LIBSSH2_METHOD_KEX, std::string(kex_algorithms).c_str());
    libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_CS, std::string(cipher_algorithms).c_str());
    libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_SC, std::string(cipher_algorithms).c_str());
    libssh2_session_method_pref(session, LIBSSH2_METHOD_MAC_CS, std::string(mac_algorithms).c_str());
    libssh2_session_method_pref(session, LIBSSH2_METHOD_MAC_SC, std::string(mac_algorithms).c_str());
}

// Whether the server's hello came: also one libssh2 took that hello_in didn't make out.
bool hello_came(LIBSSH2_SESSION* session, const Connection::Wire& wire) {
    const char* banner = libssh2_session_banner_get(session);
    return hello_in(wire.kept) || (banner != nullptr && std::string_view(banner).starts_with("SSH-"));
}

// The words of a handshake that failed before the server's hello (ssh_words.hpp).
Problem no_hello(LIBSSH2_SESSION* session, const Connection::Wire& wire, const Target& t, const About& about) {
    const std::string library = library_text(session);
    return no_hello_problem(about,
                            NoHello{.head = wire.kept,
                                    .closed = wire.lost,
                                    .waited = std::chrono::milliseconds(ms_or_none(t.timeout)),
                                    .library = library,
                                    .error = wire.error},
                            routed(t) ? std::nullopt : refused_lately(t.host, t.port));
}

// One handshake that asks for the host key algorithms in `offer` and logs in to nothing: the blob
// of the key the server showed.
std::expected<std::string, ShakeError> read_host_key(const Target& t, const About& about, std::string_view offer,
                                                     const Watch& watch, std::string& answered) {
    const auto failed = [](std::string what, bool no_match = false) {
        return std::unexpected(ShakeError{.no_match = no_match, .lost = false, .problem = {.what = std::move(what)}});
    };
    socket_t s = no_socket;
    try {
        s = connect_tcp(t, about, watch, &answered);
    } catch (const Error& e) {
        return std::unexpected(ShakeError{.no_match = false, .lost = false, .problem = problem_of(e)});
    }
    Connection::Wire wire;
    LIBSSH2_SESSION* session = libssh2_session_init_ex(nullptr, nullptr, nullptr, &wire);
    std::expected<std::string, ShakeError> result = failed("can't start an SSH session");
    if (session) {
        offer_algorithms(session);
        std::size_t len = 0;
        int type = 0;
        if (libssh2_session_method_pref(session, LIBSSH2_METHOD_HOSTKEY, std::string(offer).c_str()) != 0) {
            result = failed(last_error(session));
        } else if (const int rc = shake_hands(session, s, wire, t.timeout, watch.stop); rc != 0) {
            if (const auto lost = jump_lost(t, s)) {
                // Through a jump host whose login was lost: that loss.
                result = failed(lost->what());
            } else if (wire.lost && routed(t) && wire.received.load(std::memory_order_relaxed) == 0) {
                // Through a proxy or a jump host, closed before the server's hello (a scan is the first
                // contact).
                result = std::unexpected(ShakeError{
                    .no_match = false, .lost = false, .problem = {.kind = Kind::not_reached_onward, .what = closed_before_banner(t)}});
            } else if (!hello_came(session, wire)) {
                result = std::unexpected(
                    ShakeError{.no_match = false, .lost = false, .problem = no_hello(session, wire, t, about)});
            } else {
                // No algorithm in common; with the same key exchanges and ciphers as the first
                // handshake, that is the host key types asked for. libssh2 says the same of a link that
                // ended meanwhile, so that is told apart as the login does (Connection::open).
                const bool no_match = rc == LIBSSH2_ERROR_KEX_FAILURE || rc == LIBSSH2_ERROR_METHOD_NOT_SUPPORTED;
                if (wire.lost || wire.ended) {
                    result = std::unexpected(
                        ShakeError{.no_match = no_match,
                                   .lost = true,
                                   .problem = handshake_closed_problem(about, wire.error, library_text(session), wire.ended)});
                } else {
                    result = failed(last_error(session), no_match);
                }
            }
        } else if (const char* key = libssh2_session_hostkey(session, &len, &type); key && len > 0) {
            result = std::string(key, len);
        } else {
            result = failed("the server showed no host key");
        }
        libssh2_session_disconnect(session, "grab has read the host key");
        libssh2_session_free(session);
    }
    if (t.jump) jump::forget(static_cast<std::uintptr_t>(s));
    close_tracked(s);
    if (!result) {
        const Kind why = result.error().problem.kind;
        result.error().turned_away = why == Kind::closed_early || why == Kind::turned_away;
    }
    if (!result && closing()) result = failed(std::string(closing_text));
    return result;
}

// `pause`, or until nobody waits any more.
void rest(std::chrono::milliseconds pause, const std::stop_token& stop) {
    std::mutex mutex;
    std::condition_variable_any woken;
    std::unique_lock lock(mutex);
    const auto until = std::chrono::steady_clock::now() + pause;
    while (!given_up(stop) && std::chrono::steady_clock::now() < until) {
        woken.wait_until(lock, stop, std::min(until, std::chrono::steady_clock::now() + slice), [] { return false; });
    }
}

} // namespace

std::expected<std::vector<HostKey>, Problem> scan_host_keys(const Shake& shake, std::string_view where,
                                                           const std::stop_token& stop,
                                                           std::span<const std::chrono::milliseconds> pauses) {
    const auto failed = [](std::string what, Kind kind = Kind::other) {
        return std::unexpected(Problem{.stage = Stage::reach, .kind = kind, .what = std::move(what)});
    };
    std::vector<std::string_view> left(scan_algorithms.begin(), scan_algorithms.end());
    std::vector<HostKey> keys;
    std::size_t again = 0; // the pauses spent, for the whole scan
    while (!left.empty()) {
        if (stop.stop_requested()) return failed("cancelled");
        std::string offer;
        for (const auto alg : left) offer += (offer.empty() ? "" : ",") + std::string(alg);
        auto blob = shake(offer);
        if (!blob) {
            if (stop.stop_requested()) return failed("cancelled");
            Problem& why = blob.error().problem;
            // The types left aren't the server's: every key it has of the others was read. Also when it
            // closed the link on it, as some servers do when no type agrees.
            if (blob.error().no_match && !keys.empty()) break;
            if (blob.error().no_match && !blob.error().lost) {
                return failed(std::format("{} has no host key grab can check (ssh-ed25519, ECDSA, or RSA with SHA-2 "
                                          "signatures), or only key exchanges too old for it: {}",
                                          where, why.what),
                              Kind::nothing_in_common);
            }
            // Turned away, as a server that is full or busy does for a moment: tried again, as a Test is.
            if (blob.error().turned_away && again < pauses.size()) {
                rest(pauses[again++], stop);
                continue;
            }
            // libssh2's own words, or a proxy's or jump host's about the server, say what failed only with this
            // before them; not a proxy that failed itself, whose words name it.
            const bool other = why.kind == Kind::other || why.kind == Kind::not_reached_onward;
            if (other && why.detail.empty() && !why.field.starts_with("proxy")) why.what = std::format("can't read the host keys of {}: {}", where, why.what);
            return std::unexpected(std::move(why));
        }
        auto key = host_key(*blob);
        if (!key) return failed(std::format("{} showed a host key grab can't read", where));
        // An RSA key answers both rsa-sha2 algorithms; a type that answers none of those asked
        // (or was found already) would never end the scan.
        auto covered = [&](std::string_view alg) {
            return key->type == "ssh-rsa" ? alg.starts_with("rsa-sha2-") : alg == key->type;
        };
        if (std::ranges::none_of(left, covered)) {
            return failed(std::format("{} showed a {} key when grab asked for {}", where, key->type, offer));
        }
        std::erase_if(left, covered);
        keys.push_back(std::move(*key));
    }
    return keys;
}

std::expected<std::vector<HostKey>, Problem> scan_host_keys(const std::string& host, int port, const Watch& watch,
                                                           const Reach& reach,
                                                           std::span<const std::chrono::milliseconds> pauses) {
    start_library();
    Target t; // with a login's own times
    t.host = host;
    t.port = port;
    if (reach.connect_timeout) t.connect_timeout = *reach.connect_timeout;
    if (reach.io_timeout) t.timeout = *reach.io_timeout;
    t.bind = reach.bind;
    t.bind_from = reach.bind_from;
    t.proxy = reach.proxy;
    t.jump = reach.jump;
    const About about{.server = reach.server, .user = reach.user, .host = host, .port = port};
    std::string answered; // the address of the server's that took the last connection
    const Shake shake = [&](std::string_view offer) { return read_host_key(t, about, offer, watch, answered); };
    return scan_host_keys(shake, named_at(about), watch.stop, pauses);
}

void set_network(Network network) {
    auto& h = network_hook();
    std::scoped_lock lock(h.mutex);
    h.network = std::make_shared<const Network>(std::move(network));
}

Error about_field(Error e, std::string_view field) {
    e.problem.field = field;
    return e;
}

std::optional<Problem> stuck_here(const Target& target, const About& about, const std::stop_token& stop) {
    start_library();
    const std::unique_ptr<LIBSSH2_SESSION, decltype(&libssh2_session_free)> session(
        libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr), &libssh2_session_free);
    if (!session) return std::nullopt; // the connection says so
    AgentKeys agent(session.get(), stop);
    LoginKeys keys;
    return no_way_in(target, about, agent, keys).transform([](const Error& e) { return problem_of(e); });
}

Problem problem_of(const Error& e) {
    Problem p = e.problem;
    if (p.what.empty()) p.what = e.what();
    return p;
}

Connection::Connection(const Target& target, std::string_view server, const Watch& watch, std::string_view edit) {
    start_library();
    try {
        open(target, server, watch, edit);
    } catch (...) {
        close(); // a constructor that throws gets no destructor
        // A login cut short by close_all_connections isn't the server turning grab away (no
        // connection limit is learned from it) nor a login refused.
        if (closing()) throw closing_error();
        throw;
    }
}

Connection::~Connection() { close(); }

void Connection::close() {
    if (session_) {
        // Made before the connection (open): one that never came has nobody to say it to.
        if (socket_ != ~std::uintptr_t{0}) libssh2_session_disconnect(session_, "grab is done");
        libssh2_session_free(session_);
        session_ = nullptr;
    }
    if (socket_ != ~std::uintptr_t{0}) {
        if (jumped_) jump::forget(socket_);
        close_tracked(static_cast<socket_t>(socket_));
        socket_ = ~std::uintptr_t{0};
    }
    std::ranges::fill(password_, '\0');
}

Connection::Released Connection::release() {
    Released out{.session = session_, .socket = socket_, .received = wire_.received.load(std::memory_order_relaxed)};
    session_ = nullptr;
    socket_ = ~std::uintptr_t{0};
    std::ranges::fill(password_, '\0');
    return out;
}

void Connection::open(const Target& target, std::string_view server, const Watch& watch, std::string_view edit) {
    auto started = std::chrono::steady_clock::now();
    const About about{.server = server,
                      .user = target.user,
                      .host = target.host,
                      .port = target.port,
                      .edit = edit,
                      .direct = !routed(target)};
    server_ = server;
    user_ = target.user;
    host_ = target.host;
    port_ = target.port;
    // The server's pin is checked before anything is dialled (JUMPHOSTS.md 3.1): a server grab
    // would refuse costs no TCP connection, and through a jump host no login there and no channel.
    // Only a route that can't be taken is said first. known_hosts is read here (libssh2's own
    // reader takes a narrow path), unless whoever connects brings its text (a login test before a save).
    check_route(target);
    std::string text;
    if (watch.known_hosts) text = *watch.known_hosts;
    else text = util::read_file_if_exists(target.known_hosts).value_or(std::nullopt).value_or(""); // (another grab may be writing it)
    std::string hostkeys = pinned_algorithms(text, target.host, target.port);
    if (hostkeys.empty()) {
        throw with_problem(Error(budget::Failure::fatal, std::format("{}'s host key isn't trusted yet", target.host),
                                 std::nullopt, LoginStep::host_key),
                           Stage::reach, Kind::host_key_untrusted);
    }
    password_ = target.password;
    wire_.login = this;
    session_ = libssh2_session_init_ex(nullptr, nullptr, nullptr, &wire_);
    if (!session_) fail(budget::Failure::other, "can't start an SSH session");
    // Beside the pin, whether a login way can work on this PC at all (ADD-SERVER.md 5.9): one that
    // can't would cost the server a connection that never logs in, each time it is asked. Through a
    // jump host nothing is dialled for it there either; the jump host's own login, a Connection too,
    // is checked the same way.
    AgentKeys agent(session_, watch.stop);
    LoginKeys keys;
    if (const auto why = no_way_in(target, about, agent, keys)) {
        check_wanted(watch.stop); // the agent's wait may have been cut short by it
        throw Error(*why);
    }
    if (watch.once) check_refused(target, about);
    jumped_ = static_cast<bool>(target.jump);
    if (target.jump) jump_lost_ = jump::lost_text(*target.jump);
    socket_ = static_cast<std::uintptr_t>(connect_tcp(target, about, watch));
    offer_algorithms(session_);
    if (libssh2_session_method_pref(session_, LIBSSH2_METHOD_HOSTKEY, hostkeys.c_str()) != 0) {
        Error e(budget::Failure::fatal, unsupported_key_problem(about, hostkeys, library_text(session_)));
        e.step = LoginStep::host_key;
        throw e;
    }

    if (int rc = shake_hands(session_, static_cast<socket_t>(socket_), wire_, target.timeout, watch.stop); rc != 0) {
        check_wanted(watch.stop);
        // A dropped or reset connection before the login is the server turning grab away
        // (MaxStartups, a full Storage Box); libssh2 reports a drop during the key exchange as a
        // key exchange failure, so the link's own state tells the two apart. Through a jump host
        // the pump says whether its login was lost meanwhile, which is that loss instead.
        const bool lost = wire_.lost || wire_.ended.has_value();
        if (lost) {
            if (auto gone = jump_lost(target, static_cast<socket_t>(socket_))) throw *gone;
        }
        // No common algorithm can't get better by trying again.
        bool hopeless = !lost && (rc == LIBSSH2_ERROR_KEX_FAILURE || rc == LIBSSH2_ERROR_METHOD_NOT_SUPPORTED);
        bool slow = rc == LIBSSH2_ERROR_TIMEOUT;
        const auto kind = hopeless ? budget::Failure::fatal : slow ? budget::Failure::other : budget::Failure::refused;
        const std::string what = "SSH handshake with " + target.host + " failed";
        const bool behind = lost && routed(target) && wire_.received.load(std::memory_order_relaxed) == 0;
        Error e = behind
                      ? Error(budget::Failure::refused, closed_before_banner(target), budget::Failure::other)
                  : !hello_came(session_, wire_) ? Error(kind, no_hello(session_, wire_, target, about))
                  // Closed after its hello: the server's doing, never "nothing in common", as libssh2 has it.
                  : lost ? Error(kind, handshake_closed_problem(about, wire_.error, library_text(session_), wire_.ended))
                         : failure(kind, what);
        if (behind) e.problem.kind = Kind::not_reached_onward; // (ssh -D answers success before it has reached the server)
        if (hopeless) {
            // Its keys may be of other kinds than the pinned ones, the only ones offered: the changed key's
            // advice (ADD-SERVER.md 5.4), though nothing here says it is that.
            e.problem = Problem{.stage = Stage::reach, .kind = Kind::nothing_in_common, .what = e.what(), .hint = other_keys_hint(about)};
        }
        // The server's words before it closed (OpenSSH's gate: "Not allowed at this time"), and
        // whether its hello had come, for the pool's rule (LIMITS.md 3.3).
        e.before_hello = !hello_in(wire_.kept);
        e.said = wire_.ended ? local::outside_text(wire_.ended->words, prompt_most) : words_before_hello(wire_.kept);
        e.ended = wire_.ended.has_value();
        throw e;
    }
    // The handshake is done: libssh2 took the hello, whatever hello_in made of it, so the reads go
    // straight to the socket from here (a hello it took that hello_in didn't would keep every read
    // waiting in the head's).
    wire_.done = true;
    wire_.kept = std::string();
    // The server's software, for the log and the pool's rule: printable ASCII, as words are kept.
    if (const char* banner = libssh2_session_banner_get(session_)) {
        for (const char* c = banner; *c != '\0' && hello_.size() < 120; ++c) {
            if (*c >= ' ' && *c < 0x7F) hello_ += *c;
        }
    }
    try {
        check_host_key(target, about, text);
        // The trusted key was met there. Keys that only a login test trusts so far say nothing of known_hosts'.
        if (!watch.known_hosts) key_check::forget_changed(target.host, target.port);
        // The last look: from here on what the server answers counts there, so it is waited for.
        check_wanted(watch.stop);
        std::optional<LoginTurn> turn;
        if (watch.once) turn.emplace(target, about, watch.stop);
        try {
            log_in(target, about, agent, keys, watch.stop);
        } catch (Error& e) {
            if (turn) turn->failed(e);
            throw;
        }
        if (turn) turn->worked();
    } catch (const Error& e) {
        // Through a jump host whose login went meanwhile: that loss, never a login refused (which
        // previews would keep).
        if (wire_.lost) {
            if (auto gone = jump_lost(target, static_cast<socket_t>(socket_))) throw *gone;
        }
        // On record for the whole run (refused_lately): a server that holds this PC's address off next
        // looks like one that is down.
        if (server_counted(e.problem.kind) && !e.remembered && !routed(target)) {
            note_refused_login(target.host, target.port, std::chrono::system_clock::now());
        }
        throw;
    }
    if (!routed(target)) forget_refused_login(target.host, target.port);
    login_time_ =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
}

void Connection::fail(budget::Failure kind, std::string_view what) const { throw failure(kind, what); }

Error Connection::failure(budget::Failure kind, std::string_view what) const {
    // A jump host's login lost meanwhile is the cause, whatever libssh2 says (3.13), as
    // ChannelStream and SshCommand say it: a channel or SFTP failing to start included.
    if (!jump_lost_.empty() && jump::ended(socket_) == jump::Ended::lost) return {budget::Failure::other, jump_lost_};
    return {kind, session_ ? std::format("{}: {}", what, why_failed(session_)) : std::string(what)};
}

void Connection::check_host_key(const Target& target, const About& about, std::string_view known_hosts_text) {
    std::size_t len = 0;
    int type = 0;
    const char* key = libssh2_session_hostkey(session_, &len, &type);
    switch (type) {
    case LIBSSH2_HOSTKEY_TYPE_RSA:
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:
    case LIBSSH2_HOSTKEY_TYPE_ED25519: break;
    default: {
        Error e(budget::Failure::fatal, unsupported_key_problem(about, {}));
        e.step = LoginStep::host_key;
        throw e;
    }
    }
    // known_hosts was read by open() (libssh2's own reader takes a narrow path), or brought by whoever connects.
    // What it showed is on record for the window's cards (key_check.hpp), whatever way it was reached.
    const std::string_view blob(key, len);
    switch (check_known(session_, known_hosts_text, target.host, target.port, blob)) {
    case KnownHost::match: return;
    case KnownHost::mismatch: {
        std::vector<HostKey> shown;
        if (auto k = host_key(blob)) shown.push_back(std::move(*k));
        key_check::note_changed(target.host, target.port, std::move(shown));
        Error e(budget::Failure::fatal, changed_key_problem(about));
        e.step = LoginStep::host_key;
        throw e;
    }
    case KnownHost::unknown: break;
    }
    throw with_problem(Error(budget::Failure::fatal, std::format("{}'s host key isn't trusted yet", target.host),
                             std::nullopt, LoginStep::host_key),
                       Stage::reach, Kind::host_key_untrusted);
}

bool server_counted(Kind kind) {
    switch (kind) {
    case Kind::password_refused:
    case Kind::password_expired:
    case Kind::more_than_password:
    case Kind::key_refused:
    case Kind::agent_keys_refused:
    case Kind::too_many_tries: return true;
    default: return false;
    }
}

bool about_host_key(Kind kind) { return kind == Kind::host_key_changed || kind == Kind::host_key_unsupported; }

bool held(const Problem& problem) {
    if (problem.stage == Stage::this_pc) return false;
    return problem.kind == Kind::no_password_method || about_host_key(problem.kind) || server_counted(problem.kind);
}

std::optional<Refused> refused_login(const Error& e) {
    if (!held(e.problem)) return std::nullopt;
    return Refused{.problem = e.problem,
                   .from = e.from,
                   .at = e.refused_at.value_or(std::chrono::system_clock::now()),
                   .what = e.what(),
                   .remembered = e.remembered};
}

Disconnect disconnect_of(int reason, const char* message, int length) {
    Disconnect d{.reason = reason, .words = {}};
    if (message != nullptr && length > 0) d.words.assign(message, std::min(static_cast<std::size_t>(length), disconnect_most));
    return d;
}

bool too_many(const Disconnect& d) { return util::to_lower(d.words).contains("too many authentication failures"); }

PasswordWay password_way(std::string_view methods) {
    bool interactive = false;
    for (const auto method : std::views::split(methods, ',')) {
        const std::string_view m(method.begin(), method.end());
        if (m == "password") return PasswordWay::password;
        if (m == "keyboard-interactive") interactive = true;
    }
    return interactive ? PasswordWay::keyboard_interactive : PasswordWay::none;
}

bool password_answers(int round, std::span<const Prompt> prompts) {
    return round == 1 && prompts.size() == 1 && !prompts.front().echo;
}

Kind key_failure(int rc, std::string_view message, bool agent) {
    // The server's no: to the key offered ("Username/PublicKey combination invalid"), or to the
    // signed request.
    const Kind refused = agent ? Kind::agent_keys_refused : Kind::key_refused;
    if (rc == LIBSSH2_ERROR_AUTHENTICATION_FAILED) return refused;
    // Decoded on this PC, nothing sent: not a key it reads, or (with OpenSSL 3) an encrypted PEM key
    // whose passphrase is wrong ("Wrong passphrase for private key").
    if (rc == LIBSSH2_ERROR_FILE || rc == LIBSSH2_ERROR_KEYFILE_AUTH_FAILED) return Kind::key_unusable;
    if (rc == LIBSSH2_ERROR_PUBLICKEY_UNVERIFIED) {
        // The server took the key and asked for its signature, which this PC didn't make: the agent
        // declined (locked, approval denied), or the key file's private half didn't open with its
        // passphrase. The server counts nothing for it.
        if (message == "Callback returned error" || message == "Callback did not return signature") {
            return agent ? Kind::agent_wont_sign : Kind::key_unusable;
        }
        if (message.starts_with("Invalid signature for supplied public key")) return refused;
    }
    return Kind::other; // the link failed meanwhile ("Waiting for USERAUTH response"), or another error
}

Kind password_failure(int rc, std::string_view message, bool keyboard_interactive, bool asked_more) {
    if (rc == LIBSSH2_ERROR_PASSWORD_EXPIRED) return Kind::password_expired;
    if (rc != LIBSSH2_ERROR_AUTHENTICATION_FAILED) return Kind::other; // the link failed meanwhile
    // keyboard-interactive says the same code when the link fails while it waits for the answer.
    if (keyboard_interactive && message.starts_with("Waiting for")) return Kind::other;
    return keyboard_interactive && asked_more ? Kind::more_than_password : Kind::password_refused;
}

// Tries what the target has, in rclone's order: ssh-agent's keys, the key file, the password. Once the server
// ended the connection, or the link went, nothing more is tried on it.
void Connection::log_in(const Target& target, const About& about, AgentKeys& agent, LoginKeys& keys,
                        const std::stop_token& stop) {
    const char* user = target.user.c_str();
    auto ulen = static_cast<unsigned>(target.user.size());
    LoginFacts facts;
    const auto over = [&] { return wire_.lost || wire_.ended.has_value(); };
    // A way the server had its say on. A try it answered by ending the login for too many of them, the first
    // one included (a MaxAuthTries of 1), was refused as one answered by a no.
    const auto answered = [&](LoginWay way, Kind refused) {
        if (way.kind == Kind::other && wire_.ended && too_many(*wire_.ended)) way.kind = refused;
        facts.ways.push_back(std::move(way));
    };
    const auto failed = [&] {
        facts.ended = wire_.ended;
        facts.lost = wire_.lost;
        facts.error = wire_.error;
        return not_logged_in(about, std::move(facts));
    };
    if (target.agent) {
        auto why = agent_problem(target, agent);
        if (!why && !agent.open()) why = agent_unreachable_problem(agent.look().detail); // it went between the look and now
        if (why) {
            check_wanted(stop);
            facts.here.push_back(std::move(*why));
            if (!target.agent_key.empty()) throw failed(); // nothing goes in that key's place
        } else {
            const auto& held = agent.look().keys;
            const Offer offer = agent_offer(held, target.agent_key, target.agent_key_file);
            if (!offer.note.empty()) {
                log::write("login", {about.server.empty() ? about.host : local::shown(about.server),
                                     login_said(target), route_said(target), offer.note});
            }
            LoginWay way{.kind = Kind::other, .with = LoginWay::With::agent, .holds = held.size()};
            if (!target.agent_key.empty()) way.only = LoginWay::Only::agent_key;
            else if (!target.agent_key_file.empty() && offer.note.empty()) way.only = LoginWay::Only::key_file;
            std::optional<std::size_t> not_signed; // one the server took, which the agent didn't sign
            bool refused = false;                  // the server said no to one of its keys
            for (const std::size_t i : offer.keys) {
                const int rc = agent.log_in(target.user, i, wire_.heard);
                if (rc == 0) {
                    agent.close();
                    return;
                }
                ++way.offered;
                way.key = held[i].comment.empty() ? held[i].fingerprint : held[i].comment;
                way.library = std::format("{} {}: {}", held[i].type, held[i].fingerprint, library_text(session_));
                const Kind k = key_failure(rc, last_message(session_), true);
                refused = refused || k == Kind::agent_keys_refused;
                if (k == Kind::agent_wont_sign) {
                    check_wanted(stop); // the wait for its signature was cut short
                    if (!not_signed) not_signed = i;
                }
                if (over()) break;
            }
            agent.close();
            // A key the server took and the agent didn't sign is this PC's: once it signs, it works. Unless the
            // server ended the login over it all: then that is what happened.
            if (not_signed && !(refused && over())) {
                facts.here.push_back(agent_wont_sign_problem(held[*not_signed], refused));
            } else {
                if (refused) way.kind = Kind::agent_keys_refused;
                answered(std::move(way), Kind::agent_keys_refused);
            }
        }
    }
    // Logs in with a key's text, libssh2 keeping nothing of it. The public half the look at it gave spares
    // decoding a protected key once more, unless the text is another by now.
    const auto with_key = [&](std::string_view text, const key_file::Look& look, LoginWay way, const auto& problem) {
        const std::string line = util::sha256_hex(text) == look.hash ? look.public_line : std::string();
        const char* passphrase = target.key_passphrase.empty() ? nullptr : target.key_passphrase.c_str();
        const int rc = libssh2_userauth_publickey_frommemory(session_, user, target.user.size(), line.empty() ? nullptr : line.data(),
                                                             line.size(), text.data(), text.size(), passphrase);
        if (rc == 0) return true;
        way.kind = key_failure(rc, last_message(session_), false);
        way.library = library_text(session_);
        if (way.kind == Kind::key_unusable) facts.here.push_back(problem(key_file::look_in(text, target.key_passphrase)));
        else answered(std::move(way), Kind::key_refused);
        return false;
    };
    if (!target.key_file.empty() && !over()) {
        const auto problem = [&](const key_file::Look& look) { return key_problem(about, target.key_file, look); };
        const auto& look = keys.file(target);
        if (look.state != key_file::State::opens) {
            facts.here.push_back(problem(look));
        } else if (const auto text = key_file::read(target.key_file); !text) { // it went since the look
            facts.here.push_back(problem(key_file::look(target.key_file, target.key_passphrase)));
        } else if (with_key(text->bytes, look,
                            {.with = LoginWay::With::key_file, .key = util::path_to_utf8(target.key_file.filename())}, problem)) {
            return;
        }
    }
    if (!target.key_pem.empty() && !over()) {
        const auto problem = [&](const key_file::Look& look) { return stored_key_problem(about, look); };
        const auto& look = keys.stored(target);
        if (look.state != key_file::State::opens) facts.here.push_back(problem(look));
        else if (with_key(target.key_pem, look, {.with = LoginWay::With::stored_key}, problem)) return;
    }
    if (!password_.empty() && !over()) {
        // Sent once (5.9): keyboard-interactive only where "password" isn't listed, not again after it. Asking
        // for the list is a login with nothing ("none"), which a server that wants none lets in.
        const char* listed = libssh2_userauth_list(session_, user, ulen);
        if (listed == nullptr && libssh2_userauth_authenticated(session_) != 0) {
            without_password_ = true;
            return;
        }
        char* banner = nullptr;
        if (libssh2_userauth_banner(session_, &banner) == 0 && banner != nullptr) facts.banner = banner;
        LoginWay way{.with = LoginWay::With::password, .methods = listed != nullptr ? listed : ""};
        facts.space_first = password_.starts_with(' ');
        facts.space_last = password_.ends_with(' ');
        if (listed == nullptr) { // the link went, or the server ended it, before it said what it takes
            way.library = library_text(session_);
            facts.ways.push_back(std::move(way));
            throw failed();
        }
        const PasswordWay how = password_way(way.methods);
        if (how == PasswordWay::none) {
            way.kind = Kind::no_password_method;
            way.library = std::format("the server takes: {}", local::outside_text(way.methods, prompt_most));
            facts.ways.push_back(std::move(way));
            throw failed();
        }
        const bool interactive = how == PasswordWay::keyboard_interactive;
        kbdint_rounds_ = 0;
        kbdint_more_ = false;
        kbdint_prompts_.clear();
        const int rc = interactive ? libssh2_userauth_keyboard_interactive_ex(session_, user, ulen, &SessionAccess::answer)
                                   : libssh2_userauth_password_ex(session_, user, ulen, password_.c_str(),
                                                                  static_cast<unsigned>(password_.size()), &SessionAccess::no_new_password);
        if (rc == 0) return;
        way.kind = password_failure(rc, last_message(session_), interactive, kbdint_more_);
        way.prompts = kbdint_prompts_;
        way.library = library_text(session_);
        answered(std::move(way), kbdint_more_ ? Kind::more_than_password : Kind::password_refused);
    }
    throw failed();
}

std::unique_ptr<sftp::Channel> Connection::open_sftp() {
    LIBSSH2_CHANNEL* ch =
        libssh2_channel_open_ex(session_, "session", 7, window_size, LIBSSH2_CHANNEL_PACKET_DEFAULT, nullptr, 0);
    if (!ch) fail(budget::Failure::other, "can't open a channel");
    if (const int rc = libssh2_channel_process_startup(ch, "subsystem", 9, "sftp", 4); rc != 0) {
        const std::string library = library_text(session_); // before the channel goes, which clears it
        libssh2_channel_free(ch);
        // Refused is the server's answer; anything else is trouble on the link.
        if (rc == LIBSSH2_ERROR_CHANNEL_REQUEST_DENIED) {
            throw Error(budget::Failure::fatal,
                        no_sftp_problem({.server = server_, .user = user_, .host = host_, .port = port_}, library));
        }
        fail(budget::Failure::other, "SFTP didn't start");
    }
    // Whatever sftp-server writes to stderr is dropped as it comes (as libssh2's own SFTP does):
    // nobody reads it, and kept it would fill the window and make the channel look readable.
    if (libssh2_channel_handle_extended_data2(ch, LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE) != 0) {
        libssh2_channel_free(ch);
        fail(budget::Failure::other, "SFTP didn't start");
    }
    return std::make_unique<ChannelStream>(session_, ch, JumpLoss{.socket = socket_, .text = jump_lost_});
}

bool Connection::keepalive() {
    // libssh2 sends one only with an interval set; none afterwards, so its blocking waits send none.
    libssh2_keepalive_config(session_, 0, 1);
    int next = 0;
    const int rc = libssh2_keepalive_send(session_, &next);
    libssh2_keepalive_config(session_, 0, 0);
    if (rc != 0 && rc != LIBSSH2_ERROR_EAGAIN) dropped_ = true;
    return !dropped_;
}

std::expected<ExecResult, ExecError> Connection::exec(std::string_view command, const ExecOptions& options) {
    SshCommand channel(session_, static_cast<socket_t>(socket_), wire_.received, dropped_,
                       JumpLoss{.socket = socket_, .text = jump_lost_});
    return run_command(channel, command, options);
}

Output Connection::run(std::string_view command, std::size_t limit) {
    Output result;
    ExecOptions options;
    options.out = [&](std::string_view piece) {
        std::size_t room = limit - std::min(limit, result.out.size());
        result.out.append(piece.substr(0, room));
        result.cut = result.cut || piece.size() > room;
        return true; // read on to the end, for the exit status
    };
    options.err_limit = limit;
    auto done = exec(command, options);
    if (!done) throw Error(budget::Failure::other, done.error().message);
    result.err = std::move(done->err);
    result.cut = result.cut || done->err_cut;
    result.status = done->status;
    return result;
}

std::expected<ExecResult, ExecError> run_command(CommandChannel& channel, std::string_view command,
                                                 const ExecOptions& options) {
    using Clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    auto seconds = [](milliseconds d) { return std::chrono::duration<double>(d).count(); };
    const auto started = Clock::now();
    const bool has_deadline = options.deadline > milliseconds::zero();
    ExecResult result;
    enum class Step { start, eof, running, closing } step = Step::start;
    bool refused = false;
    std::uint64_t seen = channel.received();
    auto heard = started;  // when the server last sent anything
    auto pinged = started; // when the last keepalive went out
    std::vector<char> buffer(std::size_t{64} * 1024);
    // Cut short: the command is told to end and its channel dropped.
    auto cut_short = [&](ExecFailure kind, std::string message) {
        channel.terminate();
        channel.drop(false);
        return std::unexpected(ExecError{.kind = kind, .message = std::move(message), .err = std::move(result.err)});
    };
    for (;;) {
        if (options.stop.stop_requested()) return cut_short(ExecFailure::stopped, "stopped");
        auto now = Clock::now();
        if (has_deadline && now - started >= options.deadline)
            return cut_short(ExecFailure::deadline,
                             std::format("the command took longer than {:g} s", seconds(options.deadline)));
        bool busy = false; // something moved: round again before waiting
        if (step == Step::start) {
            if (auto ran = channel.start(command)) {
                refused = !*ran;
                step = refused ? Step::closing : Step::eof;
                busy = true;
            }
        } else if (step == Step::eof) {
            // Right after the exec request: nothing comes on stdin.
            if (channel.send_eof()) {
                step = Step::running;
                busy = true;
            }
        } else if (step == Step::running) {
            // Both streams in turn, so a command filling one can't stall on the other.
            if (std::size_t n = channel.read(false, buffer)) {
                busy = true;
                std::string_view piece(buffer.data(), n);
                bool over = options.out_limit > 0 && result.out_bytes + n > options.out_limit;
                if (over) piece = piece.substr(0, static_cast<std::size_t>(options.out_limit - result.out_bytes));
                result.out_bytes += piece.size();
                if (!piece.empty() && options.out && !options.out(piece)) over = true;
                if (over) return cut_short(ExecFailure::too_much, "the command's output is too large");
            }
            if (std::size_t n = channel.read(true, buffer)) {
                busy = true;
                std::size_t room = options.err_limit - std::min(options.err_limit, result.err.size());
                result.err.append(buffer.data(), std::min(room, n));
                result.err_cut = result.err_cut || n > room;
            }
            if (!busy && channel.ended()) {
                step = Step::closing;
                busy = true;
            }
        } else if (channel.close()) {
            break;
        }
        if (auto now_seen = channel.received(); now_seen != seen) {
            seen = now_seen;
            heard = now;
        }
        if (busy) continue;

        // Nothing to do until the server sends something. While it's silent keepalives go out,
        // and each gets an answer: a link silent through them is dead.
        if (now - heard >= options.dead_after) {
            channel.drop(true);
            throw Error(budget::Failure::other,
                        std::format("the server stopped answering (nothing for {:g} s)", seconds(options.dead_after)));
        }
        if (now - std::max(heard, pinged) >= options.keepalive) {
            channel.keepalive();
            pinged = now;
        }
        auto due = std::min(std::max(heard, pinged) + options.keepalive, heard + options.dead_after);
        if (has_deadline) due = std::min(due, started + options.deadline);
        auto most = std::chrono::duration_cast<milliseconds>(due - now);
        channel.wait(std::clamp(most, milliseconds(1), milliseconds(1000)));
    }
    if (refused) {
        std::string why = channel.refusal();
        return std::unexpected(ExecError{.kind = ExecFailure::refused,
                                         .message = why.empty() ? "the server refused to run the command"
                                                                : "the server refused to run the command: " + why,
                                         .err = {}});
    }
    result.status = channel.exit_status();
    result.signal = channel.exit_signal();
    return result;
}

bool aead_cipher(std::string_view cipher) {
    return cipher.starts_with("chacha20-poly1305") || cipher.find("-gcm") != std::string_view::npos;
}

Agreed Connection::agreed() const {
    auto method = [this](int which) {
        const char* m = libssh2_session_methods(session_, which);
        return std::string(m ? m : "");
    };
    Agreed out{.kex = method(LIBSSH2_METHOD_KEX),
               .host_key = method(LIBSSH2_METHOD_HOSTKEY),
               .cipher = method(LIBSSH2_METHOD_CRYPT_SC),
               .mac = {}};
    if (!aead_cipher(out.cipher)) out.mac = method(LIBSSH2_METHOD_MAC_SC);
    return out;
}

std::string Connection::algorithms() const {
    auto method = [this](int which) {
        const char* m = libssh2_session_methods(session_, which);
        return std::string(m ? m : "?");
    };
    return std::format("{} {} {}", method(LIBSSH2_METHOD_KEX), method(LIBSSH2_METHOD_HOSTKEY),
                       method(LIBSSH2_METHOD_CRYPT_SC));
}

void close_all_connections() {
    auto& all = sockets();
    std::scoped_lock lock(all.mutex);
    all.closing = true;
#ifdef _WIN32
    // Closed, not only shut down: a shutdown wakes a select() waiting to read only once the server
    // answers the FIN, and a frozen or black-holed server never does (a login stuck in the
    // handshake, a read in libssh2's blocking mode). A close wakes it at once, and a linger of 0
    // resets the link instead of leaving it to time out. The thread using one gets WSAENOTSOCK
    // from then on and doesn't close it again (close_tracked); no socket of grab's is made any
    // more (track), so the number isn't given to one of its own connections meanwhile.
    for (const socket_t s : all.open) {
        const linger now{.l_onoff = 1, .l_linger = 0};
        ::setsockopt(s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&now), sizeof(now));
        close_socket(s);
        all.closed.push_back(s);
    }
    all.open.clear();
#else
    // Shut down, not closed: the thread using one still owns it and closes it (close_tracked).
    for (const socket_t s : all.open) cut(s);
#endif
}

void allow_connections() {
    auto& all = sockets();
    const std::scoped_lock lock(all.mutex);
    // The numbers closed before are given out again from here on: one left here would be taken for
    // closed already, and a new connection's socket never closed (close_tracked).
    all.closed.clear();
    all.closing = false;
}

Error closing_error() { return {budget::Failure::fatal, std::string(closing_text)}; }

Error cancelled_error() {
    Error e(budget::Failure::fatal, "cancelled");
    e.cancelled = true;
    return e;
}

std::size_t open_sockets() {
    auto& all = sockets();
    std::scoped_lock lock(all.mutex);
    return all.open.size();
}

bool track_socket(std::uintptr_t s) {
    start_library();
    return track(static_cast<socket_t>(s));
}

void close_tracked_socket(std::uintptr_t s) { close_tracked(static_cast<socket_t>(s)); }

bool connections_closing() { return closing(); }

bool routed(const Target& t) { return t.proxy.kind != proxy::Kind::none || static_cast<bool>(t.jump); }

std::string login_said(const Target& t) { return std::format("{}@{}", local::shown(t.user), proxy::address(t.host, t.port)); }

std::string jump_said(const Jump& jump) { return std::format("the jump host {} ({})", jump.name, login_said(jump.target)); }

std::string route_said(const Target& t) {
    if (t.jump) return "through " + jump_said(*t.jump);
    if (t.proxy.kind != proxy::Kind::none) return "through " + proxy::said(t.proxy);
    return "directly";
}

} // namespace grab::ssh
