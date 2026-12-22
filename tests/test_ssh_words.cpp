// The words of a server that can't be reached (ADD-SERVER.md 5.6, chunk 2a): the lookup, the connects,
// what a server says before its hello, and this run's refused logins, first as pure functions, then
// through a login (ssh::Connection), a host-key scan and the command's and the log's lines. The
// lookups and the connects that have to fail in a given way are injected (ssh::set_network) and the
// servers are sockets on 127.0.0.1: nothing here depends on this PC's network.

#include "conn_budget.hpp"
#include "key_file.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "login_turn.hpp"
#include "proxy.hpp"
#include "refusal.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"
#include "test_tools.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "fake_agent.hpp"
#include "fake_proxy.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"

#include <winerror.h> // the socket error codes

using namespace grab;
using namespace std::chrono_literals;
using test::OneShotServer;
using test::Shot;

namespace {

using std::chrono::milliseconds;
using std::chrono::system_clock;
using Kind = ssh::Kind;

constexpr ssh::About typed{.server = "", .user = "u", .host = "box.example", .port = 23};
constexpr ssh::About saved{.server = "Box", .user = "u123", .host = "box.example", .port = 23};
constexpr ssh::About six{.server = "", .user = "", .host = "2001:db8::1", .port = 22};

constexpr std::string_view blocked_hint = "A server can also refuse this PC's address for a while after failed logins.";

// This run's refused login at `at`, as the words name its time.
std::string held_off(system_clock::time_point at) {
    return std::format("grab's login there was refused at {}: the server is probably blocking this PC's address; wait and "
                       "try again. ",
                       refusal::clock_time(at));
}

// The network of these tests in place of this PC's, for as long as it lives.
struct FakeNetwork {
    explicit FakeNetwork(ssh::Network n) { ssh::set_network(std::move(n)); }
    ~FakeNetwork() { ssh::set_network({}); }
    FakeNetwork(const FakeNetwork&) = delete;
    FakeNetwork& operator=(const FakeNetwork&) = delete;
};

// A port of an earlier test's server, given out again: no login was refused at this one.
int unrefused(int port) {
    ssh::forget_refused_login("127.0.0.1", port);
    return port;
}

ssh::Problem scanned(const std::string& host, int port, milliseconds timeout = 5s, const ssh::Reach& reach = {}) {
    ssh::Reach timed = reach;
    timed.connect_timeout = timeout;
    timed.io_timeout = timeout;
    const auto keys = ssh::scan_host_keys(host, port, {}, timed, {}); // each of these servers takes one connection
    REQUIRE_FALSE(keys.has_value());
    return keys.error_or(ssh::Problem{});
}

// known_hosts pinning some key for host:port, so that a login gets as far as the network.
struct Pins {
    std::filesystem::path file;
    explicit Pins(std::string_view host, int port)
        : file(std::filesystem::temp_directory_path() / "grab-test-words-known_hosts") {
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

// What a login to host:port ends with, as a program's pool makes one for server `server`.
ssh::Error refused_by(const std::string& host, int port, std::string_view server = {}, milliseconds timeout = 5s) {
    const Pins pins(host, port);
    ssh::Target t;
    t.host = host;
    t.port = port;
    t.user = "u123";
    t.password = "fake-pw";
    t.known_hosts = pins.file;
    t.connect_timeout = timeout;
    t.timeout = timeout;
    try {
        const auto session = ssh::open_session(t, server);
    } catch (const ssh::Error& e) {
        return e;
    }
    FAIL("logged in");
    throw std::logic_error("logged in"); // FAIL ended the case already
}

} // namespace

TEST_CASE("ssh words: text from outside grab is printable, on one line and capped (ADD-SERVER.md 5.6)") {
    using local::outside_text;
    CHECK(outside_text("Not allowed at this time\r\n", 60) == "Not allowed at this time");
    CHECK(outside_text("a\r\nb\tc\x1b[31mred\x07\x7f", 60) == "a b c [31mred"); // no line break, no console control
    CHECK(outside_text("  two   spaces  ", 60) == "two spaces");
    CHECK(outside_text(std::string("J\0\0\0\n8.0.36\0x", 13), 60) == "J 8.0.36 x");
    CHECK(outside_text("\xff\xfe\x80junk\xc3", 60) == "junk");              // not UTF-8
    CHECK(outside_text("\u10D2\u10D0\u10DB\u10D0\u10E0", 60) == "\u10D2\u10D0\u10DB\u10D0\u10E0"); // letters stay
    CHECK(outside_text("a\u0085b\u2028c\u202Ed\u200Be\uFEFF", 60) == "a b c d e"); // C1, separators, bidi, invisible
    CHECK(outside_text("", 60).empty());
    CHECK(outside_text("\r\n\x01", 60).empty());
    CHECK(outside_text(std::string(200, 'x'), 60) == std::string(60, 'x'));
    CHECK(outside_text("abc def", 4) == "abc"); // no space left at the end
    CHECK(outside_text("abc def", 5) == "abc d");
    CHECK(outside_text("\u10D2\u10D0\u10DB", 2) == "\u10D2\u10D0"); // characters, not bytes
}

TEST_CASE("ssh words: a server is said as typed, or by its saved name with its address, an IPv6 one in brackets") {
    CHECK(ssh::named(typed) == "box.example");
    CHECK(ssh::named_at(typed) == "box.example:23");
    CHECK(ssh::named(saved) == "Box (u123@box.example:23)");
    CHECK(ssh::named_at(saved) == "Box (u123@box.example:23)");
    CHECK(ssh::named(six) == "2001:db8::1");
    CHECK(ssh::named_at(six) == "[2001:db8::1]:22");
    CHECK(ssh::named({.server = "Six", .user = "u", .host = "fe80::1%12", .port = 2222}) == "Six (u@[fe80::1%12]:2222)");
    CHECK(ssh::named({.server = "Box", .user = "", .host = "h", .port = 22}) == "Box (h:22)");
}

TEST_CASE("ssh words: a key file that can't log in, in the plan's words, under its field (ADD-SERVER.md 5.6)") {
    using key_file::Look;
    using key_file::State;
    const std::filesystem::path file = "C:/keys/id";
    const std::string name = util::path_to_utf8(file);
    const auto of = [&](State state, const ssh::About& about = typed) {
        return ssh::key_problem(about, file, Look{.state = state, .reason = "Access is denied", .detail = "libssh2 -16: words", .public_line = {}, .hash = {}});
    };
    struct Row {
        State state;
        Kind kind;
        std::string what;
        std::string hint;
        std::string field;
    };
    const std::vector<Row> rows{
        {.state = State::public_key, .kind = Kind::key_public, .what = "this is a public key (.pub): choose the private key",
         .hint = R"(It has the same name without .pub, such as C:\Users\you\.ssh\id_ed25519.)", .field = "keyFile"},
        {.state = State::not_a_key, .kind = Kind::key_unusable, .what = "this file isn't a private key grab can read",
         .hint = "grab reads OpenSSH and PEM private keys. Save a PuTTY .ppk key in OpenSSH format first (PuTTYgen: Conversions "
                 "\u2192 Export OpenSSH key).",
         .field = "keyFile"},
        {.state = State::unreadable, .kind = Kind::key_unreadable, .what = "grab can't read " + name + ": Access is denied",
         .hint = "", .field = "keyFile"},
        {.state = State::security_key, .kind = Kind::key_on_device,
         .what = "this key is on a FIDO security key: its file can't log in by itself",
         .hint = "Add it to ssh-agent with ssh-add, then choose ssh-agent instead of the key file.", .field = "keyFile"},
        {.state = State::passphrase_needed, .kind = Kind::passphrase_needed,
         .what = "this key is protected by a passphrase: enter it", .hint = "", .field = "secret"},
        {.state = State::passphrase_wrong, .kind = Kind::passphrase_wrong, .what = "this passphrase doesn't open the key",
         .hint = "Checked on this PC; nothing was sent to the server.", .field = "secret"},
    };
    for (const auto& row : rows) {
        const auto p = of(row.state);
        CHECK(p.what == row.what);
        CHECK(p.hint == row.hint);
        CHECK(p.field == row.field);
        CHECK(p.kind == row.kind);
        CHECK(p.stage == ssh::Stage::this_pc);
        CHECK_FALSE(ssh::held(p));
        if (row.state != State::unreadable) CHECK(p.detail == "key file " + name + "; libssh2 -16: words");
    }
    // A saved server's, met by a login far from the form: which file it is, and which server to edit. A jump
    // host's own login has the same, its name said by its caller (jump::login_failed).
    const ssh::About bastion{.server = "", .user = "u", .host = "jump.example", .port = 22, .edit = "Main"};
    for (const auto& [about, edit] : {std::pair{saved, "dit Box"}, std::pair{bastion, "dit Main"}}) {
        for (const auto& row : rows) {
            const auto p = of(row.state, about);
            CAPTURE(p.what);
            CHECK_MESSAGE(p.hint.contains(edit), p.hint);
            CHECK(p.hint.starts_with(row.state == State::security_key ? "Add it to ssh-agent" : row.hint));
            CHECK(p.kind == row.kind);
            CHECK(p.field == row.field);
            if (row.field == "keyFile") CHECK(p.what.contains(name));
            CHECK_FALSE(p.what.contains("this file"));
        }
    }
    CHECK(of(State::not_a_key, saved).what == name + " isn't a private key grab can read");
    CHECK(of(State::public_key, saved).what == name + " is a public key: the login needs the private key");
    CHECK(of(State::security_key, saved).what == "the key " + name + " is on a FIDO security key: its file can't log in by itself");
    CHECK(of(State::security_key, saved).hint ==
          "Add it to ssh-agent with ssh-add, then edit Box and choose ssh-agent instead of the key file.");
    CHECK(of(State::unreadable, saved).hint == "Edit Box to choose another key file.");
    CHECK(of(State::passphrase_needed, saved).hint == "Edit Box and enter the key's passphrase.");
    CHECK(of(State::passphrase_wrong, saved).hint ==
          "Checked on this PC; nothing was sent to the server. Edit Box to enter the right one.");
    // A file's name is anyone's text.
    const auto odd = ssh::key_problem(typed, util::path_from_utf8("C:/a\u202Eb"),
                                      Look{.state = State::unreadable, .reason = "gone", .detail = {}, .public_line = {}, .hash = {}});
    CHECK_FALSE(odd.what.contains("\u202E"));
    // The key kept in grab's store: never "this file".
    for (const auto state : {State::not_a_key, State::security_key, State::passphrase_needed, State::passphrase_wrong}) {
        const auto p = ssh::stored_key_problem(saved, Look{.state = state, .reason = {}, .detail = "d", .public_line = {}, .hash = {}});
        CHECK(p.what.contains("grab's store"));
        CHECK(p.hint == "Edit Box and choose a key file or ssh-agent instead.");
        CHECK(p.field == "auth");
        CHECK(p.stage == ssh::Stage::this_pc);
    }
}

TEST_CASE("ssh words: the agent out of reach, empty, without the server's key or not signing, in the plan's words (ADD-SERVER.md 5.6)") {
    const auto away = ssh::agent_unreachable_problem();
    CHECK(away.what == "grab can't reach an SSH agent on this PC");
    CHECK(away.hint ==
          "Start the OpenSSH Authentication Agent service (in Services, or in an administrator PowerShell: `Get-Service ssh-agent | "
          "Set-Service -StartupType Automatic -PassThru | Start-Service`), or Pageant, or your key manager with its SSH agent turned "
          "on. Then add your key with ssh-add. Without ssh-add.exe (OpenSSH Client not installed): choose Key file instead.");
    CHECK(ssh::agent_empty_problem({}).what == "ssh-agent holds no keys");
    CHECK(ssh::agent_empty_problem({}).hint == R"(Add yours with: `ssh-add C:\Users\you\.ssh\id_ed25519`)");
    CHECK(ssh::agent_key_missing_problem("SHA256:x").what == "ssh-agent doesn't hold the key this server uses (SHA256:x)");
    const auto silent = ssh::agent_wont_sign_problem({.type = "ssh-ed25519", .fingerprint = "SHA256:x", .comment = "me@laptop"});
    CHECK(silent.what == "ssh-agent didn't sign with the key me@laptop: it may be locked or waiting for your approval");
    CHECK(silent.hint == "Unlock it or approve the request, then try again. Nothing was refused by the server.");
    CHECK(silent.detail == "ssh-ed25519 SHA256:x");
    CHECK(ssh::agent_wont_sign_problem({.type = "ssh-ed25519", .fingerprint = "SHA256:x", .comment = ""}).what.contains("the key SHA256:x:"));
    CHECK(ssh::no_secret_problem(saved).hint == "Edit Box and choose how to log in.");
    CHECK(away.detail.empty());
    CHECK(ssh::agent_unreachable_problem("asked x").detail == "asked x");
    CHECK(ssh::agent_empty_problem({}, "asked x").detail == "asked x");
    for (const auto& p : {away, ssh::agent_empty_problem({}), ssh::agent_key_missing_problem("SHA256:x"), silent, ssh::no_secret_problem(typed)}) {
        CHECK(p.stage == ssh::Stage::this_pc);
        CHECK(p.field == "auth");
        CHECK_FALSE(ssh::held(p));
        CHECK_FALSE(ssh::server_counted(p.kind));
    }
}

TEST_CASE("ssh words: the ssh-add command shown can be copied: quoted for its spaces, never a name that means more to a console") {
    const auto shown = [](std::string_view name) { return ssh::add_command(util::path_from_utf8(name)); };
    const std::string example = R"(ssh-add C:\Users\you\.ssh\id_ed25519)";
    CHECK(shown(R"(C:\Users\me\.ssh\id_rsa)") == R"(ssh-add C:\Users\me\.ssh\id_rsa)");
    CHECK(shown("C:\\Users\\\u10D2\u10D8\u10DD\\.ssh\\id") == "ssh-add C:\\Users\\\u10D2\u10D8\u10DD\\.ssh\\id");
    CHECK(shown(R"(C:\Users\A B\.ssh\id)") == R"(ssh-add "C:\Users\A B\.ssh\id")");
    CHECK(shown(R"(C:\k\a&calc)") == R"(ssh-add "C:\k\a&calc")");
    CHECK(shown(R"(C:\k\a;b)") == R"(ssh-add "C:\k\a;b")");
    for (const std::string odd : {"", "C:\\k\\$(calc)", "C:\\k\\`x", "C:\\k\\%PATH%", "C:\\k\\it's", "C:\\k\\a\u201Dx", "C:\\k\\a\u2019x",
                                  "C:\\k\\a\u202Eb", "C:\\k\\a\u200Bb"}) {
        CAPTURE(odd);
        CHECK(shown(odd) == example);
    }
}

TEST_CASE("ssh words: a name that isn't known, and a DNS that didn't answer or a PC with no network (ADD-SERVER.md 5.6)") {
    const auto none = ssh::lookup_problem(typed, WSAHOST_NOT_FOUND, true);
    CHECK(none.stage == ssh::Stage::reach);
    CHECK(none.kind == Kind::no_such_name);
    CHECK(none.what == "can't find the server box.example: no such name");
    CHECK(none.hint == "Check the spelling. Give the host name alone: no sftp://, no user@, no :port.");
    CHECK(none.field == "host");
    CHECK(none.detail.starts_with("looking up box.example: 11001 ("));
    CHECK(ssh::lookup_problem(typed, WSANO_DATA, true).kind == Kind::no_such_name); // the name has no address
    CHECK(ssh::lookup_problem(saved, WSAHOST_NOT_FOUND, true).what ==
          "can't find the server Box (u123@box.example:23): no such name");

    for (const auto& p : {ssh::lookup_problem(typed, WSATRY_AGAIN, true),
                          // Windows says "no such host" with no network too.
                          ssh::lookup_problem(typed, WSAHOST_NOT_FOUND, false)}) {
        CHECK(p.kind == Kind::lookup_failed);
        CHECK(p.what == "can't look up box.example: this PC's DNS didn't answer");
        CHECK(p.hint == "Check that this PC is online, and on the VPN the server needs, if any.");
        CHECK(p.field == "host");
    }
    CHECK(ssh::lookup_problem(typed, WSAHOST_NOT_FOUND, false).detail.ends_with("; this PC has no network"));
    // Any other code isn't a DNS that didn't answer: Windows' reason, the code in the details.
    for (const int code : {WSANO_RECOVERY, WSAEAFNOSUPPORT}) {
        const auto p = ssh::lookup_problem(typed, code, true);
        CHECK(p.kind == Kind::lookup_failed);
        CHECK(p.what.starts_with("can't look up box.example: "));
        CHECK(p.what.size() > std::string_view("can't look up box.example: ").size());
        CHECK(p.what.find("DNS didn't answer") == std::string::npos);
        CHECK_FALSE(p.what.ends_with('.'));
        CHECK(p.hint == "Check that this PC is online, and on the VPN the server needs, if any.");
        CHECK(p.detail.starts_with(std::format("looking up box.example: {} (", code)));
    }
}

TEST_CASE("ssh words: refused without a cause, no answer with the whole wait and each address, no route (ADD-SERVER.md 5.6)") {
    using A = std::vector<ssh::Attempt>;
    const auto said = [](const ssh::About& a, const A& tried) { return ssh::connect_problem(a, tried, std::nullopt); };
    const auto refused = said(typed, {{.address = "203.0.113.7", .error = WSAECONNREFUSED, .waited = 2s}});
    CHECK(refused.kind == Kind::connection_refused);
    CHECK(refused.what == "box.example refused the connection on port 23");
    CHECK(refused.hint == std::format("Check the port your provider gives (SSH's usual port is 22) and that the SSH server is "
                                      "running. {}",
                                      blocked_hint));
    CHECK(refused.field == "port");
    CHECK(refused.detail.starts_with("203.0.113.7:23: 10061 ("));
    CHECK(refused.what.find("10061") == std::string::npos);
    CHECK(said(saved, {{.address = "203.0.113.7", .error = WSAECONNREFUSED}}).what ==
          "Box (u123@box.example:23) refused the connection on port 23");

    const auto silent = said(typed, {{.address = "203.0.113.7", .error = 0, .waited = 30s}});
    CHECK(silent.kind == Kind::no_answer);
    CHECK(silent.what == "box.example:23 didn't answer within 30 s");
    CHECK(silent.hint == "Check the address and port. A firewall may be dropping the connection, or the server is off. A server "
                         "that blocks an address for a while after failed logins looks the same: wait and try again.");
    CHECK(silent.field == "host");
    CHECK(silent.detail == "203.0.113.7:23: no answer in 30 s");
    // Windows gives up by itself before a longer limit: the time it really took.
    CHECK(said(typed, {{.address = "203.0.113.7", .error = WSAETIMEDOUT, .waited = 21'043ms}}).what ==
          "box.example:23 didn't answer within 21 s");
    CHECK(said(typed, {{.address = "203.0.113.7", .error = 0, .waited = 2min}}).what == "box.example:23 didn't answer within 2 min");
    CHECK(said(six, {{.address = "2001:db8::1", .error = 0, .waited = 10s}}).what == "[2001:db8::1]:22 didn't answer within 10 s");
    // Several addresses: the total, and each one tried.
    const auto both = said(typed, {{.address = "2001:db8::1", .error = 0, .waited = 10s},
                                   {.address = "203.0.113.7", .error = 0, .waited = 10s}});
    CHECK(both.what == "box.example:23 didn't answer within 20 s (tried 2001:db8::1 and 203.0.113.7)");
    CHECK(both.detail == "[2001:db8::1]:23: no answer in 10 s; 203.0.113.7:23: no answer in 10 s");
    CHECK(said(typed, {{.address = "a::1", .error = WSAENETUNREACH},
                       {.address = "1.1.1.1", .error = 0, .waited = 1s},
                       {.address = "1.1.1.2", .error = 0, .waited = 1s},
                       {.address = "1.1.1.3", .error = 0, .waited = 1s},
                       {.address = "1.1.1.4", .error = 0, .waited = 1s},
                       {.address = "1.1.1.5", .error = 0, .waited = 1s}})
              .what == "box.example:23 didn't answer within 5 s (tried a::1, 1.1.1.1, 1.1.1.2, 1.1.1.3 and 2 more)");
    // One that refused is the surest answer, whatever the other did.
    CHECK(said(typed, {{.address = "2001:db8::1", .error = 0, .waited = 10s},
                       {.address = "203.0.113.7", .error = WSAECONNREFUSED}})
              .kind == Kind::connection_refused);

    for (const int code : {WSAEHOSTUNREACH, WSAENETUNREACH}) {
        const auto away = said(typed, {{.address = "203.0.113.7", .error = code}});
        CHECK(away.kind == Kind::no_route);
        CHECK(away.what.starts_with("this PC has no route to box.example ("));
        CHECK(away.what.ends_with(")"));
        CHECK(away.what.find(".)") == std::string::npos); // Windows' sentence without its period
        CHECK(away.hint == "Check the network or VPN.");
        CHECK(away.field == "host");
        CHECK(away.detail.starts_with(std::format("203.0.113.7:23: {} (", code)));
    }
    // Anything else: Windows' reason, with its code only in the details.
    const auto other = said(typed, {{.address = "203.0.113.7", .error = WSAEACCES}});
    CHECK(other.kind == Kind::other);
    CHECK(other.what.starts_with("can't reach box.example:23: "));
    CHECK(other.what.find("10013") == std::string::npos);
    CHECK(other.detail.starts_with("203.0.113.7:23: 10013 ("));
    CHECK(other.hint == "A firewall or security program on this PC may be blocking grab.");
    CHECK(said(typed, {{.address = "203.0.113.7", .error = WSAENOBUFS}}).hint.empty());
    CHECK(said(typed, {}).what == "can't reach box.example:23: it has no address this PC can use");
}

TEST_CASE("ssh words: what a server said before its hello: nothing, a close, a gate's words, or another protocol's (ADD-SERVER.md 5.6)") {
    const auto said = [](std::string_view head, bool closed) {
        return ssh::no_hello_problem(typed, {.head = head, .closed = closed, .waited = 30s, .library = "libssh2 -13: x"}, std::nullopt);
    };
    const auto silent = said("", false);
    CHECK(silent.kind == Kind::silent);
    CHECK(silent.what == "box.example:23 accepted the connection but said nothing for 30 s");
    CHECK(silent.hint == "Check the port: an SSH server greets at once.");
    CHECK(silent.field == "port");
    CHECK(silent.detail == "libssh2 -13: x");
    CHECK(ssh::no_hello_problem(six, {.waited = 1500ms, .library = ""}, std::nullopt).what ==
          "[2001:db8::1]:22 accepted the connection but said nothing for 2 s");

    const auto closed = said("", true);
    CHECK(closed.kind == Kind::closed_early);
    CHECK(closed.what == "box.example:23 closed the connection before saying anything");
    CHECK(closed.hint == "Is this the SSH port? A server can also turn connections away for a while: too many at once, or this "
                         "PC's address blocked after failed logins.");
    CHECK(closed.field == "port");

    for (const std::string_view gate : {"Not allowed at this time\r\n", "Exceeded MaxStartups\r\n", "Too many connections"}) {
        const auto p = said(gate, true);
        CHECK(p.kind == Kind::turned_away);
        CHECK(p.what == std::format("box.example turned grab away: it said \"{}\"", util::trim(gate)));
        CHECK(p.hint == "Too many connections at once, or this PC's address is blocked for a while. Wait a minute and try again. "
                        "If these aren't an SSH server's words, check the port.");
        CHECK(p.field.empty());
    }

    const std::string not_ssh_hint = "Check the port: grab needs the server's SSH port, not a web or FTP port.";
    using Case = std::tuple<std::string, std::string, bool>; // what it sent, as it is quoted, whether it closed
    for (const auto& [head, quoted, closes] : std::vector<Case>{
             {"HTTP/1.1 400 Bad Request\r\nServer: nginx\r\n\r\n", "HTTP/1.1 400 Bad Request Server: nginx", true},
             {"<!DOCTYPE HTML>\n<html>", "<!DOCTYPE HTML> <html>", true},
             {"220 ftp.example ready\r\n", "220 ftp.example ready", true},
             {"220-welcome\r\n", "220-welcome", true},
             {"* OK IMAP4 ready\r\n", "* OK IMAP4 ready", true},
             {"+OK POP3\r\n", "+OK POP3", true},
             {"-ERR unknown command\r\n", "-ERR unknown command", true},
             {"RFB 003.008\n", "RFB 003.008", true},
             {std::string("J\0\0\0\n8.0.36\0", 12), "J 8.0.36", true}, // bytes that aren't text
             {"hello, I stay\r\n", "hello, I stay", false},            // words, and it stayed: no gate
         }) {
        CAPTURE(quoted);
        const auto p = said(head, closes);
        CHECK(p.kind == Kind::not_ssh);
        CHECK(p.what == std::format("box.example:23 answered, but not as an SSH server: it said \"{}\"", quoted));
        CHECK(p.hint == not_ssh_hint);
        CHECK(p.field == "port");
    }
    // A hello cut short is an SSH server's: neither a gate's words nor another protocol's.
    for (const std::string_view head : {"SSH-2.0-OpenSSH_9.6", "Welcome\r\n\rSSH-2.0-Open"}) {
        CAPTURE(head);
        const auto cut = said(head, true);
        CHECK(cut.kind == Kind::closed_early);
        CHECK(cut.what == "box.example:23 began its SSH hello, then closed the connection");
        CHECK(cut.hint == closed.hint);
        const auto stopped = said(head, false);
        CHECK(stopped.kind == Kind::other);
        CHECK(stopped.what == "box.example:23 began its SSH hello and stopped");
        CHECK_FALSE(stopped.hint.empty());
    }
    CHECK(said("not SSH-2.0 here", true).kind == Kind::turned_away); // only at a line's start

    // A link lost on this PC's side is never the server closing; the server's reset is. The socket's
    // code goes to the details.
    const auto ended = [](std::string_view head, int error) {
        return ssh::no_hello_problem(typed, {.head = head, .closed = true, .waited = 30s, .library = "libssh2 -13: x", .error = error},
                                     std::nullopt);
    };
    for (const int code : {WSAETIMEDOUT, WSAENETRESET}) {
        for (const std::string_view head : {"", "Not allowed at this time\r\n", "SSH-2.0-Open"}) {
            CAPTURE(code);
            const auto p = ended(head, code);
            CHECK(p.kind == Kind::other);
            CHECK(p.what.starts_with("the connection to box.example:23 was lost before its SSH hello ("));
            CHECK(p.what.find(std::to_string(code)) == std::string::npos);
            CHECK(p.hint == "Check this PC's network, then try again."); // nothing of a port or a block
            CHECK(p.detail.starts_with(std::format("libssh2 -13: x; socket {} (", code)));
        }
        const auto later = ssh::handshake_closed_problem(typed, code, "libssh2 -5: y");
        CHECK(later.kind == Kind::other);
        CHECK(later.what.starts_with("the connection to box.example:23 was lost during the SSH handshake ("));
        CHECK(later.detail.starts_with(std::format("libssh2 -5: y; socket {} (", code)));
    }
    CHECK(ended("", WSAECONNRESET).kind == Kind::closed_early);
    CHECK(ended("", WSAECONNRESET).detail.starts_with("libssh2 -13: x; socket 10054 ("));
    CHECK(ended("Not allowed at this time\r\n", WSAECONNRESET).kind == Kind::turned_away);
    const auto shut = ssh::handshake_closed_problem(typed, 0, "libssh2 -5: y");
    CHECK(shut.kind == Kind::closed_early);
    CHECK(shut.what == "box.example:23 closed the connection during the SSH handshake");
    CHECK(shut.hint == closed.hint);
    CHECK(shut.field == "port");
    CHECK(shut.detail == "libssh2 -5: y");
    CHECK(ssh::handshake_closed_problem(typed, WSAECONNRESET, "x").kind == Kind::closed_early);
    // 10053 is what a server that closed looks like too (past MaxStartups): its words stay a gate's, and
    // with none, no word of who ended it.
    CHECK(ended("Exceeded MaxStartups\r\n", WSAECONNABORTED).kind == Kind::turned_away);
    CHECK(ended("Exceeded MaxStartups\r\n", WSAECONNABORTED).what == "box.example turned grab away: it said \"Exceeded MaxStartups\"");
    CHECK(ended("", WSAECONNABORTED).kind == Kind::closed_early);
    CHECK(ended("", WSAECONNABORTED).what == "the connection to box.example:23 ended before it said anything");
    CHECK(ended("", WSAECONNABORTED).hint == closed.hint);
    const auto either = ssh::handshake_closed_problem(typed, WSAECONNABORTED, "libssh2 -5: y");
    CHECK(either.kind == Kind::closed_early);
    CHECK(either.what == "the connection to box.example:23 ended during the SSH handshake");
    CHECK(either.hint == closed.hint);
    CHECK(either.detail.starts_with("libssh2 -5: y; socket 10053 ("));

    // Nothing of it can be shown (a TLS alert): said without a quote.
    CHECK(said(std::string_view("\x15\x03\x01\x00\x02\x02\x16", 7), true).what ==
          "box.example:23 answered, but not as an SSH server");
    // At most 60 characters of it, on one line, no control sequence.
    const auto page = said("HTTP/1.1 200 OK\r\n\x1b[2J" + std::string(500, 'y'), true);
    CHECK(page.what.size() - page.what.find('"') == 62); // and its two quotes
    CHECK(std::ranges::all_of(page.what, [](char ch) { return ch >= ' ' && ch < 0x7F; }));
}

TEST_CASE("ssh words: this run's refused logins are kept by host and port for 15 minutes, and said first where a block would show (ADD-SERVER.md 5.6)") {
    const auto at = system_clock::now();
    ssh::note_refused_login("Record.Example", 2222, at);
    CHECK(ssh::refused_lately("record.example", 2222, at) == at); // a host name's case doesn't matter
    CHECK(ssh::refused_lately("record.example", 2222, at + 15min) == at);
    CHECK_FALSE(ssh::refused_lately("record.example", 2222, at + 15min + 1s));
    CHECK_FALSE(ssh::refused_lately("record.example", 22, at)); // another port
    CHECK_FALSE(ssh::refused_lately("other.example", 2222, at));
    ssh::note_refused_login("record.example", 2222, at + 10min); // the last one counts
    CHECK(ssh::refused_lately("record.example", 2222, at + 20min) == at + 10min);
    ssh::forget_refused_login("record.example", 2222); // a login there worked
    CHECK_FALSE(ssh::refused_lately("record.example", 2222, at));

    const std::string first = held_off(at);
    const std::vector<ssh::Attempt> no{{.address = "203.0.113.7", .error = WSAECONNREFUSED}};
    const std::vector<ssh::Attempt> none{{.address = "203.0.113.7", .error = 0, .waited = 10s}};
    const std::vector<ssh::Attempt> away{{.address = "203.0.113.7", .error = WSAENETUNREACH}};
    const auto refused = ssh::connect_problem(typed, no, at);
    CHECK(refused.what == first + "box.example refused the connection on port 23");
    CHECK(refused.kind == Kind::connection_refused);
    CHECK(ssh::connect_problem(typed, none, at).what == first + "box.example:23 didn't answer within 10 s");
    CHECK(ssh::no_hello_problem(typed, {.closed = true, .library = ""}, at).what ==
          first + "box.example:23 closed the connection before saying anything");
    // Not where a block wouldn't look like that.
    CHECK(ssh::connect_problem(typed, away, at).what.starts_with("this PC has no route"));
    CHECK(ssh::no_hello_problem(typed, {.closed = false, .waited = 1s, .library = ""}, at).what.starts_with("box.example:23 accepted"));
    CHECK(ssh::no_hello_problem(typed, {.head = "HTTP/1.1 400 x", .closed = true, .library = ""}, at).what.starts_with("box.example:23 answered"));
}

// ---- the login (chunk 3b) --------------------------------------------------------------------------------

namespace {

using With = ssh::LoginWay::With;

constexpr std::string_view for_that_user = "~/.ssh/authorized_keys for that user on the server.";

// The words of a login that ended with `ways` alone.
ssh::Problem said_of(std::vector<ssh::LoginWay> ways, const ssh::About& about = typed) {
    return ssh::login_problem(about, ssh::LoginFacts{.ways = std::move(ways)});
}

ssh::LoginWay agent_way(std::size_t offered, std::string key = "work@pc", ssh::LoginWay::Only only = ssh::LoginWay::Only::no,
                        std::size_t holds = 0) {
    return {.kind = Kind::agent_keys_refused, .with = With::agent, .key = std::move(key), .holds = std::max<std::size_t>(holds, offered), .offered = offered, .only = only};
}

} // namespace

TEST_CASE("ssh words: a refused password says to check both, names a space at its ends and nothing else of it (ADD-SERVER.md 5.6)") {
    const std::string check = "Check both; they are case-sensitive. Servers don't say which of the two is wrong.";
    const std::string second = " A server that also asks for a second step looks the same: grab can't answer two-step logins.";
    ssh::LoginFacts facts;
    facts.ways.push_back({.kind = Kind::password_refused, .methods = "password", .library = "libssh2 -18: Authentication failed"});
    auto p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example didn't accept this user name and password");
    CHECK(p.hint == check + second);
    CHECK(p.field == "secret");
    CHECK(p.stage == ssh::Stage::login);
    CHECK(p.kind == Kind::password_refused);
    CHECK(p.detail == "libssh2 -18: Authentication failed");
    CHECK(ssh::held(p));
    // A saved server's, met far from the form.
    p = ssh::login_problem(saved, facts);
    CHECK(p.what == "Box (u123@box.example:23) didn't accept this user name and password");
    CHECK(p.hint == check + second + " Edit Box to change them.");
    struct Row {
        bool first;
        bool last;
        std::string_view said;
    };
    for (const auto& row : {Row{.first = true, .last = false, .said = "starts"}, Row{.first = false, .last = true, .said = "ends"},
                            Row{.first = true, .last = true, .said = "starts and ends"}}) {
        facts.space_first = row.first;
        facts.space_last = row.last;
        CHECK(ssh::login_problem(typed, facts).hint == check + std::format(" The password you typed {} with a space.", row.said) + second);
    }
}

TEST_CASE("ssh words: a login the server takes no password for, asks more for, or whose password has expired (ADD-SERVER.md 5.6)") {
    // The methods are the server's own words: printable, on one line, capped.
    auto p = said_of({{.kind = Kind::no_password_method, .methods = "publickey,hostbased"}});
    CHECK(p.what == "box.example doesn't take passwords for u: it offers publickey, hostbased");
    CHECK(p.hint == "Log in with a key file or ssh-agent instead. The password was not sent.");
    CHECK(p.field == "auth");
    CHECK(p.kind == Kind::no_password_method);
    CHECK(ssh::held(p));
    CHECK_FALSE(ssh::server_counted(p.kind)); // nothing was refused: the network words never blame it
    p = said_of({{.kind = Kind::no_password_method, .methods = "hostbased"}});
    CHECK(p.hint == "grab logs in with a password or a key, and the server offers neither. The password was not sent.");
    CHECK(said_of({{.kind = Kind::no_password_method}}).what == "box.example doesn't take passwords for u");
    p = said_of({{.kind = Kind::no_password_method, .methods = "a\x1b[31m\r\nb," + std::string(500, 'x')}});
    CHECK(p.what == "box.example doesn't take passwords for u: it offers a [31m b, " + std::string(ssh::prompt_most - 10, 'x'));

    p = said_of({{.kind = Kind::more_than_password, .prompts = {"Verification code: "}}});
    CHECK(p.what == "box.example asks for more than a password (\"Verification code:\")");
    CHECK(p.hint == "grab can't answer two-step logins. Use a key file or ssh-agent if the server allows.");
    CHECK(p.field == "auth");
    CHECK(p.kind == Kind::more_than_password);
    CHECK(said_of({{.kind = Kind::more_than_password, .prompts = {"Password: ", "Code\x07\n: "}}}).what ==
          "box.example asks for more than a password (\"Password:\", \"Code :\")");
    CHECK(said_of({{.kind = Kind::more_than_password, .prompts = {"\r\n\x1b", " "}}}).what ==
          "box.example asks for more than a password"); // prompts that say nothing
    // Capped over all of them, in characters.
    p = said_of({{.kind = Kind::more_than_password, .prompts = {"\u10D0" + std::string(100, 'a'), std::string(100, 'b'), "c"}}});
    CHECK(p.what == std::format("box.example asks for more than a password (\"\u10D0{}\", \"{}\")", std::string(100, 'a'),
                                std::string(ssh::prompt_most - 101, 'b')));

    p = said_of({{.kind = Kind::password_expired}});
    CHECK(p.what == "box.example says the password of u has expired");
    CHECK(p.hint == "Change it on a terminal (`ssh -p 23 u@box.example`), then enter the new one here.");
    CHECK(p.field == "secret");
    CHECK(ssh::held(p));
    CHECK(said_of({{.kind = Kind::password_expired}}, saved).hint ==
          "Change it on a terminal (`ssh -p 23 u123@box.example`), then edit Box and enter the new one.");
    // No command to copy where it could mean something else in a console, or wouldn't reach the server.
    for (const std::string_view user : {"-oProxyCommand=x", "a b", "a;b", "$(x)", "u\u200B", ""}) {
        CAPTURE(user);
        auto odd = typed;
        odd.user = user;
        CHECK(said_of({{.kind = Kind::password_expired}}, odd).hint == "Change it in a terminal on the server, then enter the new one here.");
    }
    auto behind = typed;
    behind.direct = false;
    CHECK(said_of({{.kind = Kind::password_expired}}, behind).hint == "Change it in a terminal on the server, then enter the new one here.");
}

TEST_CASE("ssh words: a refused key names the key and where its public half goes; the agent's, how many or which (ADD-SERVER.md 5.6)") {
    auto p = said_of({{.kind = Kind::key_refused, .with = With::key_file, .key = "id_ed25519"}});
    CHECK(p.what == "box.example didn't accept the key id_ed25519 for u");
    CHECK(p.hint == std::format("Its public half (id_ed25519.pub) must be in {}", for_that_user));
    CHECK(p.field == "keyFile");
    CHECK(p.kind == Kind::key_refused);
    CHECK(ssh::held(p));
    p = said_of({{.kind = Kind::key_refused, .with = With::stored_key}});
    CHECK(p.what == "box.example didn't accept the key kept in grab's store for u");
    CHECK(p.hint == std::format("Its public half must be in {}", for_that_user));

    // The number offered, and never one of a key kept back (agent_key, key_file).
    p = said_of({agent_way(3)});
    CHECK(p.what == "box.example accepted none of ssh-agent's 3 keys for u");
    CHECK(p.hint == std::format("Add the key the server knows with ssh-add, or put the public half of one of these in {}", for_that_user));
    CHECK(p.field == "auth");
    CHECK(p.kind == Kind::agent_keys_refused);
    p = said_of({agent_way(1)});
    CHECK(p.what == "box.example didn't accept ssh-agent's only key, work@pc, for u");
    CHECK(p.hint == std::format("Add the key the server knows with ssh-add, or put the public half of this one in {}", for_that_user));
    for (const auto& [only, name] : {std::pair{ssh::LoginWay::Only::agent_key, "agent_key"}, std::pair{ssh::LoginWay::Only::key_file, "key_file"}}) {
        p = said_of({agent_way(1, "SHA256:abc", only)});
        CHECK(p.what == "box.example didn't accept ssh-agent's key SHA256:abc for u");
        CHECK(p.hint == std::format("Only this key was offered, the one the server's {} names. Its public half must be in {}", name, for_that_user));
    }
    // The connection ended before the others had their turn: never "only", nor as if there were no more.
    ssh::LoginFacts cut{.ways = {agent_way(1, "work@pc", ssh::LoginWay::Only::no, 3)}, .lost = true};
    p = ssh::login_problem(typed, cut);
    CHECK(p.what == "box.example didn't accept the first of ssh-agent's 3 keys, work@pc, for u; it closed the connection during the login");
    CHECK(p.hint == "The login ended before the other keys were offered. Name the right one in grab.conf, as agent_key = SHA256:... "
                    "(`ssh-add -l` lists them).");
    cut.ways = {agent_way(2, "work@pc", ssh::LoginWay::Only::no, 7)};
    CHECK(ssh::login_problem(typed, cut).what ==
          "box.example accepted none of the first 2 of ssh-agent's 7 keys for u; it closed the connection during the login");
    // A key's comment is whatever made the key: quoted like a server's words. So is a file's name.
    CHECK(said_of({agent_way(1, "a\x1b]0;x\x07\nb\u202Ec")}).what == "box.example didn't accept ssh-agent's only key, a ]0;x b c, for u");
    CHECK(said_of({{.kind = Kind::key_refused, .with = With::key_file, .key = std::string(300, 'k')}}).what ==
          std::format("box.example didn't accept the key {} for u", std::string(ssh::prompt_most, 'k')));
}

TEST_CASE("ssh words: a login the server ends after too many tries, several ways that failed, and any other end of it (ADD-SERVER.md 5.6)") {
    const ssh::Disconnect many{.reason = 2, .words = "Too many authentication failures"};
    ssh::LoginFacts facts;
    facts.ways.push_back(agent_way(6));
    facts.ways.back().holds = 7;
    facts.ways.back().library = "ssh-ed25519 SHA256:x: libssh2 -13: socket disconnect";
    facts.ended = many;
    facts.lost = true; // the socket went with it
    auto p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example ended the login after too many tries (\"Too many authentication failures\")");
    CHECK(p.hint == "ssh-agent holds 7 keys, and the server counts each one it is offered. Name the right one in grab.conf, as "
                    "agent_key = SHA256:... (`ssh-add -l` lists them).");
    CHECK(p.field == "auth");
    CHECK(p.kind == Kind::too_many_tries);
    CHECK(ssh::held(p));
    CHECK(p.detail == "ssh-ed25519 SHA256:x: libssh2 -13: socket disconnect; disconnect 2: Too many authentication failures");
    // A second key it takes no try of.
    facts.ways = {agent_way(1, "k", ssh::LoginWay::Only::no, 2)};
    CHECK(ssh::login_problem(typed, facts).hint.starts_with("ssh-agent holds 2 keys, and"));
    // More than one way, none of them an agent's with keys to choose from.
    facts.ways = {{.kind = Kind::key_refused, .with = With::key_file, .key = "id_x"}, {.kind = Kind::password_refused}};
    p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example ended the login after too many tries (\"Too many authentication failures\")");
    CHECK(p.hint == "It allows few tries in one login: keep only the way to log in that it takes.");
    // The only try there was (a server's MaxAuthTries of 1): its own words, hint and field, and that the login ended.
    const std::string ending = "; it ended the login (\"Too many authentication failures\")";
    struct One {
        ssh::LoginWay way;
        std::string_view what;
        std::string_view hint;
        std::string_view field;
    };
    for (const auto& one : {One{.way = {.kind = Kind::password_refused}, .what = "didn't accept this user name and password",
                                .hint = "Check both;", .field = "secret"},
                            One{.way = {.kind = Kind::key_refused, .with = With::key_file, .key = "id_x"},
                                .what = "didn't accept the key id_x for u", .hint = "Its public half (id_x.pub)", .field = "keyFile"},
                            One{.way = {.kind = Kind::key_refused, .with = With::stored_key},
                                .what = "didn't accept the key kept in grab's store for u", .hint = "Its public half", .field = "auth"},
                            One{.way = agent_way(1), .what = "didn't accept ssh-agent's only key, work@pc, for u",
                                .hint = "Add the key the server knows", .field = "auth"},
                            One{.way = agent_way(1, "k", ssh::LoginWay::Only::agent_key, 7), .what = "didn't accept ssh-agent's key k for u",
                                .hint = "Only this key was offered", .field = "auth"}}) {
        facts.ways = {one.way};
        p = ssh::login_problem(typed, facts);
        CHECK(p.what == "box.example " + std::string(one.what) + ending);
        CHECK_MESSAGE(p.hint.starts_with(one.hint), p.hint);
        CHECK(p.field == one.field);
        CHECK(p.kind == one.way.kind);
        CHECK(ssh::held(p)); // refused all the same
        CHECK(ssh::server_counted(p.kind));
    }
    // The words alone, with nothing refused before them, are no refused login: nothing keeps the next caller.
    facts.ways = {{.kind = Kind::other}};
    p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example ended the login (\"Too many authentication failures\")");
    CHECK(p.kind == Kind::other);
    CHECK_FALSE(ssh::held(p));

    // Several ways: each its sentence, the first one's hint and field; the first the server counted is kept.
    facts = {};
    facts.ways = {agent_way(2), {.kind = Kind::key_refused, .with = With::key_file, .key = "id_x"}, {.kind = Kind::password_refused}};
    p = ssh::login_problem(saved, facts);
    CHECK(p.what == "Box (u123@box.example:23) accepted none of ssh-agent's 2 keys for u123; it didn't accept the key id_x for u123; "
                    "it didn't accept this user name and password");
    CHECK(p.hint.starts_with("Add the key the server knows with ssh-add"));
    CHECK(p.field == "auth");
    CHECK(p.kind == Kind::agent_keys_refused);
    facts.ways = {{.kind = Kind::key_refused, .with = With::key_file, .key = "id_x"}, {.kind = Kind::no_password_method, .methods = "publickey"}};
    CHECK(ssh::login_problem(typed, facts).kind == Kind::key_refused);
    // What ended on this PC is told apart from what the server answered.
    facts = {};
    facts.ways = {{.kind = Kind::password_refused}};
    facts.here = {ssh::agent_unreachable_problem("no pipe")};
    p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example didn't accept this user name and password; on this PC: grab can't reach an SSH agent on this PC");
    CHECK(p.detail == "no pipe");
    facts.ways.clear();
    p = ssh::login_problem(typed, facts);
    CHECK(p == ssh::agent_unreachable_problem("no pipe")); // nothing was asked of the server

    // Ended with other words, closed, or the link lost: never said as refused.
    const ssh::LoginWay cut{.kind = Kind::other, .library = "libssh2 -13: socket disconnect"};
    p = ssh::login_problem(typed, {.ways = {cut}, .ended = ssh::Disconnect{.reason = 11, .words = "Bye\r\n\x1b[2J\u202E" + std::string(100, 'z')}});
    CHECK(p.what == std::format("box.example ended the login (\"Bye [2J {}\")", std::string(52, 'z')));
    CHECK(p.detail == "libssh2 -13: socket disconnect; disconnect 11: Bye [2J " + std::string(100, 'z'));
    CHECK(ssh::login_problem(typed, {.ways = {cut}, .ended = ssh::Disconnect{.reason = 11}}).what == "box.example ended the login");
    // After the login, inside the words of what failed for it.
    CHECK(ssh::ended_connection({.reason = 11, .words = "Going\r\ndown\x07"}) == "the server ended the connection (\"Going down\")");
    CHECK(ssh::ended_connection({.reason = 11}) == "the server ended the connection");
    p = ssh::login_problem(typed, {.ways = {cut}, .lost = true});
    CHECK(p.what == "box.example closed the connection during the login");
    p = ssh::login_problem(typed, {.ways = {cut}, .lost = true, .error = WSAENETRESET});
    CHECK_MESSAGE(p.what.starts_with("the connection to box.example:23 was lost during the login ("), p.what);
    CHECK(p.hint == "Check this PC's network, then try again.");
    for (const auto& way : {cut, ssh::LoginWay{.kind = Kind::other, .with = With::key_file, .key = "id_x"}}) {
        CHECK_FALSE(ssh::held(ssh::login_problem(typed, {.ways = {way}, .lost = true})));
    }
}

TEST_CASE("ssh words: a login's banner and the server's last words go to the details only, on one line (ADD-SERVER.md 5.6)") {
    ssh::LoginFacts facts;
    facts.ways.push_back({.kind = Kind::password_refused, .library = "libssh2 -18: x"});
    facts.banner = "Welcome\r\n\x1b[2J\x9b" "31m to \u202Ebox\n" + std::string(3000, 'w');
    const auto p = ssh::login_problem(typed, facts);
    CHECK(p.what == "box.example didn't accept this user name and password");
    CHECK_FALSE(p.hint.contains("Welcome"));
    const std::string start = "libssh2 -18: x; the server's banner: Welcome [2J";
    CHECK_MESSAGE(p.detail.starts_with(start), p.detail);
    CHECK(p.detail.size() < 1100);
    CHECK_FALSE(p.detail.contains('\n'));
    CHECK_FALSE(p.detail.contains('\x1b'));
    CHECK_FALSE(p.detail.contains("\u202E"));
    facts.banner = "\r\n \x07";
    CHECK(ssh::login_problem(typed, facts).detail == "libssh2 -18: x"); // one that says nothing
}

TEST_CASE("ssh words: a login's error is said again for another path to the same server, in that one's words (ADD-SERVER.md 5.9)") {
    auto facts = std::make_shared<ssh::LoginFacts>();
    facts->ways.push_back({.kind = Kind::password_refused});
    auto e = ssh::login_error(typed, facts);
    CHECK(e.kind == budget::Failure::fatal);
    CHECK(e.step == ssh::LoginStep::login);
    CHECK(std::string_view(e.what()) == "box.example didn't accept this user name and password");
    e.refused_at = system_clock::now();
    e.remembered = true;
    const auto again = ssh::said_for(saved, e);
    CHECK(std::string_view(again.what()) == "Box (u123@box.example:23) didn't accept this user name and password");
    CHECK(again.problem.hint.ends_with(" Edit Box to change them."));
    CHECK(again.remembered);
    CHECK(again.refused_at == e.refused_at);
    const ssh::Error other(budget::Failure::other, "can't open a channel"); // not a login's: as it is
    CHECK(std::string_view(ssh::said_for(saved, other).what()) == "can't open a channel");
}

TEST_CASE("ssh words: after the login, no SFTP and a home folder that can't be listed; a changed host key says what shows it (ADD-SERVER.md 5.6, 5.11)") {
    auto p = ssh::no_sftp_problem(typed, "libssh2 -22: x");
    CHECK(p.what == "u can log in to box.example, but the server has no SFTP for that account");
    CHECK(p.hint == "The server's SFTP subsystem is off, or the account is shell-only or restricted. Ask the server's owner.");
    CHECK(p.field.empty());
    CHECK(p.stage == ssh::Stage::after_login);
    CHECK(p.kind == Kind::no_sftp);
    CHECK(p.detail == "libssh2 -22: x");
    CHECK_FALSE(ssh::held(p));
    CHECK(ssh::no_sftp_problem(saved).what == "u123 can log in to Box (u123@box.example:23), but the server has no SFTP for that account");
    p = ssh::home_problem("permission denied");
    CHECK(p.what == "logged in, but the home folder can't be listed: permission denied");
    CHECK(p.hint == "Set Search in to folders this user can read.");
    CHECK(p.field == "roots");
    CHECK(p.kind == Kind::home_unreadable);
    CHECK_FALSE(ssh::held(p));

    p = ssh::changed_key_problem(saved);
    CHECK(p.what == "Box (u123@box.example:23)'s host key has changed: grab won't log in until you trust it again");
    CHECK(p.hint == "Check it with Host key… on its card in Settings, or `grab server trust Box`.");
    CHECK(p.stage == ssh::Stage::reach);
    CHECK(p.kind == Kind::host_key_changed);
    CHECK(ssh::changed_key_problem({.server = "My Box", .user = "u", .host = "h", .port = 22}).hint ==
          "Check it with Host key… on its card in Settings, or `grab server trust \"My Box\"`.");
    // A jump host's, said where another server is: whose card.
    CHECK(ssh::changed_key_problem({.server = {}, .user = "u", .host = "h", .port = 22, .edit = "Main"}).hint ==
          "Check it with Host key… on Main's card in Settings, or `grab server trust Main`.");
    // Nothing in common: only the trusted kinds of key were offered, so it may have others now.
    CHECK(ssh::other_keys_hint(saved) ==
          "The server may have other host keys now. Check it with Host key… on its card in Settings, or `grab server trust Box`.");
    CHECK(ssh::other_keys_hint(typed).empty());
    CHECK(ssh::changed_key_problem(typed).hint == "Compare it with the server's own before you trust it."); // not saved: no command for it
    CHECK(ssh::unsupported_key_problem(saved, "ssh-dss").what == "grab can't check the kind of host key trusted for Box (u123@box.example:23) (ssh-dss)");
    CHECK(ssh::unsupported_key_problem(typed, "").what == "box.example offered a host key grab can't check");
}

TEST_CASE("ssh words: a saved name or user with a character that doesn't show is said with it marked, never raw") {
    const ssh::About odd{.server = "Bo\u200Bx", .user = "u\u202E1", .host = "box.example", .port = 23};
    const std::string name = "Bo\u27E8U+200B\u27E9x (u\u27E8U+202E\u27E91@box.example:23)";
    CHECK(ssh::named(odd) == name);
    const auto p = said_of({agent_way(2)}, odd);
    CHECK(p.what == name + " accepted none of ssh-agent's 2 keys for u\u27E8U+202E\u27E91");
    CHECK(said_of({{.kind = Kind::password_refused}}, odd).hint.ends_with(" Edit Bo\u27E8U+200B\u27E9x to change them."));
    CHECK(ssh::changed_key_problem(odd).hint ==
          "Check it with Host key… on its card in Settings, or `grab server trust Bo\u27E8U+200B\u27E9x`.");
}

TEST_CASE("ssh reach: a server that ends the connection itself during the handshake is quoted, in a login and in a scan (a fake server)") {
    // SSH_MSG_DISCONNECT, not encrypted yet: after the server's hello, in place of its KEXINIT.
    const auto disconnect = [](std::uint32_t reason, std::string_view words) {
        std::string payload(1, '\x01');
        test::put_u32(payload, reason);
        test::put_string(payload, words);
        test::put_string(payload, "");
        std::size_t pad = 8 - (payload.size() + 5) % 8;
        if (pad < 4) pad += 8;
        std::string packet;
        test::put_u32(packet, static_cast<std::uint32_t>(1 + payload.size() + pad));
        packet += static_cast<char>(pad);
        return packet + payload + std::string(pad, '\0');
    };
    const std::string packet = disconnect(12, "Too many users\r\n\x1b[2J");
    for (const bool scan : {false, true}) {
        CAPTURE(scan);
        const OneShotServer server(packet, Shot::banner_then_close);
        ssh::Problem p;
        if (scan) {
            p = scanned("127.0.0.1", unrefused(server.port));
        } else {
            const auto e = refused_by("127.0.0.1", unrefused(server.port));
            p = e.problem;
            // For the pool's rule: the server's own end, with its words.
            CHECK(e.ended);
            CHECK_FALSE(e.before_hello);
            CHECK(e.said == "Too many users [2J");
        }
        CHECK(p.what == std::format("127.0.0.1:{} closed the connection during the SSH handshake (\"Too many users [2J\")", server.port));
        CHECK(p.kind == Kind::closed_early);
        CHECK_MESSAGE(p.detail.ends_with("; disconnect 12: Too many users [2J"), p.detail);
        CHECK_FALSE(ssh::held(p));
    }
}

TEST_CASE("ssh words: a line of grab.log has what happened, the hint and the details; the command prints the first two") {
    const ssh::Problem p{.what = "x refused", .hint = "Check the port.", .field = "port", .detail = "1.2.3.4:1: 10061"};
    CHECK(ssh::log_fields("failed (other): ", p) ==
          std::vector<std::string>{"failed (other): x refused", "hint: Check the port.", "details: 1.2.3.4:1: 10061"});
    CHECK(ssh::error_lines(p) == std::vector<std::string>{"grab: error: x refused", "hint: Check the port."});
    // A failure without them: its words alone.
    const auto bare = ssh::problem_of(ssh::Error(budget::Failure::fatal, "can't open a channel"));
    CHECK(ssh::log_fields("failed (fatal): ", bare) == std::vector<std::string>{"failed (fatal): can't open a channel"});
    CHECK(ssh::error_lines(bare) == std::vector<std::string>{"grab: error: can't open a channel"});
}

TEST_CASE("ssh reach: a name's lookup and the connects end in the same words in a login and in a scan (injected, no network)") {
    std::vector<std::string> looked;
    std::vector<std::string> dialled;
    bool has_network = true;
    const FakeNetwork network({
        .look_up = [&](const std::string& name) -> std::optional<ssh::Network::Looked> {
            looked.push_back(name);
            if (name == "gone.example") return ssh::Network::Looked{.error = WSAHOST_NOT_FOUND, .addresses = {}};
            if (name == "slow.example") return ssh::Network::Looked{.error = WSATRY_AGAIN, .addresses = {}};
            if (name == "two.example") return ssh::Network::Looked{.error = 0, .addresses = {"2001:db8::1", "203.0.113.7"}};
            return ssh::Network::Looked{.error = 0, .addresses = {"203.0.113.9"}};
        },
        .dial = [&](const std::string& address, int port, milliseconds limit) -> std::optional<ssh::Network::Dialled> {
            dialled.push_back(proxy::address(address, port));
            if (address == "203.0.113.9") return ssh::Network::Dialled{.error = WSAENETUNREACH, .waited = 0ms};
            return ssh::Network::Dialled{.error = 0, .waited = limit};
        },
        .online = [&] { return has_network; },
    });
    CHECK(scanned("gone.example", 22).what == "can't find the server gone.example: no such name");
    const auto login = refused_by("gone.example", 22);
    CHECK(std::string_view(login.what()) == "can't find the server gone.example: no such name");
    CHECK(login.kind == budget::Failure::other);
    CHECK(login.problem == scanned("gone.example", 22)); // hint, field and details too
    CHECK(refused_by("gone.example", 22, "Box").problem.what == "can't find the server Box (u123@gone.example:22): no such name");
    has_network = false;
    CHECK(scanned("gone.example", 22).kind == Kind::lookup_failed);
    has_network = true;
    CHECK(scanned("slow.example", 22).what == "can't look up slow.example: this PC's DNS didn't answer");
    CHECK(dialled.empty()); // nothing was dialled for a name without an address
    CHECK(looked.size() == 6);

    const auto two = scanned("two.example", 2222, 10s);
    CHECK(two.kind == Kind::no_answer);
    CHECK(two.what == "two.example:2222 didn't answer within 20 s (tried 2001:db8::1 and 203.0.113.7)");
    CHECK(dialled == std::vector<std::string>{"[2001:db8::1]:2222", "203.0.113.7:2222"});
    CHECK(refused_by("two.example", 2222, "Box", 10s).problem.what ==
          "Box (u123@two.example:2222) didn't answer within 20 s (tried 2001:db8::1 and 203.0.113.7)");
    CHECK(scanned("away.example", 22).kind == Kind::no_route);
    // A saved server's scan (Trust) says its name, as its connections do.
    ssh::Reach box;
    box.server = "Box";
    box.user = "u123";
    CHECK(scanned("two.example", 2222, 10s, box).what.starts_with("Box (u123@two.example:2222) didn't answer within 20 s"));
}

TEST_CASE("ssh reach: a connection this PC blocks is said once, the same in a scan and in a login, with what to check") {
    const FakeNetwork network({
        .look_up = {},
        .dial = [](const std::string&, int, milliseconds) -> std::optional<ssh::Network::Dialled> {
            return ssh::Network::Dialled{.error = WSAEACCES, .waited = 0ms};
        },
        .online = {},
    });
    const auto scan = scanned("127.0.0.1", 22);
    CHECK(scan.what.starts_with("can't reach 127.0.0.1:22: ")); // no "can't read the host keys of" before it
    CHECK(scan.what == refused_by("127.0.0.1", 22).problem.what);
    CHECK(scan.hint == "A firewall or security program on this PC may be blocking grab.");
}

TEST_CASE("ssh reach: a login refused there lately is said first by a real scan and login: closed at once, and no answer (ADD-SERVER.md 5.6)") {
    const auto at = system_clock::now();
    SUBCASE("closed at once") {
        OneShotServer closing("", Shot::hang_up);
        ssh::note_refused_login("127.0.0.1", closing.port, at);
        CHECK(scanned("127.0.0.1", closing.port).what ==
              held_off(at) + std::format("127.0.0.1:{} closed the connection before saying anything", closing.port));
        unrefused(closing.port);
        OneShotServer again("", Shot::hang_up);
        ssh::note_refused_login("127.0.0.1", again.port, at);
        CHECK(std::string(refused_by("127.0.0.1", again.port).what()) ==
              held_off(at) + std::format("127.0.0.1:{} closed the connection before saying anything", again.port));
        unrefused(again.port);
    }
    SUBCASE("no answer") {
        const FakeNetwork network({
            .look_up = {},
            .dial = [](const std::string&, int, milliseconds limit) -> std::optional<ssh::Network::Dialled> {
                return ssh::Network::Dialled{.error = 0, .waited = limit};
            },
            .online = {},
        });
        ssh::note_refused_login("127.0.0.1", 22, at);
        CHECK(scanned("127.0.0.1", 22).what == held_off(at) + "127.0.0.1:22 didn't answer within 5 s");
        CHECK(std::string(refused_by("127.0.0.1", 22).what()) == held_off(at) + "127.0.0.1:22 didn't answer within 5 s");
        unrefused(22);
    }
}

TEST_CASE("ssh reach: an address that fails first is no matter when the next one answers; both are named when none does") {
    OneShotServer web("HTTP/1.1 400 Bad Request\r\n\r\n", Shot::banner_then_close, "");
    const FakeNetwork network({
        .look_up = [](const std::string&) -> std::optional<ssh::Network::Looked> {
            return ssh::Network::Looked{.error = 0, .addresses = {"2001:db8::1", "127.0.0.1"}};
        },
        .dial = [](const std::string& address, int, milliseconds) -> std::optional<ssh::Network::Dialled> {
            if (address == "2001:db8::1") return ssh::Network::Dialled{.error = WSAENETUNREACH, .waited = 0ms};
            return std::nullopt; // the real one
        },
        .online = {},
    });
    CHECK(scanned("both.example", web.port).kind == Kind::not_ssh); // it got there
    const auto none = scanned("both.example", 1);
    CHECK(none.kind == Kind::connection_refused);
    CHECK(none.detail.starts_with("[2001:db8::1]:1: 10051 ("));
    CHECK(none.detail.find("; 127.0.0.1:1: 10061 (") != std::string::npos);
}

TEST_CASE("ssh reach: a port that isn't an SSH server's says so in a scan and in a login, with what it said (ADD-SERVER.md 5.6)") {
    const std::string page = "HTTP/1.1 400 Bad Request\r\nServer: fake\r\nConnection: close\r\n\r\n";
    const std::string quoted = "HTTP/1.1 400 Bad Request Server: fake Connection: close";
    const auto at = [](const OneShotServer& s) { return std::format("127.0.0.1:{}", s.port); };
    SUBCASE("a web server") {
        OneShotServer web(page, Shot::banner_then_close, "");
        const auto scan = scanned("127.0.0.1", web.port);
        CHECK(scan.kind == Kind::not_ssh);
        CHECK(scan.what == std::format("{} answered, but not as an SSH server: it said \"{}\"", at(web), quoted));
        CHECK(scan.detail.starts_with("libssh2 -"));
        OneShotServer again(page, Shot::banner_then_close, "");
        const auto login = refused_by("127.0.0.1", again.port, "Box");
        CHECK(login.problem.kind == Kind::not_ssh);
        CHECK(std::string(login.what()) == std::format("Box (u123@{}) answered, but not as an SSH server: it said \"{}\"", at(again), quoted));
        CHECK(login.kind == budget::Failure::refused); // what a pool makes of it is as it was
        CHECK(login.before_hello);
        CHECK(login.said.starts_with("HTTP/1.1 400 Bad Request"));
    }
    SUBCASE("an FTP server that greets and waits") {
        OneShotServer ftp("", Shot::talk, "220 fake FTP ready\r\n");
        const auto p = scanned("127.0.0.1", ftp.port, 1s);
        CHECK(p.kind == Kind::not_ssh);
        CHECK(p.what == std::format("{} answered, but not as an SSH server: it said \"220 fake FTP ready\"", at(ftp)));
    }
    SUBCASE("closed at once") {
        OneShotServer closing("", Shot::hang_up);
        const auto scan = scanned("127.0.0.1", unrefused(closing.port));
        CHECK(scan.kind == Kind::closed_early);
        CHECK(scan.what == at(closing) + " closed the connection before saying anything");
        OneShotServer again("", Shot::hang_up);
        const auto login = refused_by("127.0.0.1", unrefused(again.port));
        CHECK(std::string(login.what()) == at(again) + " closed the connection before saying anything");
        CHECK(login.kind == budget::Failure::refused);
    }
    SUBCASE("silent") {
        OneShotServer silent("", Shot::silent);
        const auto scan = scanned("127.0.0.1", silent.port, 1s);
        CHECK(scan.kind == Kind::silent);
        CHECK(scan.what == at(silent) + " accepted the connection but said nothing for 1 s");
        OneShotServer again("", Shot::silent);
        const auto login = refused_by("127.0.0.1", again.port, {}, 1s);
        CHECK(std::string(login.what()) == at(again) + " accepted the connection but said nothing for 1 s");
        CHECK(login.kind == budget::Failure::other); // not a refusal: no limit is learned from it
    }
    SUBCASE("a gate's words") {
        OneShotServer gate("", Shot::words_then_close);
        const auto scan = scanned("127.0.0.1", gate.port);
        CHECK(scan.kind == Kind::turned_away);
        CHECK(scan.what == "127.0.0.1 turned grab away: it said \"Not allowed at this time\"");
        OneShotServer again("", Shot::words_then_close);
        CHECK(std::string(refused_by("127.0.0.1", again.port).what()) ==
              "127.0.0.1 turned grab away: it said \"Not allowed at this time\"");
    }
    SUBCASE("a hello, then a close: an SSH server all the same") {
        OneShotServer closing("", Shot::banner_then_close);
        const auto login = refused_by("127.0.0.1", closing.port, "Box");
        CHECK(std::string(login.what()) == std::format("Box (u123@{}) closed the connection during the SSH handshake", at(closing)));
        CHECK(login.problem.kind == Kind::closed_early);
        CHECK(login.problem.hint.starts_with("Is this the SSH port?"));
        CHECK(login.problem.detail.starts_with("libssh2 -"));
        // What a pool makes of it is as it was: turned away, after the hello, with nothing said.
        CHECK(login.kind == budget::Failure::refused);
        CHECK_FALSE(login.before_hello);
        CHECK(login.said.empty());
        CHECK_FALSE(ssh::held(login.problem));
        // The scan's: closed, not a server with no key grab can check.
        OneShotServer again("", Shot::banner_then_close);
        const auto scan = scanned("127.0.0.1", again.port);
        CHECK(scan.kind == Kind::closed_early);
        CHECK(scan.what == at(again) + " closed the connection during the SSH handshake");
        CHECK(scan.hint.starts_with("Is this the SSH port?"));
        CHECK(scan.field == "port");
        CHECK(scan.detail.starts_with("libssh2 -"));
    }
    SUBCASE("a hello cut short, then a close") {
        OneShotServer half("", Shot::banner_then_close, "SSH-2.0-OpenS");
        const auto p = scanned("127.0.0.1", unrefused(half.port));
        CHECK(p.kind == Kind::closed_early);
        CHECK(p.what == at(half) + " began its SSH hello, then closed the connection");
    }
}

TEST_CASE("ssh reach: a scan keeps a gate's words also when its close is a reset, as a login does (LIMITS.md 3.3, 8)") {
    // As test_ssh.cpp counts them for a login: read as libssh2 reads a hello, almost none would stay.
    int whole = 0;
    for (int round = 0; round < 20; ++round) {
        OneShotServer gate("", Shot::words_then_reset);
        const auto p = scanned("127.0.0.1", gate.port);
        if (p.kind == Kind::turned_away) ++whole;
        else CHECK(p.kind == Kind::closed_early); // the reset came first
    }
    MESSAGE("the gate's words arrived whole in ", whole, " of 20 scans");
    CHECK(whole >= 15);
    // A reset without a word is the server closing, never a link lost on this PC's side.
    for (int round = 0; round < 20; ++round) {
        OneShotServer resets("", Shot::reset_silently);
        const auto p = scanned("127.0.0.1", unrefused(resets.port));
        CHECK_MESSAGE(p.kind == Kind::closed_early, p.what, " / ", p.detail);
        CHECK_MESSAGE(p.detail.contains("; socket 10054 ("), p.detail);
    }
}

TEST_CASE("ssh reach: grab.log has a failed connection's words, its hint and the library's own text, the server's on one line") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-words-log";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    struct Off {
        log::Settings before = log::settings();
        ~Off() { log::configure(before, {}); }
    } const off;
    log::configure({.on = true, .file = dir / "grab.log", .keep = 1}, dir / "grab.conf");
    OneShotServer web("HTTP/1.1 400 Bad\r\nforged\tline\r\n\x1b[2J", Shot::banner_then_close, "");
    const auto e = refused_by("127.0.0.1", web.port, "Box");
    const std::string text = util::read_file(dir / "grab.log").value_or("");
    CHECK(std::ranges::count(text, '\n') == 1);
    CHECK_MESSAGE(text.find(std::format("\tlogin\tBox\tu123@127.0.0.1:{}\tdirectly\tfailed (refused): {}\thint: {}\tdetails: libssh2 -",
                                        web.port, e.what(), e.problem.hint)) != std::string::npos,
                  text);
    CHECK(text.find("it said \"HTTP/1.1 400 Bad forged line [2J\"") != std::string::npos);
    CHECK(text.find('\x1b') == std::string::npos);
    CHECK(text.find("fake-pw") == std::string::npos);
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("ssh reach: after a refused login, a server that stops answering says so first, whatever pool asks; a login that works ends it (rclone serve sftp)") {
    std::optional<test::SftpServe> serve;
    serve.emplace("grab-test-words-refused", test::SftpServe::Login{.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve->here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    const auto known_hosts = std::filesystem::temp_directory_path() / "grab-test-words-refused-known_hosts";
    std::filesystem::copy_file(serve->target().known_hosts, known_hosts, std::filesystem::copy_options::overwrite_existing);
    auto target = serve->target();
    target.known_hosts = known_hosts;
    const auto login = [&](const std::string& password) -> std::optional<ssh::Error> {
        auto t = target; // no pool at all, as Add's login test will be
        t.password = password;
        ssh::forget_refusal(t); // each a click of its own
        try {
            const auto session = ssh::open_session(t, "Fake");
            return std::nullopt;
        } catch (const ssh::Error& e) {
            return e;
        }
    };
    const auto before = system_clock::now();
    REQUIRE(login("fake-wrong-pw").has_value());
    const auto noted = ssh::refused_lately(target.host, target.port);
    REQUIRE(noted.has_value());
    CHECK(noted.value_or(system_clock::time_point{}) >= before);
    // One that works ends it: the server holds nothing against this PC.
    CHECK_FALSE(login("fake-right-pw").has_value());
    CHECK_FALSE(ssh::refused_lately(target.host, target.port).has_value());

    REQUIRE(login("fake-wrong-pw").has_value());
    const auto at = ssh::refused_lately(target.host, target.port).value_or(system_clock::time_point{});
    serve.reset(); // stopped: its port refuses, as fail2ban's REJECT does
    const std::string refused = std::format("refused the connection on port {}", target.port);
    // Another password (an Edit) is another pool, and another login method another Target.
    for (const std::string password : {"fake-wrong-pw", "fake-edited-pw"}) {
        auto t = target;
        t.password = password;
        ssh::forget_refusal(t);
        ssh::Pools pools;
        try {
            (void)pools.get("Fake", t, 4)->acquire();
            FAIL("logged in");
        } catch (const ssh::Error& e) {
            CHECK(std::string(e.what()) == held_off(at) + std::format("Fake (tester@127.0.0.1:{}) {}", t.port, refused));
            CHECK(e.problem.kind == Kind::connection_refused);
        }
    }
    CHECK(scanned(target.host, target.port).what == held_off(at) + "127.0.0.1 " + refused); // an Edit's scan too
    // The window's searches and folders take the hint from the pool, only for an error that is this one.
    {
        ssh::Pools pools;
        target.password = "fake-right-pw"; // a login way that can work here: else nothing is dialled
        const auto pool = pools.get("Fake", target, 4);
        std::string what;
        try {
            (void)pool->acquire();
        } catch (const ssh::Error& e) {
            what = e.what();
        }
        const auto why = pool->trouble("the listing couldn't finish: " + what).value_or(ssh::Problem{});
        CHECK(why.hint.starts_with("Check the port your provider gives"));
        CHECK(why.detail.starts_with(std::format("127.0.0.1:{}: 10061 (", target.port)));
        CHECK_FALSE(pool->trouble("cannot look at x: no such file").has_value());
    }
    ssh::forget_refused_login(target.host, target.port);
    CHECK(scanned(target.host, target.port).what == "127.0.0.1 " + refused);
    std::error_code ec;
    std::filesystem::remove(known_hosts, ec);
}

TEST_CASE("ssh reach: a login through a proxy neither records a refused login nor ends one: the server sees the proxy's address (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-words-routed", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    unrefused(target.port);
    test::ProxyScript script;
    script.relay_port = target.port;
    const test::FakeProxy fake(script);
    target.proxy = fake.proxy();
    target.password = "fake-wrong-pw";
    try {
        const auto session = ssh::open_session(target, "Fake");
        FAIL("logged in");
    } catch (const ssh::Error& e) {
        CHECK(e.problem.kind == Kind::password_refused);
    }
    CHECK_FALSE(ssh::refused_lately(target.host, target.port).has_value());
    const auto at = system_clock::now();
    ssh::note_refused_login(target.host, target.port, at);
    target.password = "fake-right-pw";
    try {
        CHECK(ssh::open_session(target, "Fake") != nullptr);
    } catch (const ssh::Error& e) {
        FAIL(e.what());
    }
    CHECK(ssh::refused_lately(target.host, target.port) == at);
    unrefused(target.port);
}
#endif
