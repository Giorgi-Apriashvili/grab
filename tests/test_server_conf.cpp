// A server's connection details in grab.conf (server_conf.hpp): the schema, the one set of checks
// the command, the window and the import share, and what counts as pinned.

#include "config.hpp"
#include "ini.hpp"
#include "proxy.hpp"
#include "server_conf.hpp"
#include "servers.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace grab;
using server_conf::Auth;
using server_conf::Connection;

namespace {

std::expected<std::optional<Connection>, std::string> parse_section(std::string_view text, std::string_view name = "s") {
    const auto doc = ini::parse(text);
    REQUIRE(doc.has_value());
    const auto* s = doc->find(name);
    REQUIRE(s != nullptr);
    return server_conf::parse(*s);
}

} // namespace

TEST_CASE("server_conf: a section's connection details, and the lines grab writes for them") {
    const auto full = parse_section("[s]\nhost = box.example\nport = 23\nuser = u1\nauth = Key\n"
                                    "key_file = C:\\keys\\id\nshell_type = unix\nmd5sum_command = md5sum\n"
                                    "sha1sum_command = none\npath_override = /data\nrclone.ciphers = aes256-ctr\n"
                                    "rclone.description =\nrclone_remote = s\nsearch_roots = /srv\n");
    REQUIRE_MESSAGE(full.has_value(), full.error_or(""));
    REQUIRE(full->has_value());
    const Connection& c = **full;
    CHECK(c.host == "box.example");
    CHECK(c.port == 23);
    CHECK(c.user == "u1");
    CHECK(c.auth == Auth::key);
    CHECK(c.key_file == "C:\\keys\\id");
    CHECK(c.sha1sum_command == "none");
    CHECK(c.rclone == std::vector<std::pair<std::string, std::string>>{{"ciphers", "aes256-ctr"}});
    // Written back with servers::set_value, it reads the same.
    std::string text = "[s]\nrclone_remote = s\n";
    const auto lines = server_conf::lines(c);
    CHECK(lines.front() == std::pair<std::string, std::string>{"host", "box.example"});
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) text = servers::set_value(text, "s", it->first, it->second).value();
    CHECK(text.starts_with("[s]\nhost = box.example\nport = 23\nuser = u1\nauth = key\nkey_file = C:\\keys\\id\n"));
    CHECK(parse_section(text) == full);

    // No host: an old-style section, waiting for the import from rclone.conf.
    CHECK(parse_section("[s]\nrclone_remote = s\nuser = u\n").value() == std::nullopt);
    CHECK(parse_section("[s]\nhost =\n").value() == std::nullopt);
    // Blank port: 22.
    const auto blank_port = parse_section("[s]\nhost = h\nuser = u\nauth = agent\nport =\n");
    REQUIRE(blank_port.has_value());
    CHECK(blank_port->value_or(Connection{}).port == 22);
    CHECK(blank_port->has_value());

    // The RcloneRemote grab's code reads it as: grab's known_hosts always.
    const auto r = server_conf::to_remote("s", c, "C:\\grab\\known_hosts");
    CHECK(r.host == "box.example");
    CHECK(r.key_file == "C:\\keys\\id");
    CHECK_FALSE(r.key_use_agent);
    CHECK(r.known_hosts_file == "C:\\grab\\known_hosts");
}

TEST_CASE("server_conf: a section's proxy line, read with proxy::parse and written after auth and key_file") {
    const auto read = parse_section("[s]\nshell_type = unix\nproxy = SOCKS5H://al%40ice@127.0.0.1:9050/\nhost = box.example\n"
                                    "user = u1\nauth = agent\nkey_file = C:\\keys\\id\n");
    REQUIRE_MESSAGE(read.has_value(), read.error_or(""));
    REQUIRE(read->has_value());
    const Connection& c = **read;
    CHECK(c.proxy == proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 9050, .user = "al@ice",
                                  .password = {}});
    const auto lines = server_conf::lines(c);
    REQUIRE(lines.size() == 7);
    CHECK(lines[4] == std::pair<std::string, std::string>{"key_file", "C:\\keys\\id"});
    CHECK(lines[5] == std::pair<std::string, std::string>{"proxy", "socks5://al%40ice@127.0.0.1:9050"});
    CHECK(lines[6] == std::pair<std::string, std::string>{"shell_type", "unix"});
    CHECK(std::ranges::find(server_conf::keys, "proxy") - server_conf::keys.begin() == 6);
    // Written back, it reads the same; a password in the Connection is never written.
    std::string text = "[s]\n";
    auto with_password = c;
    with_password.proxy.password = "fake-proxy-pw";
    for (const auto& [key, value] : server_conf::lines(with_password)) text = servers::set_value(text, "s", key, value).value();
    CHECK(text.find("fake-") == std::string::npos);
    CHECK(parse_section(text) == read);
    // Blank: directly.
    const auto blank = parse_section("[s]\nhost = h\nuser = u\nauth = agent\nproxy =  \n");
    REQUIRE(blank.has_value());
    CHECK(blank->value_or(Connection{}).proxy.kind == proxy::Kind::none);
    CHECK(server_conf::lines(blank->value_or(Connection{})).size() == 4);
    // HTTP, IPv6 in brackets.
    const auto http = parse_section("[s]\nhost = h\nuser = u\nauth = agent\nproxy = http://[::1]:3128\n");
    REQUIRE(http.has_value());
    CHECK(http->value_or(Connection{}).proxy ==
          proxy::Proxy{.kind = proxy::Kind::http, .host = "::1", .port = 3128, .user = {}, .password = {}});
}

TEST_CASE("server_conf: a proxy line grab can't use refuses the server, never ignored") {
    const auto error = [](std::string_view proxy_line) {
        return parse_section(std::format("[Box]\nhost = h\nuser = u\nauth = agent\nproxy = {}\n", proxy_line), "Box")
            .error_or("");
    };
    CHECK(error("socks5://alice:fake-secret@127.0.0.1:9050") ==
          "[Box] proxy: keep the proxy's password in grab's store, not grab.conf: take it out of the line, then Edit Box "
          "and type it there");
    CHECK(error("socks4://127.0.0.1:9050") == "[Box] proxy: grab can't use SOCKS4 proxies yet: use socks5://");
    CHECK(error("https://proxy.example:3128") == "[Box] proxy: grab can't use HTTPS proxies yet: use http://");
    CHECK(error("socks5://127.0.0.1") == "[Box] proxy: give the proxy's port (socks5://host:1080)");
    CHECK(error("127.0.0.1:9050") == "[Box] proxy: write the proxy as socks5://host:port or http://host:port");
    CHECK(error("none") == "[Box] proxy: write the proxy as socks5://host:port or http://host:port");
    CHECK(error("socks5://alice:fake-secret@127.0.0.1:9050").find("fake-") == std::string::npos);
    // A server address with a zone can't go through one.
    CHECK(parse_section("[Box]\nhost = fe80::1%eth0\nuser = u\nauth = agent\nproxy = socks5://127.0.0.1:9050\n", "Box")
              .error_or("") == "[Box] host fe80::1%eth0: an address with a zone can't go through a proxy");
    CHECK(parse_section("[Box]\nhost = fe80::1%eth0\nuser = u\nauth = agent\n", "Box").has_value());

    // check_proxy: a form's fields as the line would hold them.
    using server_conf::check_proxy;
    proxy::Proxy p{.kind = proxy::Kind::http, .host = "proxy.example", .port = 3128, .user = "bob", .password = "fake-pw"};
    CHECK_FALSE(check_proxy(p, "Box"));
    CHECK_FALSE(check_proxy(proxy::Proxy{}, "Box"));
    p.user = "b:ob";
    CHECK(check_proxy(p, "Box") == "the user name for an HTTP proxy can't hold ':' (Basic login)");
    p.user = "bob";
    p.port = 0;
    CHECK(check_proxy(p, "Box") == "the proxy's port must be from 1 to 65535");
    p.port = 3128;
    p.host = "-x";
    CHECK(check_proxy(p, "Box") == "use a host name (letters, digits, - and .) or an IP address for the proxy");
    p.host = "fe80::1%eth0";
    CHECK(check_proxy(p, "Box"));
    Connection zoned;
    zoned.host = "fe80::1%eth0";
    zoned.user = "u";
    zoned.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "::1", .port = 1080, .user = {}, .password = {}};
    CHECK(server_conf::check("Box", zoned) ==
          std::vector<std::string>{"[Box] host fe80::1%eth0: an address with a zone can't go through a proxy"});
}

TEST_CASE("server_conf: agent_key, the one key of the agent's a server uses, by its fingerprint and only beside auth = agent") {
    const std::string print = "SHA256:" + std::string(42, 'a') + "A";
    const auto section = [](const std::string& auth, const std::string& value) {
        return std::format("[s]\nhost = h\nuser = u\nauth = {}\nagent_key = {}\n", auth, value);
    };
    const auto read = parse_section(section("agent", print + " "));
    REQUIRE_MESSAGE(read.has_value(), read.error_or(""));
    const Connection c = read->value_or(Connection{});
    CHECK(c.agent_key == print);
    // Written after key_file, only when it is set, and read back the same.
    CHECK(server_conf::lines(c).back() == std::pair<std::string, std::string>{"agent_key", print});
    CHECK(std::ranges::find(server_conf::keys, "agent_key") == std::ranges::find(server_conf::keys, "key_file") + 1);
    std::string text = "[s]\n";
    for (const auto& [key, value] : server_conf::lines(c)) text = servers::set_value(text, "s", key, value).value();
    CHECK(parse_section(text) == read);
    CHECK(std::ranges::none_of(server_conf::lines(parse_section(section("agent", "")).value().value_or(Connection{})),
                               [](const auto& line) { return line.first == "agent_key"; }));
    // Anything else makes the section unusable: ignored, the agent would offer every key it holds.
    CHECK(parse_section(section("password", print)).error_or("") == "[s] agent_key goes with auth = agent, not password");
    for (const std::string& bad : {std::string("ED25519"), print.substr(7), print + "=", print + "a"}) {
        CAPTURE(bad);
        CHECK(parse_section(section("agent", bad)).error_or("") ==
              "[s] agent_key: write the key's fingerprint as ssh-add -l shows it: SHA256: and 43 characters");
    }
}

TEST_CASE("server_conf: a host or user with a character that doesn't show says which one it is (ADD-SERVER.md 5.6)") {
    using server_conf::check_host;
    CHECK(check_host("box.\u200Bexample") == "the host holds an invisible character (U+200B)");
    CHECK(check_host("box\u00A0.example") == "the host holds an invisible character (U+00A0)");
    // In a user only where it is typed or changed: one saved before works on, and an Edit that leaves it
    // alone saves.
    CHECK(server_conf::check_typed_user("u1\uFEFF") == "the user holds an invisible character (U+FEFF)");
    CHECK(server_conf::check_typed_user("u1\uFEFF", "u1") == "the user holds an invisible character (U+FEFF)");
    CHECK(server_conf::check_typed_user("u2\uFEFF", "u1\uFEFF") == "the user holds an invisible character (U+FEFF)");
    CHECK_FALSE(server_conf::check_typed_user("u1\uFEFF", "u1\uFEFF"));
    CHECK_FALSE(server_conf::check_user("u1\uFEFF"));
    CHECK_FALSE(server_conf::check_typed_user("\u10E1\u10D4\u10E0"));
    CHECK(server_conf::check_typed_user("-oProxyCommand", "-oProxyCommand") == "the user can't start with -");
    const auto saved = parse_section("[s]\nhost = box.example\nuser = u\u200B1\nauth = agent\n");
    REQUIRE_MESSAGE(saved.has_value(), saved.error_or(""));
    CHECK(saved->value_or(Connection{}).user == "u\u200B1");
    const std::vector<std::string> none;
    CHECK(server_conf::check_new_name("b\u200Box", none) == "the name holds an invisible character (U+200B)");
}

TEST_CASE("server_conf: a section's jump line, written after proxy; what the section alone refuses (JUMPHOSTS.md 3.9)") {
    const auto read = parse_section("[Box]\nshell_type = unix\njump =  Main \nhost = 10.0.0.5\nuser = giorgi\nauth = agent\n",
                                    "Box");
    REQUIRE_MESSAGE(read.has_value(), read.error_or(""));
    REQUIRE(read->has_value());
    const Connection& c = **read;
    CHECK(c.jump == "Main");
    const auto lines = server_conf::lines(c);
    REQUIRE(lines.size() == 6);
    CHECK(lines[4] == std::pair<std::string, std::string>{"jump", "Main"});
    CHECK(lines[5] == std::pair<std::string, std::string>{"shell_type", "unix"});
    CHECK(std::ranges::find(server_conf::keys, "jump") - server_conf::keys.begin() == 7);
    std::string text = "[Box]\n";
    for (const auto& [key, value] : lines) text = servers::set_value(text, "Box", key, value).value();
    CHECK(parse_section(text, "Box") == read);
    // Blank: none, and nothing written.
    const auto blank = parse_section("[Box]\nhost = h\nuser = u\nauth = agent\njump =\n", "Box");
    REQUIRE(blank.has_value());
    CHECK(blank->value_or(Connection{}).jump.empty());
    CHECK(server_conf::lines(blank->value_or(Connection{})).size() == 4);

    // Refused, never ignored: itself (as names match: ignoring case), beside a proxy, a zone.
    const auto error = [](std::string_view more) {
        return parse_section(std::format("[Box]\nhost = 10.0.0.5\nuser = u\nauth = agent\n{}", more), "Box").error_or("");
    };
    CHECK(error("jump = box\n") == "[Box] jump = box: a server can't be its own jump host");
    CHECK(error("jump = Main\nproxy = socks5://127.0.0.1:9050\n") ==
          "[Box] has both a proxy and a jump host: choose one in Edit (a jump host's own proxy carries the first step)");
    CHECK(parse_section("[Box]\nhost = fe80::1%eth0\nuser = u\nauth = agent\njump = Main\n", "Box").error_or("") ==
          "[Box] host fe80::1%eth0: an address with a zone can't be reached through a jump host");
    Connection both = c;
    both.proxy = proxy::Proxy{.kind = proxy::Kind::http, .host = "proxy.example", .port = 3128, .user = {}, .password = {}};
    CHECK(server_conf::check("Box", both) == std::vector<std::string>{server_conf::jump_and_proxy_text("Box")});
}

TEST_CASE("server_conf: a section only its jump line keeps from being read gives its details and the refusal") {
    const auto refused = [](std::string_view text) {
        const auto doc = ini::parse(text);
        REQUIRE(doc.has_value());
        const auto* s = doc->find("Box");
        REQUIRE(s != nullptr);
        return server_conf::jump_refused(*s);
    };
    const auto read = refused("[Box]\nhost = 10.0.0.5\nport = 2222\nuser = u\nauth = agent\nproxy = socks5://127.0.0.1:9050\n"
                              "jump =  Main \n");
    REQUIRE(read.has_value());
    const auto both = read.value_or(server_conf::JumpRefused{});
    CHECK(both.why == server_conf::jump_and_proxy_text("Box"));
    CHECK(both.connection.host == "10.0.0.5");
    CHECK(both.connection.port == 2222);
    CHECK(both.connection.jump == "Main");
    CHECK(both.connection.proxy.kind == proxy::Kind::socks5);
    CHECK(refused("[Box]\nhost = 10.0.0.5\nuser = u\nauth = agent\njump = box\n").value_or(server_conf::JumpRefused{}).why ==
          "[Box] jump = box: a server can't be its own jump host");
    CHECK(refused("[Box]\nhost = fe80::1%eth0\nuser = u\nauth = agent\njump = Main\n").value_or(server_conf::JumpRefused{}).why ==
          "[Box] host fe80::1%eth0: an address with a zone can't be reached through a jump host");
    // A section that reads, one without a jump line, or one wrong in another way: none.
    CHECK_FALSE(refused("[Box]\nhost = 10.0.0.5\nuser = u\nauth = agent\njump = Main\n").has_value());
    CHECK_FALSE(refused("[Box]\nhost = 10.0.0.5\nuser = u\nauth = agent\n").has_value());
    CHECK_FALSE(refused("[Box]\nhost = 10.0.0.5\nuser = u\nauth = what\njump = box\n").has_value());
    CHECK_FALSE(refused("[Box]\nport = 22\njump = Main\n").has_value());
}

TEST_CASE("server_conf: clear messages for sections with a host but odd details") {
    const auto error = [](std::string_view text) { return parse_section(text).error_or(""); };
    CHECK(error("[s]\nhost = h\nuser = u\n").find("no login method: add auth = agent, key, password or stored_key") !=
          std::string::npos);
    CHECK(error("[s]\nhost = h\nuser = u\nauth = magic\n") == "[s] auth must be agent, key, password or stored_key, got 'magic'");
    CHECK(error("[s]\nhost = h\nuser = u\nauth = key\n") == "[s] auth = key needs a key_file");
    CHECK(error("[s]\nhost = h\nuser = u\nauth = password\nkey_file = k\n") ==
          "[s] key_file goes with auth = key or agent, not password");
    CHECK(error("[s]\nhost = h\nuser = u\nauth = agent\nport = 22x\n") == "[s] port must be a number from 1 to 65535, got '22x'");
    CHECK(error("[s]\nhost = h\nuser = u\nauth = agent\nport = 70000\n") ==
          "[s] port: a number from 1 to 65535");
    CHECK(error("[s]\nhost = -oProxyCommand=x\nuser = u\nauth = agent\n") == "[s] host: the host can't start with -");
    CHECK(error("[s]\nhost = h\nuser = -l\nauth = agent\n") == "[s] user: the user can't start with -");
    CHECK(error("[s]\nhost = h\nauth = agent\n") == "[s] user: a user is required");
    // grab.conf holds no secret: rclone settings outside the allowlist are refused.
    CHECK(error("[s]\nhost = h\nuser = u\nauth = password\nrclone.pass = x\n").find("rclone.pass can't be set in grab.conf") !=
          std::string::npos);
    CHECK(error("[s]\nhost = h\nuser = u\nauth = agent\nrclone.set_env = A=b\n").find("rclone.set_env") != std::string::npos);
}

TEST_CASE("server_conf: what is typed into Host with a port, brackets, a scheme or a user gets words for where each part goes (ADD-SERVER.md 5.6)") {
    using server_conf::Asked;
    using server_conf::check_host;
    using Typed = std::tuple<std::string_view, std::string_view, std::string_view>; // the host, the form's words, the command's ("" fine)
    const std::string_view field = "give the port in its own field (Port)";
    const std::string_view question = "give the port at the next question";
    const std::string_view scheme = "give the host name alone, without sftp:// or http://";
    const std::string_view user = "give the user name in its own field (User)";
    const std::string_view user_asked = "give the host alone: the user name has its own question";
    const std::string_view not_six = "this isn't an IPv6 address";
    const std::string_view plain = "use a host name (letters, digits, - and .) or an IP address";
    const std::string_view bare = "give the IPv6 address without brackets";
    for (const auto& [host, form, command] : std::to_array<Typed>({
             // One ':' with only digits after it is a port, whatever is before it.
             {"65.21.224.123:39909", field, question},
             {"name:2222", field, question},
             {"box.example:23", field, question},
             {"cafe:22", field, question},
             {"name:", plain, plain},
             {"name:ssh", plain, plain},
             // Two or more: an IPv6 address, or nothing.
             {"::1", "", ""},
             {"2001:db8::1", "", ""},
             {"fe80::1%12", "", ""},
             {"fe80::1%eth0", "", ""},
             {"::ffff:10.0.0.1", "", ""},
             {"1:2:3:4:5:6:7:8", "", ""},
             {"1:2:3", not_six, not_six},
             {"cafe:22:33", not_six, not_six},
             {"2001:db8::1::2", not_six, not_six},
             {"12345::1", not_six, not_six},
             {"fe80::1%", not_six, not_six},
             {"fe80::1%a b", not_six, not_six},
             {"a.b:22:x", not_six, not_six},
             // Brackets.
             {"[::1]", bare, bare},
             {"[fe80::1%12]", bare, bare},
             {"[::1]:22", "give the IPv6 address without brackets, and the port in its own field",
              "give the IPv6 address without brackets, and the port at the next question"},
             {"[box.example]:23", "give the host name or IP address without brackets, and the port in its own field",
              "give the host name or IP address without brackets, and the port at the next question"},
             {"[::1", bare, bare},
             {"[", "give the host name or IP address without brackets", "give the host name or IP address without brackets"},
             // An address pasted whole: its scheme first, then its user.
             {"sftp://box.example", scheme, scheme},
             {"http://x", scheme, scheme},
             {"sftp://dragon:fake-pw@box.example:23/srv", scheme, scheme},
             {"dragon@box.example", user, user_asked},
             {"dragon@box.example:23", user, user_asked},
             {"dragon:fake-pw@box.example", user, user_asked},
             {"dragon:fake-pw@box.example:23", user, user_asked},
             {"fake-pw@[::1]:22", user, user_asked},
         })) {
        CAPTURE(host);
        CHECK(check_host(host).value_or("") == form);
        CHECK(check_host(host, Asked::command).value_or("") == command);
    }
    // The value is never in the words: a password can be pasted there.
    for (const std::string_view secret :
         {"dragon:fake-pw@box.example", "sftp://dragon:fake-pw@box.example:23/srv", "fake-pw:22", "[fake-pw]:22", "[fake-pw",
          "fake-pw:x", "a:b:fake-pw", "fake-pw box", "-fake-pw", "fake-pw\nx", ".fake-pw"}) {
        CAPTURE(secret);
        for (const auto asked : {Asked::form, Asked::command}) {
            const auto why = check_host(secret, asked);
            REQUIRE(why.has_value());
            CHECK(why.value_or("").find("fake") == std::string::npos);
        }
    }
    // Nor in what a grab.conf section says of itself, a proxy or jump host beside it (their zone rule
    // names the host).
    server_conf::Connection c;
    c.host = "dragon:fake%40pw@box.example";
    c.user = "u";
    c.auth = server_conf::Auth::agent;
    c.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 1080, .user = "", .password = ""};
    CHECK(server_conf::check("Box", c) == std::vector<std::string>{std::format("[Box] host: {}", user)});
    c.proxy = {};
    c.jump = "Main";
    CHECK(server_conf::check("Box", c) == std::vector<std::string>{std::format("[Box] host: {}", user)});
    c.host = "fe80::1%12";
    CHECK(server_conf::check("Box", c).size() == 1); // a host that is one is named
}

TEST_CASE("server_conf: the address connections leave from is an address, not a server's (its words have no Port or User)") {
    using server_conf::check_bind;
    for (const std::string_view good : {"10.0.0.2", "::1", "fe80::1%eth0", "my-pc"}) CHECK_FALSE(check_bind(good));
    CHECK(check_bind("-x") == "the address can't start with -");
    for (const std::string_view bad : {"10.0.0.2:22", "[::1]", "u@10.0.0.2", "1:2:3", "a b"}) {
        CAPTURE(bad);
        CHECK(check_bind(bad) == "use an address of this PC, without a port or brackets");
    }
    CHECK(check_bind("a\nb") == "it can't hold control characters or line breaks");
}

TEST_CASE("server_conf: the checks the command, the window and the import share (G28, G5, G169)") {
    using server_conf::check_host;
    CHECK_FALSE(check_host("box.example"));
    CHECK_FALSE(check_host("u123.your-storagebox.de"));
    CHECK_FALSE(check_host("65.21.224.123"));
    CHECK_FALSE(check_host("my_nas"));
    CHECK_FALSE(check_host("fe80::1"));
    CHECK_FALSE(check_host("fe80::1%eth0"));
    CHECK_FALSE(check_host("::ffff:10.0.0.1"));
    CHECK(check_host("") == "a host is required");
    CHECK(check_host("-oProxyCommand=calc") == "the host can't start with -");
    CHECK(check_host("a b") == "use a host name (letters, digits, - and .) or an IP address");
    CHECK(check_host(".example"));
    CHECK(check_host("h\u00F6st.example"));
    CHECK(check_host("h\nx"));
    CHECK(check_host(std::string(254, 'a')) == "use at most 253 characters");
    CHECK(check_host("fe80::1%" + std::string(300, 'a')) == "use at most 253 characters"); // an IPv6 zone too

    using server_conf::check_value;
    CHECK_FALSE(check_value("C:\\Users\\a b\\id_\u10E1"));
    for (const auto bad : std::to_array<std::string_view>({"a\nb", "a\rb", "a\tb", "a\x7F", "a\u0085b", {"a\0b", 3}})) {
        CHECK(check_value(bad) == "it can't hold control characters or line breaks");
    }
    CHECK_FALSE(server_conf::check_user("john doe@example.com"));
    CHECK(server_conf::check_user("-x"));
    CHECK(server_conf::check_port(0) == "a number from 1 to 65535"); // the window's words and the command's
    CHECK(server_conf::check_port(70000) == "a number from 1 to 65535");
    CHECK_FALSE(server_conf::check_port(65535));
    CHECK_FALSE(server_conf::check_key_file("C:\\k\\id", true));
    CHECK(server_conf::check_key_file("C:\\k\\id", false) == "there is no file C:\\k\\id");
    CHECK(server_conf::check_search_root("/srv/a,b") == "a folder with ',' in its name can't be a search folder (',' separates them)");
    CHECK_FALSE(server_conf::check_search_root("/srv/a b"));

    const std::vector<std::string> sections{"Main", "box", "\u10E1\u10D4\u10E0\u10D5\u10D4\u10E0\u10D8"};
    CHECK_FALSE(server_conf::check_new_name("Box.Guest", sections));
    CHECK(server_conf::check_new_name("x", sections) == "use at least 2 characters (one letter reads as a drive, like C:)");
    CHECK(server_conf::check_new_name("box", sections) == "there is a server called box already");
    CHECK(server_conf::check_new_name("BOX", sections) ==
          "BOX differs from the server box only in case, which Windows doesn't tell apart");
    CHECK(server_conf::check_new_name("-x", sections));
    CHECK(server_conf::check_new_name("grab", sections));
    // Go's upper case: Georgian Mkhedruli and Mtavruli, long s, are one name to rclone.
    CHECK(server_conf::same_ignoring_case("\u10E1\u10D4\u10E0", "\u1CA1\u1C94\u1CA0"));
    CHECK(server_conf::same_ignoring_case("\u017Ftore", "STORE"));
    CHECK(server_conf::same_ignoring_case("Main", "mAIN"));
    CHECK_FALSE(server_conf::same_ignoring_case("box", "box2"));
    // An existing (imported) name only gets notes.
    // One letter is fine there: only grab 0.20 and earlier read it as a drive (a new one needs two).
    CHECK(server_conf::name_problems("x", sections).empty());
    CHECK(server_conf::name_problems("MAIN", sections) ==
          std::vector<std::string>{"its name differs from [Main] only in case, so Windows gives both one file list"});
    CHECK(server_conf::name_problems("\u10E1\u10D4\u10E0\u10D5\u10D4\u10E0\u10D8", sections).empty());

    Connection c;
    c.host = "h";
    c.user = "u";
    c.key_file = "k\nx";
    c.rclone = {{"pass", "x"}};
    CHECK(server_conf::check("s", c) == std::vector<std::string>{"[s] key_file: it can't hold control characters or line breaks",
                                                              "[s] rclone.pass: not a setting grab.conf can hold"});
    CHECK(server_conf::rclone_key_allowed("ciphers"));
    CHECK_FALSE(server_conf::rclone_key_allowed("ssh"));
    CHECK(server_conf::parse_auth(" Stored_Key ") == Auth::stored_key);
}

TEST_CASE("server_conf: pinned is a line for [host]:port in grab's known_hosts (G209)") {
    const std::string key = " ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIFAKE";
    const std::string kh = "# [c.example]:2222" + key + "\n"
                           "@cert-authority [ca.example]:2222" + key + "\n"
                           "a.example,[b.example]:2222" + key + "\n"
                           "[nokey.example]:22 ssh-ed25519\n"
                           "  [d.example]:23" + key + "\r\n";
    CHECK(server_conf::pinned(kh, "a.example", 22));
    CHECK(server_conf::pinned(kh, "b.example", 2222));
    CHECK(server_conf::pinned(kh, "d.example", 23));
    CHECK_FALSE(server_conf::pinned(kh, "a.example", 2222));
    CHECK_FALSE(server_conf::pinned(kh, "b.example", 22));
    CHECK_FALSE(server_conf::pinned(kh, "c.example", 2222));  // a comment
    CHECK_FALSE(server_conf::pinned(kh, "ca.example", 2222)); // a marker line
    CHECK_FALSE(server_conf::pinned(kh, "nokey.example", 22));
    CHECK_FALSE(server_conf::pinned(kh, "A.example", 22)); // names as written, as rclone matches them
    CHECK_FALSE(server_conf::pinned("", "a.example", 22));
    // A hashed name (ssh-keygen -H) of [h.example]:2222 with a made-up salt.
    const std::string hashed = "|1|AAAAAAAAAAAAAAAAAAAAAAAAAAA=|";
    CHECK_FALSE(server_conf::pinned(hashed + "AAAAAAAAAAAAAAAAAAAAAAAAAAA=" + key + "\n", "h.example", 2222));
}

TEST_CASE("server_conf: grab 0.19's reading of grab.conf ignores the new keys") {
    // parse_grab_config with ini::parse is how v0.19.0 reads grab.conf (both unchanged in what
    // they do with a section's keys): by name, so host, auth and rclone.* lines change nothing.
    const std::string old = "[grab]\ndefault_remote = Box\n\n[Box]\nrclone_remote = Box\nsearch_roots = /a, b\n"
                            "max_depth = 3\nfind = rclone\nmax_connections = 5\n";
    const std::string now = "[grab]\ndefault_remote = Box\n\n[Box]\nhost = u1.your-storagebox.de\nport = 23\nuser = u1\n"
                            "auth = password\nkey_file = C:\\k\\id\nshell_type = unix\nmd5sum_command = md5sum\n"
                            "sha1sum_command = sha1sum\npath_override = /x\nrclone.ciphers = aes256-ctr\n"
                            "rclone.description = d\nrclone_remote = Box\nsearch_roots = /a, b\nmax_depth = 3\nfind = rclone\n"
                            "max_connections = 5\n";
    const auto a = parse_grab_config(*ini::parse(old));
    const auto b = parse_grab_config(*ini::parse(now));
    REQUIRE((a.has_value() && b.has_value()));
    REQUIRE(b->remotes.size() == 1);
    const auto& x = a->remotes.front();
    const auto& y = b->remotes.front();
    CHECK(x.name == y.name);
    CHECK(x.rclone_remote == y.rclone_remote);
    CHECK(x.search_roots == y.search_roots);
    CHECK(x.max_depth == y.max_depth);
    CHECK(x.find == y.find);
    CHECK(x.max_connections == y.max_connections);
    CHECK(x.engine == y.engine);
    CHECK(x.common_flags == y.common_flags);
    CHECK(a->default_remote == b->default_remote);
}
