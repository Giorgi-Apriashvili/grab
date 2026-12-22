#pragma once

// The words of a failure (ADD-SERVER.md 5.6), on this PC (a key file, the SSH agent) or reaching the
// server: what happened in one sentence, one hint of what to check or do, and the library's own text for
// grab.log and the window's Details. Pure functions of what the key file, the agent, the lookup, the
// connects or the server's first bytes came to, so the window, the command, the queue and the log say the
// same. Every address with its port has IPv6 in brackets, and what comes from outside grab (a server's
// words, a file's name, a key's comment) is quoted through local::outside_text.

#include "key_file.hpp"
#include "ssh.hpp"
#include "ssh_agent.hpp"

#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::ssh {

// The server a message is about. `server`: its saved name; empty while it isn't saved (Add's form,
// `grab server add`), whose words say the host as typed.
struct About {
    std::string_view server;
    std::string_view user;
    std::string_view host;
    int port = 22;
    // The saved server whose Edit puts its login right, where the words name it otherwise: a jump host's own
    // login, whose name its caller says first (jump::login_failed). Empty: `server`.
    std::string_view edit{};
};
// "box.example"; a saved server's name, then its address in brackets: "Box (u123@box.example:23)".
[[nodiscard]] std::string named(const About& a);
// "box.example:23", "[::1]:22"; a saved server as named() says it.
[[nodiscard]] std::string named_at(const About& a);

// ---- this PC: nothing was asked of the server for any of these --------------------------------------

// Why key file `file` can't log in, for a `look` that isn't State::opens. For a saved server (a.server, or
// a.edit) the words are read far from the form: they name the file, and each hint the server to edit.
[[nodiscard]] Problem key_problem(const About& a, const std::filesystem::path& file, const key_file::Look& look);
// The same for the key kept in grab's store (stored_key), which has no file to name and none to choose.
[[nodiscard]] Problem stored_key_problem(const About& a, const key_file::Look& look);
// `detail`: which agent was asked, and libssh2's words (AgentStatus::detail).
[[nodiscard]] Problem agent_unreachable_problem(std::string detail = {});
// `key`: a key file of the person's to add (the first of key_file::find_keys), empty for none.
[[nodiscard]] Problem agent_empty_problem(const std::filesystem::path& key, std::string detail = {});
[[nodiscard]] Problem agent_key_missing_problem(std::string_view fingerprint);
// `others_refused`: the server said no to another of the agent's keys, so nothing says it refused none.
[[nodiscard]] Problem agent_wont_sign_problem(const AgentKey& key, bool others_refused = false);
[[nodiscard]] Problem no_secret_problem(const About& a);
// The ssh-add command for `key`, to be copied into a console: quoted where its name asks for it. An
// example's name when `key` is empty, or its name could mean something else there ($, `, %, quotes) or
// holds a character that doesn't show.
[[nodiscard]] std::string add_command(const std::filesystem::path& key);
// The hint beside "the host holds an invisible character (U+200B)" (local::hidden_character).
inline constexpr std::string_view retype_hint = "Type it again rather than pasting it.";

// ---- reaching the server --------------------------------------------------------------------------

// Its name's lookup failed with getaddrinfo's `code`; `online`: whether this PC has a network.
[[nodiscard]] Problem lookup_problem(const About& a, int code, bool online);

// One address tried, as numbers, and what its connect ended with: the system's code (0: no answer
// within the time) after `waited`.
struct Attempt {
    std::string address;
    int error = 0;
    std::chrono::milliseconds waited{0};
};
// None of its addresses took the connection: refused by one, else no answer from one, else no route,
// else the last one's reason. `refused_at`: a login refused there lately (refused_lately), said first.
[[nodiscard]] Problem connect_problem(const About& a, std::span<const Attempt> tried,
                                      const std::optional<std::chrono::system_clock::time_point>& refused_at);

// How a connection went whose server sent no hello.
struct NoHello {
    std::string_view head{};             // every byte it sent, as they came
    bool closed = false;                 // the server ended the connection
    std::chrono::milliseconds waited{0}; // how long grab waited for its hello (0: no limit)
    std::string_view library{};          // libssh2's code and words
    int error = 0;                       // the socket's code when a send or read failed (0: a clean close, or none)
};
// Silent, closed without a word, words before a close (OpenSSH's "Not allowed at this time"), a hello
// cut short, or something that isn't an SSH server: anything it said and stayed for, a web, mail or FTP
// server's first line, or bytes that aren't text. A link that failed on this PC's side (a socket
// error other than the server's reset, 10054, and 10053, which can be either) is said as lost, never as
// the server closing.
[[nodiscard]] Problem no_hello_problem(const About& a, const NoHello& n,
                                       const std::optional<std::chrono::system_clock::time_point>& refused_at);
// The link ended after the server's hello, before it showed a host key: closed by the server, lost by the
// socket error `error` (as NoHello's), or ended by 10053, which can be either (closed_early, without
// saying who). Never "nothing in common", as libssh2 reports it.
[[nodiscard]] Problem handshake_closed_problem(const About& a, int error, std::string_view library);

// This run's refused logins, by host:port with their time (ADD-SERVER.md 5.6): after a few, a server
// often holds the PC's address off for a while, and that looks like a network failure. Written for
// a login the server counted (server_counted) on a direct connection: through a proxy or a jump host
// it is that one's address the server would hold off. Kept for the whole program, whatever pool made
// the login (Add's test has none, an Edit makes a new one), until a login there works.
void note_refused_login(std::string_view host, int port, std::chrono::system_clock::time_point at);
void forget_refused_login(std::string_view host, int port);
// The last one at host:port within refused_lately_for before `now`.
inline constexpr std::chrono::minutes refused_lately_for{15};
[[nodiscard]] std::optional<std::chrono::system_clock::time_point>
refused_lately(std::string_view host, int port,
               std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

// `p` for a line of grab.log, one field each: "failed (other): <what>" after `lead`, then "hint: ..."
// and "details: ..." where it has them.
[[nodiscard]] std::vector<std::string> log_fields(std::string_view lead, const Problem& p);
// `p` as the command prints it: "grab: error: <what>", then "hint: <hint>" where it has one.
[[nodiscard]] std::vector<std::string> error_lines(const Problem& p);

} // namespace grab::ssh
