#include "ssh_words.hpp"

#include "conn_budget.hpp"
#include "key_file.hpp"
#include "local_name.hpp"
#include "proxy.hpp"
#include "refusal.hpp"
#include "ssh.hpp"
#include "ssh_agent.hpp"
#include "util.hpp"

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep (before winerror.h's Windows)
#include <winerror.h>
#else
#include <cerrno>
#include <netdb.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::ssh {

namespace {

using std::chrono::milliseconds;
using std::chrono::system_clock;

#ifdef _WIN32
constexpr int timed_out = WSAETIMEDOUT; // the system's own limit, before grab's
constexpr int refused = WSAECONNREFUSED;
constexpr int reset = WSAECONNRESET;
constexpr int aborted = WSAECONNABORTED;
constexpr int forbidden = WSAEACCES;
constexpr int dns_silent = WSATRY_AGAIN;
bool no_route(int e) { return e == WSAEHOSTUNREACH || e == WSAENETUNREACH || e == WSAENETDOWN; }
// WSANO_DATA: the name is there, without an address.
bool no_such_name(int code) { return code == WSAHOST_NOT_FOUND || code == WSANO_DATA; }
std::string system_text(int code) { return util::error_message(static_cast<unsigned long>(code)); }
std::string lookup_text(int code) { return system_text(code); }
#else
constexpr int timed_out = ETIMEDOUT;
constexpr int refused = ECONNREFUSED;
constexpr int reset = ECONNRESET;
constexpr int aborted = ECONNABORTED;
constexpr int forbidden = EACCES;
constexpr int dns_silent = EAI_AGAIN;
bool no_route(int e) { return e == EHOSTUNREACH || e == ENETUNREACH || e == ENETDOWN; }
bool no_such_name(int code) { return code == EAI_NONAME; }
std::string system_text(int code) { return util::error_message(static_cast<unsigned long>(code)); }
std::string lookup_text(int code) { return gai_strerror(code); }
#endif

// Windows' sentence as part of one of grab's: without its last period.
std::string part_of(std::string text) {
    while (text.ends_with('.')) text.pop_back();
    return text;
}
std::string reason(int code) { return part_of(system_text(code)); }

// Whole seconds from one second on: a wait measured is "21 s", not "21.043 s".
std::string say_wait(milliseconds t) {
    return proxy::say_time(t >= std::chrono::seconds(1) ? std::chrono::round<std::chrono::seconds>(t) : t);
}

Problem reaching(Kind kind, std::string what, std::string hint, std::string field, std::string detail) {
    return Problem{.stage = Stage::reach,
                   .kind = kind,
                   .what = std::move(what),
                   .hint = std::move(hint),
                   .field = std::move(field),
                   .detail = std::move(detail)};
}

Problem on_this_pc(Kind kind, std::string what, std::string hint, std::string field, std::string detail = {}) {
    return Problem{.stage = Stage::this_pc,
                   .kind = kind,
                   .what = std::move(what),
                   .hint = std::move(hint),
                   .field = std::move(field),
                   .detail = std::move(detail)};
}

constexpr std::size_t path_most = 300; // characters of a file's name in a message

// `what`, after the login refused there lately: the likely cause comes first.
std::string held_off(const std::optional<system_clock::time_point>& refused_at, std::string what) {
    if (!refused_at) return what;
    return std::format("grab's login there was refused at {}: the server is probably blocking this PC's address; wait and "
                       "try again. {}",
                       refusal::clock_time(*refused_at), what);
}

// "203.0.113.7", "203.0.113.7 and 2001:db8::1", "a, b and c", at most 4 of them by name.
std::string address_list(std::span<const Attempt> tried) {
    constexpr std::size_t most = 4;
    std::vector<std::string> names;
    for (const auto& t : tried.first(std::min(most, tried.size()))) names.push_back(t.address);
    if (tried.size() > most) names.push_back(std::format("{} more", tried.size() - most));
    if (names.size() < 2) return util::join(names, ", ");
    const std::string last = std::move(names.back());
    names.pop_back();
    return std::format("{} and {}", util::join(names, ", "), last);
}

// Whether what a server said before it closed is another protocol's first line, or no text at all:
// HTTP's status line or page, the reply codes of FTP and mail servers, IMAP, POP3 and Redis, VNC.
bool other_protocol(std::string_view head) {
    const auto text_byte = [](char c) { return static_cast<unsigned char>(c) >= ' ' || c == '\r' || c == '\n' || c == '\t'; };
    if (!std::ranges::all_of(head, text_byte)) return true;
    const std::string_view text = util::trim(head);
    for (const std::string_view start : {"HTTP/", "<", "* ", "+OK", "-ERR", "RFB "}) {
        if (text.starts_with(start)) return true;
    }
    const auto digit = [&](std::size_t i) { return text[i] >= '0' && text[i] <= '9'; };
    return text.size() > 3 && digit(0) && digit(1) && digit(2) && (text[3] == ' ' || text[3] == '-');
}

// Whether `head` ends in a hello cut short: a last line that starts "SSH-" and never ended.
bool hello_cut_short(std::string_view head) {
    const auto line = head.substr(head.rfind('\n') + 1); // npos + 1: the whole of it
    const auto text = line.find_first_not_of('\r');
    return text != std::string_view::npos && line.substr(text).starts_with("SSH-");
}

// Whether a link that ended with the socket error `error` was lost on this PC's side or on the way: the
// server's close is none, its reset 10054. Windows says 10053 (aborted here) of a loss, but as often of a
// server that closed, when grab's next packet met its reset (OpenSSH past MaxStartups, a server that
// hangs up after its hello): never said as a loss, and without words from the server, who ended it isn't
// said either.
bool lost_here(int error) { return error != 0 && error != reset && error != aborted; }

// libssh2's words and the socket's code, for the details.
std::string link_detail(std::string_view library, int error) {
    if (error == 0) return std::string(library);
    return std::format("{}; socket {} ({})", library, error, system_text(error));
}

constexpr std::size_t words_most = 60; // characters quoted of what a server says as it ends a connection

// " ("Too many authentication failures")": the words the server ended the connection with, "" for none.
std::string ended_text(const Disconnect& d) {
    const std::string words = local::outside_text(d.words, words_most);
    return words.empty() ? std::string() : std::format(" (\"{}\")", words);
}
constexpr std::string_view lost_hint = "Check this PC's network, then try again.";
constexpr std::string_view closed_hint = "Is this the SSH port? A server can also turn connections away for a while: too many "
                                         "at once, or this PC's address blocked after failed logins.";

struct RefusedLogins {
    std::mutex mutex;
    std::map<std::string, system_clock::time_point> at; // address -> when
};
RefusedLogins& refused_logins() {
    static RefusedLogins r;
    return r;
}
std::string address_key(std::string_view host, int port) { return util::to_lower(proxy::address(host, port)); }

} // namespace

std::string named(const About& a) {
    if (a.server.empty()) return std::string(a.host);
    return std::format("{} ({}{}{})", local::shown(a.server), local::shown(a.user), a.user.empty() ? "" : "@",
                       proxy::address(a.host, a.port));
}

std::string named_at(const About& a) { return a.server.empty() ? proxy::address(a.host, a.port) : named(a); }

namespace {

// The server to edit when its login can't work, empty while there is none.
std::string_view to_edit(const About& a) { return a.edit.empty() ? a.server : a.edit; }

} // namespace

Problem key_problem(const About& a, const std::filesystem::path& file, const key_file::Look& look) {
    using enum key_file::State;
    const std::string name = local::outside_text(util::path_to_utf8(file), path_most);
    const std::string_view server = to_edit(a);
    const bool form = server.empty(); // the words are under the field where the file is chosen
    const std::string another = form ? std::string() : std::format("Edit {} to choose another key file.", server);
    std::string detail = "key file " + name + (look.detail.empty() ? "" : "; " + look.detail);
    switch (look.state) {
    case unreadable:
        return on_this_pc(Kind::key_unreadable, std::format("grab can't read {}: {}", name, look.reason), another, "keyFile");
    case public_key:
        return on_this_pc(Kind::key_public,
                          form ? std::string("this is a public key (.pub): choose the private key")
                               : std::format("{} is a public key: the login needs the private key", name),
                          R"(It has the same name without .pub, such as C:\Users\you\.ssh\id_ed25519.)" +
                              (form ? std::string() : std::format(" Edit {} to choose it.", server)),
                          "keyFile", std::move(detail));
    case security_key:
        return on_this_pc(Kind::key_on_device,
                          form ? std::string("this key is on a FIDO security key: its file can't log in by itself")
                               : std::format("the key {} is on a FIDO security key: its file can't log in by itself", name),
                          form ? std::string("Add it to ssh-agent with ssh-add, then choose ssh-agent instead of the key file.")
                               : std::format("Add it to ssh-agent with ssh-add, then edit {} and choose ssh-agent instead of "
                                             "the key file.",
                                             server),
                          "keyFile", std::move(detail));
    case passphrase_needed:
        return on_this_pc(Kind::passphrase_needed, "this key is protected by a passphrase: enter it",
                          form ? std::string() : std::format("Edit {} and enter the key's passphrase.", server),
                          "secret", std::move(detail));
    case passphrase_wrong:
        return on_this_pc(Kind::passphrase_wrong, "this passphrase doesn't open the key",
                          "Checked on this PC; nothing was sent to the server." +
                              (form ? std::string() : std::format(" Edit {} to enter the right one.", server)),
                          "secret", std::move(detail));
    case not_a_key:
    case opens: break;
    }
    return on_this_pc(Kind::key_unusable, std::format("{} isn't a private key grab can read", form ? "this file" : name),
                      std::string("grab reads OpenSSH and PEM private keys. Save a PuTTY .ppk key in OpenSSH format first (PuTTYgen: "
                                  "Conversions → Export OpenSSH key).") +
                          (form ? std::string() : " " + another),
                      "keyFile", std::move(detail));
}

Problem stored_key_problem(const About& a, const key_file::Look& look) {
    // Edit asks for no passphrase of it (it was imported with its own): another way to log in is chosen there.
    const std::string_view server = to_edit(a);
    std::string hint = server.empty() ? "Choose a key file or ssh-agent for the server instead."
                                      : std::format("Edit {} and choose a key file or ssh-agent instead.", server);
    const auto with = [&](Kind kind, std::string what) { return on_this_pc(kind, std::move(what), std::move(hint), "auth", look.detail); };
    using enum key_file::State;
    switch (look.state) {
    case security_key:
        return with(Kind::key_on_device, "the key kept in grab's store is on a FIDO security key: it can't log in by itself");
    case passphrase_needed:
        return with(Kind::passphrase_needed, "the key kept in grab's store is protected by a passphrase, and none is kept with it");
    case passphrase_wrong:
        return with(Kind::passphrase_wrong, "the passphrase kept in grab's store doesn't open the key kept there");
    default: return with(Kind::key_unusable, "the key kept in grab's store isn't a private key grab can read");
    }
}

Problem agent_unreachable_problem(std::string detail) {
    return on_this_pc(Kind::agent_unreachable, "grab can't reach an SSH agent on this PC",
#ifdef _WIN32
                      "Start the OpenSSH Authentication Agent service (in Services, or in an administrator PowerShell: "
                      "`Get-Service ssh-agent | Set-Service -StartupType Automatic -PassThru | Start-Service`), or Pageant, or "
                      "your key manager with its SSH agent turned on. Then add your key with ssh-add. Without ssh-add.exe "
                      "(OpenSSH Client not installed): choose Key file instead.",
#else
                      "Start ssh-agent, name its socket in SSH_AUTH_SOCK, and add your key with ssh-add.",
#endif
                      "auth", std::move(detail));
}

Problem agent_empty_problem(const std::filesystem::path& key, std::string detail) {
    return on_this_pc(Kind::agent_empty, "ssh-agent holds no keys", std::format("Add yours with: `{}`", add_command(key)), "auth",
                      std::move(detail));
}

Problem agent_key_missing_problem(std::string_view fingerprint) {
    return on_this_pc(Kind::agent_key_missing, std::format("ssh-agent doesn't hold the key this server uses ({})", fingerprint),
                      "Add that key with ssh-add, or unlock the key manager that holds it.", "auth");
}

Problem agent_wont_sign_problem(const AgentKey& key, bool others_refused) {
    return on_this_pc(Kind::agent_wont_sign,
                      std::format("ssh-agent didn't sign with the key {}: it may be locked or waiting for your approval",
                                  key.comment.empty() ? key.fingerprint : key.comment),
                      others_refused ? "Unlock it or approve the request, then try again."
                                     : "Unlock it or approve the request, then try again. Nothing was refused by the server.",
                      "auth",
                      std::format("{} {}", key.type, key.fingerprint));
}

Problem no_secret_problem(const About& a) {
    const std::string_view server = to_edit(a);
    return on_this_pc(Kind::no_secret, "there is no agent, key or password to log in with",
                      server.empty() ? std::string() : std::format("Edit {} and choose how to log in.", server), "auth");
}

std::string add_command(const std::filesystem::path& key) {
    const std::string name = util::path_to_utf8(key);
    // PowerShell takes the curly quotes for quotes too.
    const bool plain = !name.empty() && local::outside_text(name, path_most) == name &&
                       name.find_first_of("$`%\"'") == std::string::npos && !name.contains("\u2018") && !name.contains("\u2019") &&
                       !name.contains("\u201A") && !name.contains("\u201B") && !name.contains("\u201C") &&
                       !name.contains("\u201D") && !name.contains("\u201E");
    if (!plain) return R"(ssh-add C:\Users\you\.ssh\id_ed25519)";
    const bool simple = std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view(R"(\/:._-)").contains(c) ||
               static_cast<unsigned char>(c) >= 0x80;
    });
    return simple ? "ssh-add " + name : std::format("ssh-add \"{}\"", name);
}

std::string disconnect_detail(const Disconnect& d) {
    const std::string words = local::outside_text(d.words, disconnect_most);
    return std::format("disconnect {}{}", d.reason, words.empty() ? "" : ": " + words);
}

std::string ended_connection(const Disconnect& d) { return "the server ended the connection" + ended_text(d); }

Problem lookup_problem(const About& a, int code, bool online) {
    std::string detail = std::format("looking up {}: {} ({})", a.host, code, lookup_text(code));
    // Windows says "no such host" also with no network to ask.
    if (no_such_name(code) && online) {
        return reaching(Kind::no_such_name, std::format("can't find the server {}: no such name", named(a)),
                        "Check the spelling. Give the host name alone: no sftp://, no user@, no :port.", "host",
                        std::move(detail));
    }
    if (!online) detail += "; this PC has no network";
    const bool unanswered = !online || code == dns_silent;
    return reaching(Kind::lookup_failed,
                    std::format("can't look up {}: {}", named(a),
                                unanswered ? std::string("this PC's DNS didn't answer") : part_of(lookup_text(code))),
                    "Check that this PC is online, and on the VPN the server needs, if any.", "host", std::move(detail));
}

Problem connect_problem(const About& a, std::span<const Attempt> tried,
                        const std::optional<system_clock::time_point>& refused_at) {
    std::vector<std::string> each;
    milliseconds total{0};
    const Attempt* no = nullptr;     // refused
    const Attempt* silent = nullptr; // no answer
    const Attempt* cut_off = nullptr; // no route
    for (const auto& t : tried) {
        const bool unanswered = t.error == 0 || t.error == timed_out;
        const std::string at = proxy::address(t.address, a.port);
        each.push_back(unanswered ? std::format("{}: no answer in {}", at, say_wait(t.waited))
                                  : std::format("{}: {} ({})", at, t.error, system_text(t.error)));
        total += t.waited;
        if (!no && t.error == refused) no = &t;
        if (!silent && unanswered) silent = &t;
        if (!cut_off && no_route(t.error)) cut_off = &t;
    }
    std::string detail = util::join(each, "; ");
    if (no) {
        return reaching(Kind::connection_refused,
                        held_off(refused_at, std::format("{} refused the connection on port {}", named(a), a.port)),
                        "Check the port your provider gives (SSH's usual port is 22) and that the SSH server is running. A "
                        "server can also refuse this PC's address for a while after failed logins.",
                        "port", std::move(detail));
    }
    if (silent) {
        return reaching(
            Kind::no_answer,
            held_off(refused_at, std::format("{} didn't answer within {}{}", named_at(a), say_wait(total),
                                             tried.size() > 1 ? std::format(" (tried {})", address_list(tried)) : "")),
            "Check the address and port. A firewall may be dropping the connection, or the server is off. A server that "
            "blocks an address for a while after failed logins looks the same: wait and try again.",
            "host", std::move(detail));
    }
    if (cut_off) {
        return reaching(Kind::no_route, std::format("this PC has no route to {} ({})", named(a), reason(cut_off->error)),
                        "Check the network or VPN.", "host", std::move(detail));
    }
    const std::string why = tried.empty() ? std::string("it has no address this PC can use") : reason(tried.back().error);
    const bool blocked = !tried.empty() && tried.back().error == forbidden;
    return reaching(Kind::other, std::format("can't reach {}: {}", named_at(a), why),
                    blocked ? "A firewall or security program on this PC may be blocking grab." : "", "host",
                    tried.empty() ? std::string("no address") : std::move(detail));
}

Problem no_hello_problem(const About& a, const NoHello& n, const std::optional<system_clock::time_point>& refused_at) {
    std::string detail = link_detail(n.library, n.error);
    if (n.closed && lost_here(n.error)) {
        return reaching(Kind::other,
                        std::format("the connection to {} was lost before its SSH hello ({})", named_at(a), reason(n.error)),
                        std::string(lost_hint), "", std::move(detail));
    }
    if (n.head.empty() && !n.closed) {
        return reaching(Kind::silent,
                        std::format("{} accepted the connection but said nothing{}", named_at(a),
                                    n.waited.count() > 0 ? " for " + say_wait(n.waited) : std::string()),
                        "Check the port: an SSH server greets at once.", "port", std::move(detail));
    }
    if (n.head.empty()) {
        return reaching(Kind::closed_early,
                        held_off(refused_at, n.error == aborted
                                                 ? std::format("the connection to {} ended before it said anything", named_at(a))
                                                 : std::format("{} closed the connection before saying anything", named_at(a))),
                        std::string(closed_hint), "port", std::move(detail));
    }
    if (hello_cut_short(n.head)) { // an SSH server's, so neither a gate's words nor another protocol's
        if (n.closed) {
            return reaching(Kind::closed_early,
                            std::format("{} began its SSH hello, then closed the connection", named_at(a)),
                            std::string(closed_hint), "port", std::move(detail));
        }
        return reaching(Kind::other, std::format("{} began its SSH hello and stopped", named_at(a)),
                        "Try again. If it stays so, check the port and the server.", "port", std::move(detail));
    }
    const std::string words = local::outside_text(n.head, words_most);
    if (n.closed && !words.empty() && !other_protocol(n.head)) {
        return reaching(Kind::turned_away, std::format("{} turned grab away: it said \"{}\"", named(a), words),
                        "Too many connections at once, or this PC's address is blocked for a while. Wait a minute and try "
                        "again. If these aren't an SSH server's words, check the port.",
                        "", std::move(detail));
    }
    return reaching(Kind::not_ssh,
                    std::format("{} answered, but not as an SSH server{}", named_at(a),
                                words.empty() ? std::string() : std::format(": it said \"{}\"", words)),
                    "Check the port: grab needs the server's SSH port, not a web or FTP port.", "port", std::move(detail));
}

Problem handshake_closed_problem(const About& a, int error, std::string_view library, const std::optional<Disconnect>& ended) {
    if (ended) {
        return reaching(Kind::closed_early,
                        std::format("{} closed the connection during the SSH handshake{}", named_at(a), ended_text(*ended)),
                        std::string(closed_hint), "port", std::format("{}; {}", library, disconnect_detail(*ended)));
    }
    if (lost_here(error)) {
        return reaching(Kind::other,
                        std::format("the connection to {} was lost during the SSH handshake ({})", named_at(a), reason(error)),
                        std::string(lost_hint), "", link_detail(library, error));
    }
    return reaching(Kind::closed_early,
                    error == aborted ? std::format("the connection to {} ended during the SSH handshake", named_at(a))
                                     : std::format("{} closed the connection during the SSH handshake", named_at(a)),
                    std::string(closed_hint), "port", link_detail(library, error));
}

// ---- the login ----------------------------------------------------------------------------------------

namespace {

constexpr std::size_t banner_most = 1000; // characters of the server's banner, in the details

// Characters of UTF-8 text.
std::size_t characters(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count_if(text, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

// The prompts of one round, quoted: ("Verification code:"), ("Password:", "Code:"); "" when they say nothing.
std::string asked_text(const std::vector<std::string>& prompts) {
    std::vector<std::string> said;
    std::size_t left = prompt_most;
    for (const auto& p : prompts) {
        std::string text = local::outside_text(p, left);
        if (text.empty()) continue;
        left -= std::min(left, characters(text));
        said.push_back(std::format("\"{}\"", text));
        if (left == 0) break;
    }
    return said.empty() ? std::string() : std::format(" ({})", util::join(said, ", "));
}

// "publickey, hostbased" of a server's list "publickey,hostbased".
std::string methods_text(std::string_view methods) {
    std::vector<std::string> said;
    for (const auto& one : util::split(methods, ',')) {
        if (auto text = local::outside_text(one, prompt_most); !text.empty()) said.push_back(std::move(text));
    }
    return local::outside_text(util::join(said, ", "), prompt_most);
}

// `ssh -p 23 u123@box.example`, to be copied into a console; "" when the user's or host's name could mean
// something else there, or this PC doesn't connect to it straight.
std::string ssh_command(const About& a) {
    const auto plain = [](std::string_view text, std::string_view more) {
        return !text.empty() && text.front() != '-' && std::ranges::all_of(text, [&](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || more.contains(c);
        });
    };
    if (!a.direct || !plain(a.user, "._-+") || !plain(a.host, ".-_:")) return {};
    return std::format("ssh -p {} {}@{}", a.port, a.user, a.host);
}

constexpr std::string_view name_the_key = "Name the right one in grab.conf, as agent_key = SHA256:... (`ssh-add -l` lists them).";
constexpr std::string_view keys_file = "~/.ssh/authorized_keys for that user on the server";

// What one way came to, for a login of `a`: a sentence without its subject ("didn't accept the key id_x for
// tester"), its hint and the form's field.
struct Said {
    std::string what;
    std::string hint;
    std::string field;
};

Said password_said(const About& a, const LoginWay& way, const LoginFacts& f) {
    const std::string_view server = to_edit(a);
    const std::string user = local::shown(a.user);
    switch (way.kind) {
    case Kind::no_password_method: {
        const std::string takes = methods_text(way.methods);
        const bool keys = std::ranges::contains(util::split(way.methods, ','), std::string("publickey"));
        return {.what = std::format("doesn't take passwords for {}{}", user, takes.empty() ? "" : ": it offers " + takes),
                .hint = keys ? "Log in with a key file or ssh-agent instead. The password was not sent."
                             : "grab logs in with a password or a key, and the server offers neither. The password was not sent.",
                .field = "auth"};
    }
    case Kind::more_than_password:
        return {.what = "asks for more than a password" + asked_text(way.prompts),
                .hint = "grab can't answer two-step logins. Use a key file or ssh-agent if the server allows.",
                .field = "auth"};
    case Kind::password_expired: {
        const std::string command = ssh_command(a);
        return {.what = std::format("says the password of {} has expired", user),
                .hint = std::format("Change it {}, then {}.",
                                    command.empty() ? std::string("in a terminal on the server") : std::format("on a terminal (`{}`)", command),
                                    server.empty() ? std::string("enter the new one here")
                                                   : std::format("edit {} and enter the new one", local::shown(server))),
                .field = "secret"};
    }
    default: break;
    }
    std::string hint = "Check both; they are case-sensitive. Servers don't say which of the two is wrong.";
    if (f.space_first || f.space_last) {
        hint += std::format(" The password you typed {} with a space.",
                            f.space_first && f.space_last ? "starts and ends" : f.space_first ? "starts" : "ends");
    }
    hint += " A server that also asks for a second step looks the same: grab can't answer two-step logins.";
    if (!server.empty()) hint += std::format(" Edit {} to change them.", local::shown(server));
    return {.what = "didn't accept this user name and password", .hint = std::move(hint), .field = "secret"};
}

Said key_said(const About& a, const LoginWay& way) {
    const std::string user = local::shown(a.user);
    if (way.with == LoginWay::With::stored_key) {
        return {.what = std::format("didn't accept the key kept in grab's store for {}", user),
                .hint = std::format("Its public half must be in {}.", keys_file),
                .field = "auth"};
    }
    const std::string key = local::outside_text(way.key, prompt_most);
    return {.what = std::format("didn't accept the key {} for {}", key, user),
            .hint = std::format("Its public half ({}.pub) must be in {}.", key, keys_file),
            .field = "keyFile"};
}

Said agent_said(const About& a, const LoginWay& way) {
    const std::string user = local::shown(a.user);
    const std::string key = local::outside_text(way.key, prompt_most);
    if (way.only != LoginWay::Only::no) {
        return {.what = std::format("didn't accept ssh-agent's key {} for {}", key, user),
                .hint = std::format("Only this key was offered, the one the server's {} names. Its public half must be in {}.",
                                    way.only == LoginWay::Only::agent_key ? "agent_key" : "key_file", keys_file),
                .field = "auth"};
    }
    // The window's choice of one key ("Only this key") comes with ADD-SERVER.md's chunk 8: name it then.
    if (way.offered < way.holds) { // the connection ended before the agent's other keys had their turn
        return {.what = way.offered == 1
                            ? std::format("didn't accept the first of ssh-agent's {} keys, {}, for {}", way.holds, key, user)
                            : std::format("accepted none of the first {} of ssh-agent's {} keys for {}", way.offered, way.holds, user),
                .hint = "The login ended before the other keys were offered. " + std::string(name_the_key),
                .field = "auth"};
    }
    const std::string what = way.offered == 1 ? std::format("didn't accept ssh-agent's only key, {}, for {}", key, user)
                                              : std::format("accepted none of ssh-agent's {} keys for {}", way.offered, user);
    return {.what = what,
            .hint = std::format("Add the key the server knows with ssh-add, or put the public half of {} in {}.",
                                way.offered == 1 ? "this one" : "one of these", keys_file),
            .field = "auth"};
}

Said way_said(const About& a, const LoginWay& way, const LoginFacts& f) {
    switch (way.with) {
    case LoginWay::With::agent: return agent_said(a, way);
    case LoginWay::With::key_file:
    case LoginWay::With::stored_key: return key_said(a, way);
    case LoginWay::With::password: break;
    }
    return password_said(a, way, f);
}

// Whether `way` is one try alone: a password, one key, or the only key the agent had to offer.
bool one_try(const LoginWay& way) {
    return way.with != LoginWay::With::agent || (way.offered == 1 && (way.only != LoginWay::Only::no || way.holds <= 1));
}

// The login ended by the server after too many tries, which its ways' refusals only led to.
Said too_many_said(const LoginFacts& f) {
    const LoginWay* agent = nullptr;
    for (const auto& way : f.ways) {
        if (way.with == LoginWay::With::agent) agent = &way;
    }
    Said out{.what = "ended the login after too many tries" + ended_text(*f.ended), .hint = {}, .field = "auth"};
    if (agent != nullptr && agent->only == LoginWay::Only::no && agent->holds > 1) {
        // As above: "Only this key" in the window comes with chunk 8.
        out.hint = std::format("ssh-agent holds {} keys, and the server counts each one it is offered. {}",
                               agent->holds, name_the_key);
    } else {
        out.hint = "It allows few tries in one login: keep only the way to log in that it takes.";
    }
    return out;
}

} // namespace

Problem login_problem(const About& a, const LoginFacts& f) {
    std::vector<std::string> what;
    std::vector<std::string> detail;
    std::optional<Said> first;
    std::optional<Kind> counted;
    std::optional<Kind> kind;
    const auto say = [&](Said said, Kind k) {
        what.push_back(std::format("{} {}", what.empty() ? named(a) : "it", said.what));
        if (!first) first = std::move(said);
        if (!kind) kind = k;
        if (!counted && server_counted(k)) counted = k;
    };
    // A server that takes one try a login says "too many" for the first refused one: that try's own words then,
    // and that it ended the login.
    std::vector<const LoginWay*> counted_ways;
    for (const auto& way : f.ways) {
        if (server_counted(way.kind)) counted_ways.push_back(&way);
    }
    const bool tries = f.ended && too_many(*f.ended) && !counted_ways.empty() && !(counted_ways.size() == 1 && one_try(*counted_ways.front()));
    if (tries) say(too_many_said(f), Kind::too_many_tries);
    for (const auto& way : f.ways) {
        if (!way.library.empty()) detail.push_back(way.library);
        // One the link's end cut short is said once, below.
        if (way.kind != Kind::other && (!tries || !server_counted(way.kind))) say(way_said(a, way, f), way.kind);
    }
    const bool cut_short = std::ranges::any_of(f.ways, [](const LoginWay& w) { return w.kind == Kind::other; });
    if (f.ended && !tries) {
        say({.what = "ended the login" + ended_text(*f.ended), .hint = {}, .field = {}}, Kind::other);
    } else if (!f.ended && f.lost) {
        if (lost_here(f.error)) {
            const std::string who = what.empty() ? named_at(a) : "it";
            const std::string why = std::format("the connection to {} was lost during the login ({})", who, reason(f.error));
            if (!first) first = Said{.what = {}, .hint = std::string(lost_hint), .field = {}};
            what.push_back(why);
        } else {
            say({.what = "closed the connection during the login",
                 .hint = "Try again. If it stays so, the server's own log says why.",
                 .field = {}},
                Kind::other);
        }
    } else if (!f.ended && cut_short) {
        say({.what = "didn't answer the login as grab expected",
             .hint = "Try again. If it stays so, the server's own log says why.",
             .field = {}},
            Kind::other);
    }
    if (f.ended) {
        detail.push_back(disconnect_detail(*f.ended));
    } else if (f.lost && f.error != 0) {
        detail.push_back(std::format("socket {} ({})", f.error, system_text(f.error)));
    }
    if (const std::string banner = local::outside_text(f.banner, banner_most); !banner.empty()) {
        detail.push_back("the server's banner: " + banner);
    }
    // What ended on this PC alone is said in its own words, and "on this PC" after what the server answered.
    std::string here;
    for (const auto& p : f.here) {
        here += (here.empty() ? "" : "; ") + p.what;
        if (!p.detail.empty()) detail.push_back(p.detail);
    }
    if (what.empty() && !f.here.empty()) {
        Problem all = f.here.front();
        all.what = here;
        all.detail = util::join(detail, "; ");
        return all;
    }
    Problem out{.stage = Stage::login, .kind = counted.value_or(kind.value_or(Kind::other))};
    out.what = util::join(what, "; ") + (here.empty() ? "" : "; on this PC: " + here);
    if (first) {
        out.hint = std::move(first->hint);
        out.field = std::move(first->field);
    }
    out.detail = util::join(detail, "; ");
    return out;
}

Error login_error(const About& a, std::shared_ptr<const LoginFacts> f) {
    Error e(budget::Failure::fatal, login_problem(a, *f));
    e.step = LoginStep::login;
    e.login = std::move(f);
    return e;
}

Error said_for(const About& a, const Error& e) {
    if (!e.login) return e;
    Error out = login_error(a, e.login);
    out.remembered = e.remembered;
    out.refused_at = e.refused_at;
    return out;
}

Problem no_sftp_problem(const About& a, std::string detail) {
    return Problem{.stage = Stage::after_login,
                   .kind = Kind::no_sftp,
                   .what = std::format("{} can log in to {}, but the server has no SFTP for that account", local::shown(a.user), named(a)),
                   .hint = "The server's SFTP subsystem is off, or the account is shell-only or restricted. Ask the server's owner.",
                   .field = {},
                   .detail = std::move(detail)};
}

Problem home_problem(std::string_view reason) {
    return Problem{.stage = Stage::after_login,
                   .kind = Kind::home_unreadable,
                   .what = std::format("logged in, but the home folder can't be listed: {}", reason),
                   .hint = "Set Search in to folders this user can read.",
                   .field = "roots",
                   .detail = {}};
}

namespace {

// Where a key that isn't the pinned one is looked at and taken: beside "has changed", and beside a kind of key
// grab can't check. The window's way first, then the command's; the card is named where the words are about
// another server (a jump host's).
std::string changed_key_hint(const About& a) {
    const std::string_view server = to_edit(a);
    if (server.empty()) return "Compare it with the server's own before you trust it.";
    return std::format("Check it with Host key… on {} card in Settings, or `{}`.",
                       a.server.empty() ? local::shown(server) + "'s" : std::string("its"), trust_command(server));
}

} // namespace

std::string trust_command(std::string_view server) {
    const std::string name = local::shown(server);
    return std::format("grab server trust {}", name.contains(' ') ? std::format("\"{}\"", name) : name);
}

std::string other_keys_hint(const About& a) {
    return to_edit(a).empty() ? std::string() : "The server may have other host keys now. " + changed_key_hint(a);
}

Problem changed_key_problem(const About& a) {
    return reaching(Kind::host_key_changed, std::format("{}'s host key has changed: grab won't log in until you trust it again", named(a)),
                    changed_key_hint(a), "", "");
}

Problem unsupported_key_problem(const About& a, std::string_view kinds, std::string detail) {
    return reaching(Kind::host_key_unsupported,
                    kinds.empty() ? std::format("{} offered a host key grab can't check", named(a))
                                  : std::format("grab can't check the kind of host key trusted for {} ({})", named(a), kinds),
                    changed_key_hint(a), "", std::move(detail));
}

void note_refused_login(std::string_view host, int port, system_clock::time_point at) {
    auto& r = refused_logins();
    std::scoped_lock lock(r.mutex);
    std::erase_if(r.at, [&](const auto& e) { return at - e.second > refused_lately_for; });
    r.at[address_key(host, port)] = at;
}

void forget_refused_login(std::string_view host, int port) {
    auto& r = refused_logins();
    std::scoped_lock lock(r.mutex);
    r.at.erase(address_key(host, port));
}

std::optional<system_clock::time_point> refused_lately(std::string_view host, int port, system_clock::time_point now) {
    auto& r = refused_logins();
    std::scoped_lock lock(r.mutex);
    const auto it = r.at.find(address_key(host, port));
    if (it == r.at.end() || now - it->second > refused_lately_for) return std::nullopt;
    return it->second;
}

std::vector<std::string> log_fields(std::string_view lead, const Problem& p) {
    std::vector<std::string> out{std::format("{}{}", lead, p.what)};
    if (!p.hint.empty()) out.push_back("hint: " + p.hint);
    if (!p.detail.empty()) out.push_back("details: " + p.detail);
    return out;
}

std::vector<std::string> error_lines(const Problem& p) {
    std::vector<std::string> out{"grab: error: " + p.what};
    if (!p.hint.empty()) out.push_back("hint: " + p.hint);
    return out;
}

} // namespace grab::ssh
