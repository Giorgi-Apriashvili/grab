#pragma once

// A server's connection details as grab.conf holds them (RCLONE-REPLACEMENT.md, phase 7: grab.conf
// becomes the one place servers are defined), and the one set of checks that `grab server`, the
// window's Settings and the import of rclone.conf (rclone_import.hpp) all use (review G28, G5,
// G169, names that differ only in case). Pure functions.
//
//   host = box.example            a host name or IP address
//   port = 23                     blank = 22
//   user = alice
//   auth = agent | key | password | stored_key
//   key_file = C:\Users\a\.ssh\id_ed25519   the key for `key`; beside `agent`, which agent key
//   agent_key = SHA256:...        beside `agent`: only the agent's key of this fingerprint is ever used
//   proxy = socks5://alice@127.0.0.1:9050   the proxy grab reaches the server through (PROXIES.md;
//                                 http://host:port too; none: directly); its password is in the store
//   jump = Main                   the saved server grab logs in to first and reaches this one
//                                 through (JUMPHOSTS.md; none: directly or through `proxy`, never both)
//   shell_type, md5sum_command, sha1sum_command, path_override   what Test (or rclone) found there
//   rclone.<key> = value          a non-secret rclone sftp setting (rclone_key_allowed) the import
//                                 kept; rclone is gone, so only the guard and the notices read it
//
// Passwords, passphrases and an imported inline key (stored_key) are in grab's store
// (passwords.hpp), never here: grab.conf is plain text that editors open. Host keys are in grab's
// known_hosts.

#include "config.hpp"
#include "ini.hpp"
#include "proxy.hpp"

#include <array>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::server_conf {

enum class Auth {
    agent,      // ssh-agent, only its key_file's key when one is given (as rclone's key_use_agent)
    key,        // key_file, with its passphrase from the store when it has one
    password,   // the store's password
    stored_key, // an inline key imported from rclone.conf (key_pem), in the store with its passphrase
};
[[nodiscard]] std::string_view auth_name(Auth auth);
[[nodiscard]] std::optional<Auth> parse_auth(std::string_view text);

struct Connection {
    std::string host;
    int port = 22;
    std::string user;
    Auth auth = Auth::agent;
    std::optional<std::string> key_file;
    // With `agent`: the fingerprint of the one key this server uses (ADD-SERVER.md 5.2); blank: any. Not a
    // key_file: a key held by a key manager or Pageant has none.
    std::string agent_key;
    // The `proxy` line (kind none: directly). Never its password: grab.conf doesn't hold it (the
    // store's proxy_password does, passwords.hpp), and lines() never writes one.
    proxy::Proxy proxy;
    // The `jump` line (JUMPHOSTS.md 3.9): the name of another saved server, as written; blank: none.
    // Whether it names one, and one grab connects to, is checked where every section is known
    // (engine::jump_context).
    std::string jump;
    std::optional<std::string> shell_type;
    std::optional<std::string> md5sum_command;
    std::optional<std::string> sha1sum_command;
    std::optional<std::string> path_override;
    std::vector<std::pair<std::string, std::string>> rclone; // rclone.<key> lines: key (without "rclone."), value
    bool operator==(const Connection&) const = default;
};

// The keys above, in the order grab writes them.
inline constexpr std::array<std::string_view, 12> keys = {"host",       "port",           "user",
                                                          "auth",       "key_file",       "agent_key",
                                                          "proxy",      "jump",           "shell_type",
                                                          "md5sum_command", "sha1sum_command", "path_override"};

// What an rclone setting's key starts with in a grab.conf section.
inline constexpr std::string_view rclone_prefix = "rclone.";

// rclone sftp settings a grab.conf section may hold as `rclone.<key>`: known ones that hold no
// secret. Any other (ssh, set_env, socks_proxy, http_proxy, pubkey, and anything unknown, which
// can carry a password) only ever goes into the store.
[[nodiscard]] bool rclone_key_allowed(std::string_view key);

// A section's connection details, checked (check below). nullopt when it has no `host`: a section
// of grab 0.19 and before, whose server is still in rclone.conf until the import moves it.
[[nodiscard]] std::expected<std::optional<Connection>, std::string> parse(const ini::Section& section);
// A section that only its `jump` line keeps from being read (check's refusals of it: the server
// itself, beside a proxy, to an address with a zone): its details, that line in them, and the first
// refusal, so that `grab server list`, Test and the window show the server as not usable with its
// reason rather than as unreadable (JUMPHOSTS.md 1b). nullopt for any other section.
struct JumpRefused {
    Connection connection;
    std::string why;
};
[[nodiscard]] std::optional<JumpRefused> jump_refused(const ini::Section& section);

// The grab.conf lines of `c`, keys in the order above, then its rclone.<key> lines; blank ones
// left out.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> lines(const Connection& c);

// The RcloneRemote grab's code reads a server as (until Phase 9 renames it): grab's known_hosts
// for every server.
[[nodiscard]] RcloneRemote to_remote(std::string_view name, const Connection& c,
                                     const std::filesystem::path& known_hosts);

// ---- checks: nullopt when fine, else why not ------------------------------------------------

// A value that goes into grab.conf: no control characters, line breaks included (G28).
[[nodiscard]] std::optional<std::string> check_value(std::string_view value);
// A host name or IP address, not starting with '-' (G5: ssh would take it for an option). What else
// was typed or pasted there gets words for where each part goes (ADD-SERVER.md 5.6): a port after it,
// brackets, a scheme, a user name. The words never hold the value: a pasted user:password@host has a
// password in it. `asked`: where the parts go, the form's fields (grab.conf's keys are named the
// same) or the command's next questions.
enum class Asked { form, command };
[[nodiscard]] std::optional<std::string> check_host(std::string_view host, Asked asked = Asked::form);
// The address on this PC a server's connections leave from (`bind`, --bind): check_host's rules.
[[nodiscard]] std::optional<std::string> check_bind(std::string_view address);
// A user name, not starting with '-' (G5).
[[nodiscard]] std::optional<std::string> check_user(std::string_view user);
// One typed or changed in a form or a prompt: also none with a character that doesn't show
// (local::hidden_character). `saved`: the edited server's, which stays as it is when it is left alone.
[[nodiscard]] std::optional<std::string> check_typed_user(std::string_view user, std::string_view saved = {});
// A server's proxy as grab.conf can hold it: what proxy::parse reads back from its line
// (proxy::text), so a form's or a prompt's fields get the line's checks; `server` names the
// server in the reason ("Edit Box"). Its password isn't looked at: grab.conf never holds it.
[[nodiscard]] std::optional<std::string> check_proxy(const proxy::Proxy& proxy, std::string_view server);
[[nodiscard]] std::optional<std::string> check_port(int port);
// A key file: `exists` says whether there is a file at that path (the caller looks).
[[nodiscard]] std::optional<std::string> check_key_file(std::string_view path, bool exists);
// An agent's key by its fingerprint (`agent_key`): "SHA256:" and 43 characters.
[[nodiscard]] std::optional<std::string> check_agent_key(std::string_view fingerprint);
// One search folder: no ',' (search_roots is a list of them).
[[nodiscard]] std::optional<std::string> check_search_root(std::string_view root);
// The whole of `c` (all of the above but the key file's existence), "[name] host: ..." for each
// problem; empty when fine. A `jump` line is checked as far as the section alone tells (JUMPHOSTS.md
// 3.9): not this server itself, not beside a proxy, not to an address with a zone.
[[nodiscard]] std::vector<std::string> check(std::string_view name, const Connection& c);
// Those refusals of a `jump` line in grab's words (JUMPHOSTS.md 3.13), for server `name`: "[Box]
// jump = Box: a server can't be its own jump host", "[Box] has both a proxy and a jump host: ...",
// "[Box] host fe80::1%eth0: an address with a zone can't be reached through a jump host".
[[nodiscard]] std::string jump_itself_text(std::string_view name, std::string_view jump);
[[nodiscard]] std::string jump_and_proxy_text(std::string_view name);
[[nodiscard]] std::string jump_zone_text(std::string_view name, std::string_view host);

// Whether two server names are one to Windows: equal ignoring case as rclone names their
// variables (Go's upper case) or as Windows compares file names (their file lists).
[[nodiscard]] bool same_ignoring_case(std::string_view a, std::string_view b);
// A new server's name: servers::validate_name's rules, at least 2 characters (G169: grab 0.20 and
// earlier, which may read the same grab.conf, took one letter for a drive), and no other section's
// name ignoring case (`sections`: grab.conf's).
[[nodiscard]] std::optional<std::string> check_new_name(std::string_view name, const std::vector<std::string>& sections);
// What is wrong with a server's existing name, for a note (an imported name keeps working): a
// leading '-', another section of the same name ignoring case.
[[nodiscard]] std::vector<std::string> name_problems(std::string_view name, const std::vector<std::string>& sections);

// Whether grab's known_hosts (its text) pins host:port: a line naming [host]:port (for port 22
// also the plain host, hashed names too; servers::names_host), not a comment or a marker line
// (G209: pinned is what the file holds, read when asked).
[[nodiscard]] bool pinned(std::string_view known_hosts, std::string_view host, int port);

// The route digest a learned connection limit is kept with (budget::route_digest, LIMITS.md 3.2):
// the login (user@host:port) and the route grab.conf writes for it: the `proxy` line's kind and
// host:port, the `jump` line's server, else directly. A proxy grab's store keeps for the login (an
// import's) counts as directly: a learned limit follows the section's lines.
[[nodiscard]] std::string limit_route(std::string_view user, std::string_view host, int port, const proxy::Proxy& proxy,
                                      std::string_view jump);
[[nodiscard]] std::string limit_route(const Connection& c);

} // namespace grab::server_conf
