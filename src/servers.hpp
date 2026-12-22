#pragma once

// Building blocks for `grab server add | list | trust | remove` (and the GUI's settings): host-key
// handling, and in-place edits of grab.conf text. Pure functions; the dialogue lives in
// server_cli.cpp. grab writes no rclone.conf (RCLONE-REPLACEMENT.md, phase 7): servers are added,
// changed and removed in grab.conf and grab's store (G12, G27).

#include "proxy.hpp"
#include "server_conf.hpp"

#include <chrono>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::servers {

// How a server logs in, as its grab.conf section says (`auth`).
using Auth = server_conf::Auth;

struct NewServer {
    std::string name;
    std::string host;
    int port = 22;
    std::string user;
    Auth auth = Auth::password;
    std::string key_file;                  // Auth::key
    // Auth::agent: only the agent's key of this fingerprint (`agent_key`); nullopt keeps the section's (a
    // new server: any of them), "" any. Another way to log in drops it.
    std::optional<std::string> agent_key;
    std::vector<std::string> search_roots; // blank = login home
    int max_depth = 4;
    // The most connections grab opens to the server, the window's and a command's alike (each
    // program its own): the ceiling, under which a limit learned from refusals applies
    // (LIMITS.md 3.2); nullopt = automatic (budget::default_budget).
    std::optional<int> max_connections;
    // The proxy (PROXIES.md): nullopt keeps the server's as it is (an edit from a form that doesn't
    // ask; a new server connects directly), kind none is directly. Its password, when one is typed,
    // in proxy->password (memory only): empty keeps the one saved for the same proxy and user, if
    // any, and drops one saved for another.
    std::optional<proxy::Proxy> proxy;
    // The jump host (JUMPHOSTS.md 3.9): another saved server's name; nullopt keeps the server's
    // `jump` line as it is (a new server has none), "" is none. Never beside a proxy.
    std::optional<std::string> jump;
    // `jump_only` (JUMPHOSTS.md decision 5): nullopt keeps the section's (a new server: false).
    std::optional<bool> jump_only;
    // Its own connection keys (SETTINGS.md 3.3, the window's Connection group): nullopt keeps the
    // section's as they are (an edit from a form that doesn't ask: `grab server`); given, each one
    // unset has its line removed, so [grab]'s value applies, else grab's own.
    struct ConnectKeys {
        std::optional<std::string> bind;
        std::optional<std::chrono::milliseconds> connect_timeout; // 0: off
        std::optional<std::chrono::milliseconds> io_timeout;
        bool operator==(const ConnectKeys&) const = default;
    };
    std::optional<ConnectKeys> connect;
};

// nullopt when usable as both a grab.conf section and an rclone remote name, else why not.
[[nodiscard]] std::optional<std::string> validate_name(std::string_view name);

// ---- host keys ---------------------------------------------------------------------------
// Scanned by ssh::scan_host_keys (grab's own client, for every server); grab's known_hosts holds
// the lines ssh::known_host_line writes, which OpenSSH, rclone and grab's client all read.

struct Fingerprint {
    std::string hash; // "SHA256:..."
    std::string type; // "ED25519", "ECDSA", "RSA", as ssh-keygen -l names them
    bool operator==(const Fingerprint&) const = default;
};
// ssh-keygen's name for a key type: "ssh-ed25519" -> "ED25519", "ecdsa-sha2-nistp521" ->
// "ECDSA", "ssh-rsa" -> "RSA".
[[nodiscard]] std::string key_label(std::string_view type);

// Whether `name`, one name of a known_hosts line's host list, stands for host:port as OpenSSH
// reads it: "[host]:port", for port 22 also the plain "host"; a hashed name ("|1|salt|hash")
// when it is the hash of one of those. Plain names match as written, as libssh2 and rclone
// compare them (a hashed one also lower-cased, as OpenSSH hashes it); patterns
// ("*.example.com", "!host") never match.
[[nodiscard]] bool names_host(std::string_view name, std::string_view host, int port);
// `text` (a known_hosts file) without what pins host:port (review G87): such names leave a
// line's host list ("a,[host]:23,b" keeps a and b), and a line left with none goes. Comments,
// marker lines (@revoked, @cert-authority) and other hosts' lines stay as they are.
[[nodiscard]] std::string forget_host(std::string_view text, std::string_view host, int port);
// `existing` known_hosts text plus the lines it does not already contain.
[[nodiscard]] std::string merge_known_hosts(std::string_view existing, const std::vector<std::string>& lines);

// ---- grab.conf text edits (everything else, comments included, is kept) -------------------

// Removes [section] and its lines, plus grab's generated comment line right above it ("# server
// [section]: ...", or 0.19's "# rclone remote [...]: ..."); every block of that name, as
// ini::parse merges them.
[[nodiscard]] std::string remove_section(std::string_view text, std::string_view section);
// Appends `section_text` after one blank line.
[[nodiscard]] std::string append_section(std::string_view text, std::string_view section_text);
// Sets key = value in [section], replacing an existing line or adding one after the header (or
// after the last line of a key in `after` the section has, to keep keys in order); adds the
// section at the top when missing. As ini::parse reads repeats (the last wins), a key set twice,
// or a section in more than one block, has its last line replaced and the earlier ones removed,
// and a new key goes in the last block. Refused when the section, key or value holds a line break or
// another control character (server_conf::check_value, review G28): it would start a line of its
// own.
[[nodiscard]] std::expected<std::string, std::string> set_value(std::string_view text, std::string_view section,
                                                                std::string_view key, std::string_view value,
                                                                std::span<const std::string_view> after = {});
// Removes every `key` line of [section], in every block of that name (SETTINGS.md 3.2: a setting's
// Default); comments, the other keys and the other sections stay as they are. Text without one is
// returned unchanged.
[[nodiscard]] std::string remove_value(std::string_view text, std::string_view section, std::string_view key);
// Replaces grab's generated comment line right above [section] ("# server [section]: ...", or
// 0.19's "# rclone remote [...]: ...") with `comment`; text without that line is returned unchanged.
[[nodiscard]] std::string replace_lead_in(std::string_view text, std::string_view section,
                                          std::string_view comment);

} // namespace grab::servers
