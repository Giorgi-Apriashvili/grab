#include "ssh_words.hpp"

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
    return std::format("{} ({}{}{})", a.server, a.user, a.user.empty() ? "" : "@", proxy::address(a.host, a.port));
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
    const std::string words = local::outside_text(n.head, 60);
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

Problem handshake_closed_problem(const About& a, int error, std::string_view library) {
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
