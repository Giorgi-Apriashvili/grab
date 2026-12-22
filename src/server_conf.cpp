#include "server_conf.hpp"

#include "conn_budget.hpp"
#include "local_name.hpp"
#include "proxy.hpp"
#include "rclone_encoding.hpp"
#include "servers.hpp"
#include "ssh_agent.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep (before windows.h)
#include <in6addr.h>
#include <ws2tcpip.h> // IWYU pragma: keep (inet_pton)

#include <windows.h> // IWYU pragma: keep (CompareStringOrdinal)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace grab::server_conf {

namespace {

// rclone 1.75.1's sftp settings that hold no secret, which grab.conf may keep as rclone.<key> lines
// (RCLONE-REPLACEMENT.md, phase 7 engineering defaults); since rclone went (phase 9) only the
// guard and the notices read them. md5sum_command, sha1sum_command, shell_type and path_override
// are grab.conf keys of their own.
constexpr auto allowed_rclone_keys = std::to_array<std::string_view>(
    {"use_insecure_cipher", "disable_hashcheck", "set_modtime", "hashes", "crc32sum_command", "sha256sum_command",
     "blake3sum_command", "xxh3sum_command", "xxh128sum_command", "skip_links", "subsystem", "server_command",
     "use_fstat", "disable_concurrent_reads", "disable_concurrent_writes", "idle_timeout", "chunk_size",
     "concurrency", "connections", "ciphers", "key_exchange", "macs", "host_key_algorithms", "pubkey_file",
     "copy_is_hardlink", "description"});

std::optional<std::string> nonblank(const ini::Section& s, std::string_view key) {
    auto v = s.get(key);
    if (!v) return std::nullopt;
    const auto t = util::trim(*v);
    if (t.empty()) return std::nullopt;
    return std::string(t);
}

std::size_t characters(std::string_view s) {
    return static_cast<std::size_t>(std::ranges::count_if(s, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

bool host_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_';
}

} // namespace

std::string_view auth_name(Auth auth) {
    switch (auth) {
    case Auth::agent: return "agent";
    case Auth::key: return "key";
    case Auth::password: return "password";
    case Auth::stored_key: return "stored_key";
    }
    return "agent";
}

std::optional<Auth> parse_auth(std::string_view text) {
    for (const Auth a : {Auth::agent, Auth::key, Auth::password, Auth::stored_key}) {
        if (util::to_lower(util::trim(text)) == auth_name(a)) return a;
    }
    return std::nullopt;
}

bool rclone_key_allowed(std::string_view key) { return std::ranges::find(allowed_rclone_keys, key) != allowed_rclone_keys.end(); }

std::expected<std::optional<Connection>, std::string> parse(const ini::Section& section) {
    const auto& name = section.name;
    auto host = nonblank(section, "host");
    if (!host) return std::nullopt;
    Connection c;
    c.host = std::move(*host);
    c.user = nonblank(section, "user").value_or("");
    if (auto port = nonblank(section, "port")) {
        int n = 0;
        const auto [end, ec] = std::from_chars(port->data(), port->data() + port->size(), n);
        if (ec != std::errc{} || end != port->data() + port->size()) {
            return util::failf("[{}] port must be a number from 1 to 65535, got '{}'", name, *port);
        }
        c.port = n;
    }
    const auto auth = nonblank(section, "auth");
    if (!auth) {
        return util::failf("[{}] has a host but no login method: add auth = agent, key, password or stored_key (or "
                           "choose one with `grab server edit {}` or Edit in grab's Settings)",
                           name, name);
    }
    const auto method = parse_auth(*auth);
    if (!method) return util::failf("[{}] auth must be agent, key, password or stored_key, got '{}'", name, *auth);
    c.auth = *method;
    c.key_file = nonblank(section, "key_file");
    if (c.auth == Auth::key && !c.key_file) return util::failf("[{}] auth = key needs a key_file", name);
    if (c.key_file && c.auth != Auth::key && c.auth != Auth::agent) {
        return util::failf("[{}] key_file goes with auth = key or agent, not {}", name, auth_name(c.auth));
    }
    c.agent_key = nonblank(section, "agent_key").value_or("");
    if (!c.agent_key.empty() && c.auth != Auth::agent) {
        return util::failf("[{}] agent_key goes with auth = agent, not {}", name, auth_name(c.auth));
    }
    if (auto line = nonblank(section, "proxy")) {
        // Refused, never ignored: the server would connect directly past it.
        auto parsed = proxy::parse(*line, name);
        if (!parsed) return util::failf("[{}] proxy: {}", name, parsed.error());
        c.proxy = std::move(*parsed);
    }
    c.jump = nonblank(section, "jump").value_or("");
    c.shell_type = nonblank(section, "shell_type");
    c.md5sum_command = nonblank(section, "md5sum_command");
    c.sha1sum_command = nonblank(section, "sha1sum_command");
    c.path_override = nonblank(section, "path_override");
    for (const auto& [key, value] : section.values) {
        if (!key.starts_with(rclone_prefix)) continue;
        const auto option = std::string_view(key).substr(rclone_prefix.size());
        if (!rclone_key_allowed(option)) {
            return util::failf("[{}] {} can't be set in grab.conf (grab.conf holds only the rclone settings that hold no "
                               "password; change the server with `grab server edit {}` or Edit in grab's Settings)",
                               name, key, name);
        }
        const auto v = util::trim(value);
        if (!v.empty()) c.rclone.emplace_back(option, v);
    }
    if (const auto problems = check(name, c); !problems.empty()) return util::fail(problems.front());
    return c;
}

std::optional<JumpRefused> jump_refused(const ini::Section& section) {
    auto jump = nonblank(section, "jump");
    if (!jump) return std::nullopt;
    // Read without it: any other problem keeps the section unreadable, as parse says.
    ini::Section without = section;
    without.values.erase("jump");
    auto read = parse(without);
    if (!read || !*read) return std::nullopt;
    Connection c = std::move(**read);
    c.jump = std::move(*jump);
    auto problems = check(section.name, c);
    if (problems.empty()) return std::nullopt; // it reads as it is
    return JumpRefused{.connection = std::move(c), .why = std::move(problems.front())};
}

std::vector<std::pair<std::string, std::string>> lines(const Connection& c) {
    std::vector<std::pair<std::string, std::string>> out{
        {"host", c.host}, {"port", std::to_string(c.port)}, {"user", c.user}, {"auth", std::string(auth_name(c.auth))}};
    const auto add = [&](std::string_view key, const std::optional<std::string>& value) {
        if (value && !value->empty()) out.emplace_back(key, *value);
    };
    add("key_file", c.key_file);
    if (!c.agent_key.empty()) out.emplace_back("agent_key", c.agent_key);
    if (c.proxy.kind != proxy::Kind::none) out.emplace_back("proxy", proxy::text(c.proxy)); // never its password
    if (!c.jump.empty()) out.emplace_back("jump", c.jump);
    add("shell_type", c.shell_type);
    add("md5sum_command", c.md5sum_command);
    add("sha1sum_command", c.sha1sum_command);
    add("path_override", c.path_override);
    for (const auto& [key, value] : c.rclone) {
        if (!value.empty()) out.emplace_back(std::string(rclone_prefix) + key, value);
    }
    return out;
}

RcloneRemote to_remote(std::string_view name, const Connection& c, const std::filesystem::path& known_hosts) {
    RcloneRemote r;
    r.name = std::string(name);
    r.host = c.host;
    r.user = c.user;
    r.port = c.port;
    if (c.auth == Auth::key || c.auth == Auth::agent) r.key_file = c.key_file;
    r.key_use_agent = c.auth == Auth::agent;
    r.known_hosts_file = util::path_to_utf8(known_hosts);
    r.shell_type = c.shell_type;
    r.md5sum_command = c.md5sum_command;
    r.path_override = c.path_override;
    return r;
}

// ---- checks ---------------------------------------------------------------------------------

std::optional<std::string> check_value(std::string_view value) {
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        // C0 controls and DEL, and C1 controls (U+0080..U+009F, "\xC2\x80".."\xC2\x9F").
        const bool c1 = c == 0xC2 && i + 1 < value.size() && static_cast<unsigned char>(value[i + 1]) >= 0x80 &&
                        static_cast<unsigned char>(value[i + 1]) <= 0x9F;
        if (c < 0x20 || c == 0x7F || c1) return "it can't hold control characters or line breaks";
    }
    return std::nullopt;
}

namespace {

// An IPv6 address, with an optional %zone.
bool ipv6(std::string_view text) {
    const auto zone = text.find('%');
    if (zone != std::string_view::npos) {
        const auto name = text.substr(zone + 1);
        if (name.empty() || !std::ranges::all_of(name, host_char)) return false;
    }
    in6_addr address{};
    return inet_pton(AF_INET6, std::string(text.substr(0, zone)).c_str(), &address) == 1;
}

bool digits(std::string_view text) {
    return !text.empty() && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

// A host name or an IPv4 address.
bool plain_host(std::string_view host) { return host.front() != '.' && std::ranges::all_of(host, host_char); }

} // namespace

std::optional<std::string> check_host(std::string_view host, Asked asked) {
    const bool command = asked == Asked::command;
    if (host.empty()) return "a host is required";
    if (auto bad = check_value(host)) return bad;
    if (const auto hidden = local::hidden_character(host); !hidden.empty()) {
        return std::format("the host holds an invisible character ({})", hidden);
    }
    if (host.front() == '-') return "the host can't start with -";
    if (host.size() > 253) return "use at most 253 characters";
    // Never the value itself in these: what was pasted can hold a password.
    if (host.contains("://")) return "give the host name alone, without sftp:// or http://";
    if (host.contains('@')) {
        return command ? "give the host alone: the user name has its own question" : "give the user name in its own field (User)";
    }
    const std::string_view port_goes = command ? "at the next question" : "in its own field";
    if (host.front() == '[') {
        const auto close = host.find(']');
        const auto inside = host.substr(1, close == std::string_view::npos ? close : close - 1);
        const auto after = close == std::string_view::npos ? std::string_view() : host.substr(close + 1);
        const std::string_view what = ipv6(inside) ? "the IPv6 address" : "the host name or IP address";
        if (!after.starts_with(':')) return std::format("give {} without brackets", what);
        return std::format("give {} without brackets, and the port {}", what, port_goes);
    }
    const auto colons = std::ranges::count(host, ':');
    if (colons == 1 && digits(host.substr(host.find(':') + 1))) {
        return command ? "give the port at the next question" : "give the port in its own field (Port)";
    }
    if (colons > 1) return ipv6(host) ? std::nullopt : std::optional<std::string>("this isn't an IPv6 address");
    if (!plain_host(host)) return "use a host name (letters, digits, - and .) or an IP address";
    return std::nullopt;
}

std::optional<std::string> check_bind(std::string_view address) {
    if (address.empty()) return "an address is required";
    if (auto bad = check_value(address)) return bad;
    if (address.front() == '-') return "the address can't start with -";
    if (address.size() <= 253 && (address.contains(':') ? ipv6(address) : plain_host(address))) return std::nullopt;
    return "use an address of this PC, without a port or brackets";
}

std::optional<std::string> check_user(std::string_view user) {
    if (user.empty()) return "a user is required";
    if (auto bad = check_value(user)) return bad;
    if (user.front() == '-') return "the user can't start with -";
    return std::nullopt;
}

std::optional<std::string> check_typed_user(std::string_view user, std::string_view saved) {
    if (const auto hidden = local::hidden_character(user); !hidden.empty() && user != saved) {
        return std::format("the user holds an invisible character ({})", hidden);
    }
    return check_user(user);
}

std::optional<std::string> check_proxy(const proxy::Proxy& p, std::string_view server) {
    if (p.kind == proxy::Kind::none) return std::nullopt;
    proxy::Proxy bare = p;
    bare.password.clear();
    auto back = proxy::parse(proxy::text(bare), server);
    if (!back) return back.error();
    if (*back != bare) return "write the proxy as socks5://host:port or http://host:port";
    return std::nullopt;
}

std::optional<std::string> check_port(int port) {
    if (port < 1 || port > 65535) return "a number from 1 to 65535";
    return std::nullopt;
}

std::optional<std::string> check_key_file(std::string_view path, bool exists) {
    if (path.empty()) return "a key file is required";
    if (auto bad = check_value(path)) return bad;
    if (!exists) return std::format("there is no file {}", path);
    return std::nullopt;
}

std::optional<std::string> check_agent_key(std::string_view fingerprint) {
    if (ssh::is_fingerprint(fingerprint)) return std::nullopt;
    return "write the key's fingerprint as ssh-add -l shows it: SHA256: and 43 characters";
}

std::optional<std::string> check_search_root(std::string_view root) {
    if (auto bad = check_value(root)) return bad;
    if (root.contains(',')) return "a folder with ',' in its name can't be a search folder (',' separates them)";
    return std::nullopt;
}

std::vector<std::string> check(std::string_view name, const Connection& c) {
    std::vector<std::string> out;
    const auto add = [&](std::string_view key, const std::optional<std::string>& problem) {
        if (problem) out.push_back(std::format("[{}] {}: {}", name, key, *problem));
    };
    add("host", check_host(c.host));
    add("port", check_port(c.port));
    add("user", check_user(c.user));
    if (c.key_file) add("key_file", check_value(*c.key_file));
    if (!c.agent_key.empty()) add("agent_key", check_agent_key(c.agent_key));
    add("proxy", check_proxy(c.proxy, name));
    // A proxy takes the server's name or address as it is: a zone means nothing to it (3.8).
    // Said only of a host that is one: another value isn't repeated (check_host).
    const bool zone = c.host.contains('%') && !check_host(c.host);
    if (c.proxy.kind != proxy::Kind::none && zone) {
        out.push_back(std::format("[{}] host {}: an address with a zone can't go through a proxy", name, c.host));
    }
    if (!c.jump.empty()) {
        add("jump", check_value(c.jump));
        // Refused, never ignored (JUMPHOSTS.md 3.9): the server would connect another way.
        if (same_ignoring_case(c.jump, name)) out.push_back(jump_itself_text(name, c.jump));
        if (c.proxy.kind != proxy::Kind::none) out.push_back(jump_and_proxy_text(name));
        // The jump host looks the name up: a zone means nothing there.
        if (zone) out.push_back(jump_zone_text(name, c.host));
    }
    add("shell_type", c.shell_type ? check_value(*c.shell_type) : std::nullopt);
    add("md5sum_command", c.md5sum_command ? check_value(*c.md5sum_command) : std::nullopt);
    add("sha1sum_command", c.sha1sum_command ? check_value(*c.sha1sum_command) : std::nullopt);
    add("path_override", c.path_override ? check_value(*c.path_override) : std::nullopt);
    for (const auto& [key, value] : c.rclone) {
        const auto line = std::string(rclone_prefix) + key;
        if (!rclone_key_allowed(key)) add(line, "not a setting grab.conf can hold");
        else add(line, check_value(value));
    }
    return out;
}

std::string jump_itself_text(std::string_view name, std::string_view jump) {
    return std::format("[{}] jump = {}: a server can't be its own jump host", name, jump);
}

std::string jump_and_proxy_text(std::string_view name) {
    return std::format("[{}] has both a proxy and a jump host: choose one in Edit (a jump host's own proxy carries the "
                       "first step)",
                       name);
}

std::string jump_zone_text(std::string_view name, std::string_view host) {
    return std::format("[{}] host {}: an address with a zone can't be reached through a jump host", name, host);
}

bool same_ignoring_case(std::string_view a, std::string_view b) {
    if (rclone_enc::go_upper(a) == rclone_enc::go_upper(b)) return true;
#ifdef _WIN32
    const auto wa = util::to_wide(a);
    const auto wb = util::to_wide(b);
    return CompareStringOrdinal(wa.data(), static_cast<int>(wa.size()), wb.data(), static_cast<int>(wb.size()), TRUE) ==
           CSTR_EQUAL;
#else
    return false;
#endif
}

std::optional<std::string> check_new_name(std::string_view name, const std::vector<std::string>& sections) {
    if (auto bad = servers::validate_name(name)) return bad;
    if (characters(name) < 2) return "use at least 2 characters (one letter reads as a drive, like C:)";
    for (const auto& other : sections) {
        if (other == name) return std::format("there is a server called {} already", name);
        if (same_ignoring_case(other, name)) {
            return std::format("{} differs from the server {} only in case, which Windows doesn't tell apart", name,
                               other);
        }
    }
    return std::nullopt;
}

std::vector<std::string> name_problems(std::string_view name, const std::vector<std::string>& sections) {
    std::vector<std::string> out;
    if (name.starts_with('-')) out.emplace_back("its name starts with -, which programs take for an option");
    for (const auto& other : sections) {
        if (other != name && same_ignoring_case(other, name)) {
            out.push_back(std::format("its name differs from [{}] only in case, so Windows gives both one file list",
                                      other));
        }
    }
    return out;
}

bool pinned(std::string_view known_hosts, std::string_view host, int port) {
    std::size_t start = 0;
    while (start < known_hosts.size()) {
        auto end = known_hosts.find('\n', start);
        if (end == std::string_view::npos) end = known_hosts.size();
        const auto line = util::trim(known_hosts.substr(start, end - start));
        start = end + 1;
        if (line.empty() || line.front() == '#' || line.front() == '@') continue;
        // The host list, then the key's type and the key.
        const auto names_end = line.find_first_of(" \t");
        if (names_end == std::string_view::npos) continue;
        const auto rest = util::trim(line.substr(names_end));
        if (rest.find_first_of(" \t") == std::string_view::npos) continue;
        for (const auto& name : util::split(line.substr(0, names_end), ',')) {
            if (servers::names_host(name, host, port)) return true;
        }
    }
    return false;
}

std::string limit_route(std::string_view user, std::string_view host, int port, const proxy::Proxy& proxy,
                        std::string_view jump) {
    std::string route = "directly";
    if (!jump.empty()) route = std::format("jump {}", jump);
    else if (proxy.kind != proxy::Kind::none) route = std::format("{} {}", proxy::kind_name(proxy.kind), proxy::address(proxy.host, proxy.port));
    return budget::route_digest(std::format("{}@{}:{}\n{}", user, host, port, route));
}

std::string limit_route(const Connection& c) { return limit_route(c.user, c.host, c.port, c.proxy, c.jump); }

} // namespace grab::server_conf
