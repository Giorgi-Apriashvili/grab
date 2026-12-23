#pragma once

// The work behind `grab server ...` and grab-gui's Settings, without any prompting: load the
// config files, scan and pin host keys, and add, edit, trust, remove or test a server. The
// CLI (server_cli.cpp) and the GUI (gui/app.cpp) ask their questions their own way and call
// these. Servers live in grab.conf (server_conf.hpp), their passwords in grab's store
// (passwords.hpp) and their host keys in grab's known_hosts; nothing here runs `rclone config`
// or writes an rclone.conf (RCLONE-REPLACEMENT.md, phase 7).

#include "config.hpp"
#include "conn_budget.hpp"
#include "guard.hpp"
#include "key_check.hpp"
#include "passwords.hpp"
#include "proxy.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_hash.hpp"
#include "ssh_pool.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace grab::server_ops {

// Where everything lives, resolved once per operation.
struct Env {
    std::filesystem::path grab_conf;
    std::filesystem::path known_hosts; // grab's
    std::filesystem::path passwords;   // grab's store of this configuration (passwords::path_in)
    GrabConfig cfg;
    std::string grab_text; // grab.conf as it is on disk (or a fresh [grab] block)
    std::vector<std::string> imported;     // servers this load moved from rclone.conf into grab.conf
    std::vector<std::string> import_notes; // that import's notes ("[server] ..."), or why it stopped
    std::string old_files; // the note when this load deleted grab's own old rclone.conf and 'secrets'
    bool old_files_recorded = false; // that note is in imported.json: a notice (notices::for_config)
};

// Reads grab.conf (a missing file is an empty config), after the one-time move of servers from
// rclone.conf into it (rclone_import::apply).
[[nodiscard]] std::expected<Env, std::string> load_env(const std::filesystem::path& grab_conf);

// ---- servers as shown in lists --------------------------------------------------------------

struct ServerInfo {
    std::string name;          // grab.conf section
    std::string rclone_remote;
    bool is_default = false;
    std::vector<std::string> search_roots; // as written in grab.conf ("~" for the login home)
    int max_depth = 4;
    std::optional<int> max_connections; // set in grab.conf; nullopt = automatic
    int default_connections = 12;       // the automatic value for this host
    std::string error;         // non-empty: the section has no connection details, or bad ones
    // From the section (when error is empty):
    std::string host;
    std::string user;
    int port = 22;
    servers::Auth auth = servers::Auth::password;
    std::string key_file;
    std::string agent_key;          // Auth::agent: only this key of the agent's; "" any
    std::string search;             // search_method(): "find", "walk", "probe"
    bool host_key_pinned = false;   // grab's known_hosts has a key for [host]:port, read now (G209)
    // Pinned, and the address showed another key in this run (key_check::changed): a login, or a reading of
    // its keys, met it, and nothing has trusted it or found the pinned one there since.
    bool host_key_changed = false;
    // Whether grab's store has the secret this login uses, saved for this very user@host:port
    // (passwords::value_for): the password (auth = password), the key's passphrase (key, where
    // none is fine too), the imported key (stored_key). nullopt for ssh-agent, and when the store
    // can't be read (store_error says why, for any login: the guard then counts it as routed).
    std::optional<bool> secret_saved;
    std::string store_error;
    // What keeps grab off it (guard.hpp; its rclone extras read from grab's store for this very
    // login): such a server is refused everywhere, Trust included, and the list says why.
    std::vector<guard::Reason> guard;
    // Why grab doesn't connect to it at all, as Test says it: guard::text of `guard`, else a bind
    // left in an old key (engine::connect_settings); empty for a server grab uses.
    std::string unusable;
    // The connection keys its section sets, as grab.conf has them: "bind 10.0.0.2,
    // connect_timeout 10s, io_timeout 1m"; empty when none is. And each of them, for the window's
    // Connection group (unset: not in the section).
    std::string connection_keys;
    std::optional<std::string> bind;
    std::optional<std::chrono::milliseconds> connect_timeout; // 0: off
    std::optional<std::chrono::milliseconds> io_timeout;
    // The proxy it is reached through (guard::route; never its password) and where that comes
    // from: its `proxy` line, or one grab's store keeps for its login in rclone's form (a kept one
    // grab won't use is in `guard`). From the line alone when the store can't be read.
    proxy::Proxy proxy;
    guard::ProxyFrom proxy_from = guard::ProxyFrom::none;
    // Its jump host (JUMPHOSTS.md 3.9, 3.11): the `jump` line as written ("" none; one grab can't
    // follow is said in `unusable`), the servers whose `jump` line names this one, in grab.conf's
    // order, and whether it is used only as a jump host (`jump_only`).
    std::string jump;
    std::vector<std::string> jump_for;
    bool jump_only = false;
};

[[nodiscard]] bool is_default_server(const GrabConfig& cfg, std::string_view name);
[[nodiscard]] std::vector<ServerInfo> list_servers(const Env& env);
// grab's comment above each section with connection details (lead_in) says the lookup as
// list_servers resolves it; grab.conf is written only when one changes.
// `grab --init` writes them before the import fills in the details and grab's store.
[[nodiscard]] std::expected<void, std::string> describe_servers(const Env& env);
[[nodiscard]] const RemoteSettings* find_server(const GrabConfig& cfg, std::string_view name);

// ---- host keys ----------------------------------------------------------------------------

struct HostKeys {
    std::vector<std::string> lines;                  // known_hosts lines to pin
    std::vector<servers::Fingerprint> fingerprints;  // for the user to compare; may be empty
    // What they were beside the keys pinned for the address, as the person was told before they said yes
    // (read_host_keys). A save or Trust checks it again as it pins: a key that differs from one pinned there
    // is taken only when the changed warning was answered, and `same` ones pin nothing new.
    key_check::Case as = key_check::Case::fresh;
};

// The server's host keys and their fingerprints, read by grab's own client (ssh::scan_host_keys:
// handshakes with no login, nothing written): no ssh-keyscan, ssh.exe or ssh-keygen. `watch`: whoever
// waits for it. `reach`: the server's bind, times and proxy (reach_for). Why not, in its words
// (ssh::Problem: what happened, a hint, the library's own text), which also go to grab.log.
[[nodiscard]] std::expected<HostKeys, ssh::Problem> scan_host_keys(const std::string& host, int port,
                                                                   const ssh::Watch& watch = {},
                                                                   const ssh::Reach& reach = {});
// scan_host_keys, and how the keys stand beside those pinned for the address in `env`'s known_hosts: what Add,
// Edit, Trust and Host key… ask, or don't. A changed key goes to grab.log with both fingerprints, and on
// record for the servers there (key_check::note_changed); one that is trusted already ends that record.
// `kept`: the keys this form or run trusted for the address and hasn't saved yet, read again after a login that
// met others (read_keys_after): they count as pinned there, so another key is a changed one, never a new one.
// (An address's pinned keys come first: shown again, they are the trusted ones, whatever `kept` holds.)
struct ReadKeys {
    HostKeys keys; // as a save takes them; `kept` itself, and nothing shown beside it, when that is what was shown
    key_check::Check check;
    std::vector<std::string> servers; // servers_at that address
};
[[nodiscard]] std::expected<ReadKeys, ssh::Problem> read_host_keys(const Env& env, const std::string& host, int port,
                                                                   const ssh::Watch& watch = {},
                                                                   const ssh::Reach& reach = {},
                                                                   const std::optional<HostKeys>& kept = {});
// read_host_keys' comparison of the keys just read (`shown`) with known_hosts' text `known` and `kept`.
struct ComparedKeys {
    HostKeys keys;
    key_check::Check check;
    bool pinned = false; // `known` itself has them: not `kept` alone
};
[[nodiscard]] ComparedKeys compare_keys(std::string_view host, int port, std::string_view known, HostKeys shown,
                                        const std::optional<HostKeys>& kept);
// The saved servers at host:port, in grab.conf's order, whatever their route: they share its pinned keys, so
// trusting another key there replaces it for each. Host names as written, as known_hosts compares them.
[[nodiscard]] std::vector<std::string> servers_at(const Env& env, std::string_view host, int port);
// How server `name`'s host-key fetch (Trust, Add, Edit) connects: its bind, connect_timeout and
// io_timeout as every connection takes them (engine::connect_settings with [grab]'s defaults, which
// refuses a bind left in an old key; engine::connect_time), and its proxy with the proxy's password
// (guard::route), or its jump host (its `jump` line: JUMPHOSTS.md 3.4), whose own Target as its
// connections take it carries each handshake, once that jump host is one grab connects to and is
// trusted ("[Box] goes through Main, whose host key isn't trusted yet: trust Main first ...");
// [grab]'s times alone for a server grab.conf doesn't have yet (Add's form
// gives its own). Refused, before anything connects, for a server the
// guard keeps grab off (guard::text says why and how to clear it; phase 9 step 6): a key pinned
// for a server grab won't use gains nothing, and the fetch would connect past its route; also
// for a `proxy` line grab can't read. A new server has only the environment's guard settings (an
// inherited RCLONE_SFTP_SOCKS_PROXY covers every server).
//
// `Purpose::edit`: the fetch of an Edit, checked against what the save leaves: the section's
// rclone.* lines and `proxy` line even when its details can't be read, and every rclone extra and
// kept proxy the store keeps for the server whatever login it is bound to (update_server binds
// them all to the new login, and takes a kept proxy into the `proxy` line). A store that can't be
// read doesn't count there: the save sets it aside, the way out the guard's text gives.
enum class Purpose { trust, edit };
[[nodiscard]] std::expected<ssh::Reach, std::string> reach_for(const Env& env, std::string_view name,
                                                               Purpose purpose = Purpose::trust);
// The host-key fetch of an Add or an Edit that gives the proxy or the jump host (`wanted.proxy`,
// `wanted.jump`; unset: reach_for's Purpose::edit), through the jump host the save leaves (the one
// given, else the section's `jump` line; never beside a proxy or a bind), else through that proxy
// (none: directly), with its password as typed,
// else, for a server grab.conf has, the one saved for that very proxy and user (update_server
// keeps it), and the times as a login's (engine::connect_time, io_timeout). The form's own connection
// keys (`wanted.connect`) take the section's place for the bind and the times. The guard as
// Purpose::edit has it, but neither the proxies grab's store keeps for the server nor a `proxy`
// line grab can't read: the save replaces them with `wanted.proxy`. A new server has only the
// environment's guard settings.
[[nodiscard]] std::expected<ssh::Reach, std::string> reach_for_save(const Env& env, const servers::NewServer& wanted);

// Whether host:port's keys have to be read (read_host_keys) and asked about before a login there. Not when
// `kept`, the ones trusted in this form or this run, still stand beside known_hosts as they were answered (another
// grab may have pinned one there since: read again); nor, without any for this address, when known_hosts pins it
// with keys a login takes as they are written (key_check::usable). The login's own check refuses any other key
// before a secret is sent (ADD-SERVER.md 5.1).
[[nodiscard]] bool must_read_keys(const Env& env, std::string_view host, int port,
                                  const std::optional<HostKeys>& kept = {});
// Whether a login that failed with `why` has the server's keys read after all, for the changed warning, as they
// weren't read before it: it showed another key than the trusted one, or had nothing in common with grab, which
// offers only the trusted kinds of key; or nothing was trusted there any more. Never for its jump host's.
[[nodiscard]] bool read_keys_after(const ssh::Problem& why);

// Pins `lines` for host:port in known_hosts, in place of every key it held for host:port before
// (servers::forget_host; review G87). Each line has to be one for host:port. Under the settings
// lock, written in one step; a known_hosts that exists but can't be read is an error, never
// replaced by the new lines alone (review G89).
[[nodiscard]] std::expected<void, std::string> pin_host_keys(const std::filesystem::path& known_hosts,
                                                             std::string_view host, int port,
                                                             const std::vector<std::string>& lines);
// Takes host:port's keys out of known_hosts (servers::forget_host), the same way. A missing
// known_hosts has none.
[[nodiscard]] std::expected<void, std::string> forget_host_keys(const std::filesystem::path& known_hosts,
                                                                std::string_view host, int port);

// Why `name` can't be a new server's (server_conf::check_new_name against grab.conf's sections:
// one there already, also one differing only in case), or nullopt when it's free. A name only
// grab's old rclone.conf still has is free.
[[nodiscard]] std::optional<std::string> name_taken(const Env& env, const std::string& name);

// Why the details of `s` can't be saved (server_conf's checks: host, user, port, the key file
// there, the proxy, the jump host as far as `s` alone tells: not itself, not beside a proxy, a bind
// or an address with a zone; search folders; G5, G28), "field: why" for the first problem; nullopt
// when fine. The proxy's host, port and user are checked each on its own, as the window's form has
// them, then as grab.conf's `proxy` line is (server_conf::check_proxy); a SOCKS5 user can't hold
// ':' (rclone's user:password form), as `grab server` asks.
struct Problem {
    // "host", "port", "user", "keyFile", "agentKey", "proxy" (the proxy's host, or the proxy as a whole),
    // "proxyPort", "proxyUser", "proxySecret", "jump", "roots", "bind", "connectTimeout", "ioTimeout"
    std::string field;
    std::string why;
    std::string hint{}; // what to do about it, where the words don't say ("Type it again rather than pasting it.")
};
// A server's name as the window's form sends it: typed for a new server; exactly grab.conf's for a `saved` one (an
// Edit's, the jump host chosen), which may begin or end with a space that isn't the plain one.
[[nodiscard]] std::string form_name(std::string_view sent, bool saved);
// `saved_user`: an Edit's, as it was (server_conf::check_typed_user).
[[nodiscard]] std::optional<Problem> check_server(const servers::NewServer& s, std::string_view saved_user = {});
// Why the key file of `s` (Auth::key) can't log in, looked at on this PC before anything is asked of the
// server (ADD-SERVER.md 5.2; key_file::look): not a private key grab reads, or its passphrase missing or
// wrong. `typed`: the passphrase typed; "" stands for the one a save would keep for the server `env`
// already has (update_server). Its `field` is "keyFile" or "secret"; nullopt when the key opens, for the
// other ways to log in, and for a server that keeps a password beside its key while neither the file nor
// its passphrase is changed. Asked once for each save it can stop: what it finds goes to grab.log.
[[nodiscard]] std::optional<ssh::Problem> check_key(const Env& env, const servers::NewServer& s, const std::string& typed);

// ---- changes ------------------------------------------------------------------------------

// Each change holds the settings lock (config.hpp) and starts from grab.conf as it is then, not
// as it was when `env` was loaded: another grab may have changed it in between. A secret passed
// here is plain: grab's store keeps it encrypted (passwords.hpp), bound to the server's
// user@host:port.

// What a login test of a server that isn't saved so yet learned (try_login), for the save to write with it. A
// save takes it for the login that answered only.
struct Findings {
    passwords::Binding login;
    ssh::ServerCommands commands;       // its shell and sum commands, for its section
    std::optional<ssh::FindCheck> find; // its answer to the find check, for limits.json; none: not asked
};

// Saves the password (Auth::password) or the key's passphrase (Auth::key) in the store, appends the
// grab.conf section (with the commands `found` has) and makes it the default when there is none,
// writes the find answer of `found` to limits.json, then pins `keys`, last (in place of any for the
// server's host and port; none given: known_hosts stays as it is, and a server it doesn't pin isn't
// connected to until Trust). Any of these failing puts the ones before it back, to the byte: nothing
// is left of the save (ADD-SERVER.md 5.5). A proxy (s.proxy) goes into the section's `proxy` line, its password
// into the store bound to the proxy's own user@host:port, and a copy of it in rclone's form
// (rclone.socks_proxy or rclone.http_proxy, bound to the server's login), which grab 0.21-0.25
// refuse the server for rather than connect directly past it (PROXIES.md decision 6). A jump host
// (s.jump, a saved server grab connects to, one with no jump host of its own: JUMPHOSTS.md 3.9)
// goes into the `jump` line as that server's name is spelled, and grab's copy of it for older grabs
// (guard::jump_copy) into the store as rclone.ssh, bound to the server's login; servers whose `jump`
// line already names the new one (a jump host removed and added again) get theirs rewritten.
// `jump_only` as s.jump_only says; such a server never becomes the default. Pins, save-to rules and a
// Save-to folder an older grab's Remove left under its name (the window's Quick access, pins.hpp;
// saveto.hpp; gui.json's `destinations`) go: a new server starts with none. Returns a note, or "".
[[nodiscard]] std::expected<std::string, std::string> add_server(const Env& env, const servers::NewServer& s,
                                                                 const std::optional<std::string>& secret,
                                                                 const std::optional<HostKeys>& keys,
                                                                 const Findings& found = {});

// The answers an edit of `current` starts from (`grab server edit`'s defaults): its details as
// they are, its search folders, depth and connection limit. A section without details (or with
// details grab can't read) starts from a blank host and user, port 22 and a password.
[[nodiscard]] servers::NewServer edit_defaults(const ServerInfo& current);
// The proxy an edit of server `name` starts from (`grab server edit`'s default): what a save
// that leaves NewServer::proxy unset keeps (update_server): its `proxy` line, else the one proxy
// grab's store keeps for it in rclone's form, of any login (the save takes it into the line),
// else directly. Never its password: only whether one is saved for that very proxy and user,
// which an edit that keeps both keeps too. A store that can't be read offers the line's, no
// password (the save sets the store aside, with what it kept). Nothing is offered (`proxy`
// unset, `why` says why) for a `proxy` line grab can't read, or kept proxies grab won't use (both
// kinds, or one it can't read): the edit has to choose.
struct ProxyOffer {
    std::optional<proxy::Proxy> proxy; // without its password; kind none: directly
    guard::ProxyFrom from = guard::ProxyFrom::none;
    bool password_saved = false;
    std::string why;
};
[[nodiscard]] ProxyOffer edit_proxy(const Env& env, std::string_view name);
// The same with grab's store as passwords::load read it, for one load to serve many servers (the
// window's server list).
[[nodiscard]] ProxyOffer edit_proxy(const Env& env, std::string_view name,
                                    const std::expected<passwords::Store, std::string>& store);
// The jump host an Add or an Edit of server `name` starts from (JUMPHOSTS.md 3.12; a name grab.conf
// doesn't have yet: a new server): its `jump` line ("" none; in the jump host's own spelling when it
// names a saved server ignoring case), the saved servers it could go through for the question (not
// itself, nor one that goes through another: one hop), why it can't go through one at all (servers
// go through it; no server to go through; a bind in its section, which is the jump host's), and the
// jump-only question (decision 5): asked only of a saved server others go through or that is
// jump-only already, never of a new one, so a piped Add's answers stay as they were. `lost`: why
// no way is offered when its section has no `jump` line but grab's own copy of a jump host is kept
// for it (grab refuses it rather than go around a jump host, 3.9), so that Directly is only ever
// typed, never taken by Enter.
struct JumpOffer {
    std::string jump;
    std::vector<std::string> servers;
    std::string why_not;
    std::string lost;
    bool asks_jump_only = false;
    bool jump_only = false; // its `jump_only` now
};
[[nodiscard]] JumpOffer edit_jump(const Env& env, std::string_view name);
// The same with grab's store as passwords::load read it, for one load to serve many servers (the
// window's server list).
[[nodiscard]] JumpOffer edit_jump(const Env& env, std::string_view name,
                                  const std::expected<passwords::Store, std::string>& store);
// Saved server `jump` as server `name` would go through it: its name as its section spells it, or
// why not, as the save and the host-key fetch would refuse it: no such server, itself, one that
// goes through another itself (grab takes one jump host), servers going through `name`, one grab
// doesn't connect to ("[Box] goes through Main, which grab doesn't connect to: ..."), or one whose
// host key isn't trusted yet ("... trust Main first ...").
[[nodiscard]] std::expected<std::string, std::string> check_jump(const Env& env, std::string_view name,
                                                                 std::string_view jump);
// The same for the window's Save (JUMPHOSTS.md 3.11), said beside the form's Through list (field
// "jump"): check_jump's reasons, "choose the server to go through" for none, and a jump host whose
// key isn't trusted yet as "Main's host key isn't trusted yet: Trust Main first (Trust… on Main's
// card)"; nullopt when grab can go through it.
[[nodiscard]] std::optional<Problem> check_jump_field(const Env& env, std::string_view name, std::string_view jump);
// Whether an edit from `current` to `wanted` must fetch and confirm the host key again: the
// address changed, no key is pinned yet, or the section had no details to compare with.
[[nodiscard]] bool edit_needs_host_key(const ServerInfo& current, const servers::NewServer& wanted);
// Whether an edit to password login must be given the password: the server didn't use one, has
// none saved for its login (or no details), or its user, host or port changed, so the saved
// password never goes to another server or account without being typed (G40: a page that took
// over the window could otherwise send it anywhere; the store's binding enforces it below the
// window too).
[[nodiscard]] bool edit_needs_password(const ServerInfo& current, const servers::NewServer& wanted);
// Whether an edit from `current` to `wanted` logs in before it is saved (ADD-SERVER.md 5.5): its host, port,
// user, login method, secret (`secret`, or the proxy's, typed), key file, agent key, route (proxy or jump host)
// or bind changed, or the section had no details to compare with. Any other change saves with no login. What
// `wanted` leaves unset, and a secret left blank, keeps the server's.
[[nodiscard]] bool edit_needs_login(const ServerInfo& current, const servers::NewServer& wanted,
                                    const std::optional<std::string>& secret);

// Applies an edit of server `wanted.name` (the name itself cannot change): the section's keys
// with set_value, each only when it changes, search_roots, max_depth and the lead-in comment.
// The store changes only when the login method or the secret changes (G85), or the login moves
// to another user, host or port: the key's passphrase, an imported key and rclone extras move
// with it, a password has to be typed again (G40). A stored_key server keeps its key; no other
// can get one here. `keys`, when given, are pinned (in place of any for the new host and port), and
// `found` written, in add_server's order and with its way back.
// A new user, host or port drops what the old one told grab (shell_type and the sum commands,
// asked again by the next Test), the learned connection limit and timings (G122), and the old
// address's keys unless another server is there (review G87), and the login folder kept for its
// save-to rules (saveto.hpp); its pinned folders and save-to rules stay, as its Save-to folder
// does (pins.hpp).
// The proxy (PROXIES.md 3.3, 3.7): `wanted.proxy` replaces it (none: directly), its password
// typed, else the saved one while the proxy and its user stay the same; unset keeps the server's:
// its `proxy` line (one grab can't read stops the save), else the one proxy the store keeps for
// it in rclone's form, which moves into the line (with its password into the store's
// proxy_password). The proxy password stays bound to the proxy, whatever the server's login does;
// the copy for older grabs (add_server) is kept in step, bound to the new login.
// The jump host (JUMPHOSTS.md 3.9): `wanted.jump` replaces it ("" none), unset keeps the section's
// `jump` line (read whatever else of the section can't be; saved in the jump host's own spelling
// when it names a saved server ignoring case); grab's copy of it (rclone.ssh) is
// written, rewritten or removed in step with the line, bound to the new login (an rclone.ssh the
// import kept is left as it is: it goes on refusing the server). A server others go through can't
// get a jump host itself, and their copies follow its login and route. `wanted.jump_only` set
// writes `jump_only = true` or removes the line; a default_remote naming a server made jump-only
// moves to the next server, as Remove moves it. Returns a note, or "".
[[nodiscard]] std::expected<std::string, std::string> update_server(const Env& env, const servers::NewServer& wanted,
                                                                    const std::optional<std::string>& secret,
                                                                    const std::optional<HostKeys>& keys,
                                                                    const Findings& found = {});

// Pins `keys` for an existing server, in place of those it had (review G87). A refused login of it as
// a jump host, or of its jump host, that the jump-host registry keeps is tried again. Keys that are the ones
// trusted already (HostKeys::as same) change nothing, unless a login wouldn't take them as known_hosts has them:
// then they are written anew. Whether known_hosts was written.
[[nodiscard]] std::expected<bool, std::string> trust_server(const Env& env, std::string_view name,
                                                            const HostKeys& keys);

// Removes the grab.conf section (a default_remote pointing at it moves to the next server that
// isn't jump-only, else is blanked), then
// its saved passwords, its host and port's keys unless another grab.conf section, or a remote of
// an explicit rclone_config whose known_hosts_file is grab's, is at that address (review G87;
// grab's old rclone.conf doesn't count), its file list, learned connection limit and timings
// (G122), its pinned folders (pins.hpp), its save-to rules (saveto.hpp) and its Save-to folder
// (gui.json's `destinations`, SAVETO.md 3.10). Returns a note naming what couldn't be cleaned up
// (the server is gone either way).
[[nodiscard]] std::expected<std::string, std::string> remove_server(const Env& env, std::string_view name);

[[nodiscard]] std::expected<void, std::string> set_default(const Env& env, std::string_view name);

// Settings → Connection, Transfers and Logging (SETTINGS.md 3.4, 3.5, 3.9): [grab]'s `key`
// (connect_timeout, io_timeout, retries, name_replace, log, log_file or log_keep) set to `value` as
// grab.conf takes it ("45s", "off", "3", "_", name_replace_value's "\" \"", "on", a full path,
// "-1"), or its line removed (nullopt: Default), and the change written to the log (log.hpp),
// under the settings lock and only when grab.conf reads back with it (parse_grab_config's checks,
// which name the key). grab.conf is made when it isn't there yet. [grab]'s defaults as they are then.
[[nodiscard]] std::expected<GrabDefaults, std::string> set_grab_default(const std::filesystem::path& grab_conf,
                                                                        std::string_view key,
                                                                        const std::optional<std::string>& value);

struct TestResult {
    // grab's own client, which downloads, searches, lists, previews, plays and verifies: its login
    // and home folder listed (grab_ok), or why not (grab_error), with a hint of what to check and the
    // library's own text where grab has them (ssh::Problem).
    std::optional<bool> grab_ok;
    std::string grab_error;
    std::string grab_hint;
    std::string grab_detail;
    ssh::Kind grab_kind = ssh::Kind::other; // what failed, for whoever adds advice of its own
    // It logged in with nothing: the server asks for no password, and none was sent.
    bool without_password = false;
    // The search folder listed in place of a home folder that can't be; "": the home folder.
    std::string listed;
    // Why grab doesn't connect to the server at all (guard::text, or a bind left in an old key):
    // nothing was tried.
    std::string unusable;
    std::string grab_search; // grab_ok: how searches go there ("with find (GNU find)", "by listing folders (...)")
    std::string checksums;   // grab_ok: "checksums: md5sum", or why verification can't run there
    // The proxy the login went through (never its password; kind none: directly or nothing
    // dialled), for the window's test line; or the jump host's name (JUMPHOSTS.md 3.11).
    proxy::Proxy proxy;
    std::string jump;
    // A server used only as a jump host (jump_only): its Test only logged in.
    bool login_only = false;
    // What the login agreed with the server (decision 3): key exchange, host key, cipher, MAC.
    ssh::Agreed agreed;
    [[nodiscard]] bool ok() const { return grab_ok.value_or(false); }
};

// ---- texts the command and the window show -----------------------------------------------

// How `s` logs in, for `grab server list`: "ssh-agent", "key file", "key file, passphrase
// saved", "password saved", "no password saved (grab server edit NAME)", "key in grab's store",
// "no key in grab's store (grab server edit NAME)", or why grab's store can't be read.
[[nodiscard]] std::string login_text(const ServerInfo& s);
// "host key pinned", or "host key not trusted (grab server trust NAME)".
[[nodiscard]] std::string host_key_text(const ServerInfo& s);
// The proxy `s` goes through, for `grab server list`, never its password: "through the SOCKS5
// proxy alice@127.0.0.1:9050 (in grab.conf)", or for one grab's store keeps "... (kept in grab's
// store: from rclone, or a proxy line since removed; grab server edit NAME writes it into
// grab.conf)"; its jump line, "through the jump host Main" (JUMPHOSTS.md 3.12; one grab can't
// follow is said in `unusable`); "" directly.
[[nodiscard]] std::string route_text(const ServerInfo& s);
// What `s` is to the servers that go through it, for `grab server list`: "jump host for Box, Lab",
// with " (jump host only)" for a jump-only one; "jump host only" for one nothing goes through yet;
// "" for the rest.
[[nodiscard]] std::string jump_host_text(const ServerInfo& s);
// What `s`'s learned connection limit is kept with now (budget::Under, LIMITS.md 3.2): its ceiling
// and the route its grab.conf lines write (server_conf::limit_route: a proxy grab's store keeps
// counts as directly, as for a command's run).
[[nodiscard]] budget::Under limit_under(const ServerInfo& s);
// The learned connection limit that applies to `s` now: limits.json's entry for it, learned under
// limit_under(s); nullopt when none does.
[[nodiscard]] std::optional<budget::Learned> learned_limit(const Env& env, const ServerInfo& s);
// `grab server forget-limit NAME`: drops what grab learned of the server's connections, the number
// and what is kept beside it, whatever it was learned under (LIMITS.md 3.2). Whether there was one.
[[nodiscard]] std::expected<bool, std::string> forget_limit(const Env& env, const std::string& name);
// The route a test of `s` (one of `all`, list_servers') takes, as `grab server test` and the test
// after Add and Edit say it: "through the jump host Main (dragon@65.21.224.123:39909)" (the jump
// host's name alone when `all` has no details of it), "through the SOCKS5 proxy
// alice@127.0.0.1:9050"; "" directly, or for a jump line grab can't follow (the test says why).
[[nodiscard]] std::string test_route_text(const std::vector<ServerInfo>& all, const ServerInfo& s);
// What Remove of server `name` says before it asks (JUMPHOSTS.md 3.11), when servers go through
// it: "Box and Lab go through Main. After removing Main they won't connect until you choose another
// way for them in Edit."; "" when none does.
[[nodiscard]] std::string remove_warning(const Env& env, std::string_view name);
// What the host-key fetch of Add, Edit and Trust says beside the fingerprints when it went
// through `through` and read a key `known_hosts` (grab's) doesn't hold for host:port yet: "Read
// through the SOCKS5 proxy 127.0.0.1:9050. A proxy can show its own key here; if you can, compare
// these fingerprints with the server's owner." (PROXIES.md, "Host keys unchanged"); "" directly,
// or when every key read is pinned there already. A known_hosts that can't be read holds none.
[[nodiscard]] std::string fetch_note(const std::filesystem::path& known_hosts, std::string_view host, int port,
                                     const HostKeys& keys, const proxy::Proxy& through);
// The same for a fetch that went as `through` says (reach_for), through a jump host too (JUMPHOSTS.md
// 3.4): "Read through the jump host Main. Main could connect grab to another machine and show its
// key here; if you can, compare these fingerprints with the server's owner."
[[nodiscard]] std::string fetch_note(const std::filesystem::path& known_hosts, std::string_view host, int port,
                                     const HostKeys& keys, const ssh::Reach& through);

// The window's one-time notice after an import (the names rclone_import::take_banner gives):
// whose connection details moved from rclone.conf into grab.conf, then what each of them still
// needs as `servers` (list_servers, read now) has it: details, Trust, its password. `notes` are
// that import's own ("[server] ..."), when this run made it; they follow, but not those a line
// above already says. One line each, joined by line breaks; "" when it has nothing to say (none
// of the names is a server any more, and no notes).
[[nodiscard]] std::string import_banner(const std::vector<std::string>& names, const std::vector<ServerInfo>& servers,
                                        const std::vector<std::string>& notes);

// The path searches, downloads, previews, Play and verification use: a login through grab's own
// client and its home folder listed over SFTP, what the server's shell and sum commands are
// (ssh::learn_commands, saved in grab.conf when grab.conf doesn't have them yet), the find check,
// which says how its searches go, and the hash check, which says whether downloads can be verified
// there (ssh_hash.hpp). A server the guard keeps grab off, one with a `jump` line grab can't follow
// or a bind left in an old key (`unusable`), or an unpinned one or one whose jump host isn't pinned
// (engine::check_pinned, check_jump_pinned), fails at once, nothing dialled. A server used only as a
// jump host (jump_only) only logs in (`login_only`). A refused login of the jump host (or of this
// server as one) that the jump-host registry keeps is tried again (jump::forget_failure).
// The window's Test takes a seat of the server's own connections (LIMITS.md decision 4): its login
// is a new one through the server's pool (never an idle connection: the Test proves the login works
// now), all of the Test runs on that pool, and the connection stays there afterwards for Browse or
// the account check. Never more than the server's limit; a Test while transfers hold every seat waits
// for one, as Browse does.
struct TestSeat {
    std::shared_ptr<ssh::Pool> pool; // null: stopped while waiting for the seat
    std::shared_ptr<void> seat;      // held for the Test's whole run, given back as it goes
};
using TestOn = std::function<std::expected<TestSeat, std::string>(const std::stop_token& stop)>;
// `on`: the window's seat; empty: a pool of the test's own, one connection (`grab server test`,
// add and edit: nothing else of that command is connected). `stop`: Cancel, which ends the connection
// being made too ("cancelled"); a login already begun is waited for, as what it comes to counts.
[[nodiscard]] std::expected<TestResult, std::string> test_connection(const Env& env, std::string_view name,
                                                                     std::stop_token stop = {}, const TestOn& on = {});

// ---- a login before the save (ADD-SERVER.md 5.1, 5.5) ------------------------------------------

// Which save the details typed are for: a new server's (add_server) or a saved one's Edit (update_server).
enum class Save { add, edit };

// The server as that save would leave it, for a login: worked out by what the save writes from, so what is tested
// is what is saved. An Edit's typed values are among the ones it keeps (the saved password, a passphrase, a
// stored key, the proxy and its password, the agent's key, the jump host, the bind and the times), as
// engine::ssh_target gives them after it. `keys`: the ones just trusted, checked beside known_hosts as the save
// checks them; none: known_hosts' own. Nothing is written. The error is the save's own, or why grab wouldn't
// connect (guard::text, a jump host that isn't trusted yet, no key trusted for the address).
[[nodiscard]] std::expected<ssh::Target, std::string> target_after(const Env& env, Save save,
                                                                   const servers::NewServer& wanted,
                                                                   const std::optional<std::string>& secret,
                                                                   const std::optional<HostKeys>& keys);

// Whether what is typed can be saved although it couldn't be shown to work (Save anyway).
enum class Anyway {
    no,          // something to put right first: not an SSH server, a changed key nobody answered for, a bad key file
    yes,         // with the keys trusted for the address
    without_key, // it can't be reached and nothing is trusted there: saved with no key, so grab doesn't connect until Trust
};
// `why`: what the login, or the reading of the keys before it, failed with; `trusted`: the address's keys are
// (in this form or run, or by known_hosts).
[[nodiscard]] Anyway may_save_anyway(const ssh::Problem& why, bool trusted);

// Why ssh-agent can't log in the server typed in `wanted`, as the login itself says it before it connects (decision
// 6: said before the server is asked for its keys): no agent, none of its keys, not the one the server uses.
// nullopt: it can, a password kept beside it can, or `wanted` doesn't log in with it.
[[nodiscard]] std::optional<ssh::Problem> agent_stuck(const Env& env, Save save, const servers::NewServer& wanted,
                                                      const std::optional<std::string>& secret, const std::stop_token& stop);

// What a login test came to. Nothing was written by it.
struct Tried {
    // As Test has it, for its line (test_lines): what it agreed to, its search and checksums, or what failed.
    TestResult result;
    // For the save (add_server, update_server), once it worked.
    Findings found;
    // Why it failed, with its stage and kind, and the form's field it is about; nullopt when it worked.
    std::optional<ssh::Problem> problem;
    bool read_keys = false;    // read_keys_after(problem)
    Anyway anyway = Anyway::no; // may_save_anyway(problem)
    // The refusal to give the new server's pool with a Save anyway, in the words of the server saved, so that
    // nothing logs in with what was just refused until someone acts (ADD-SERVER.md 5.5). Not a jump host's own
    // refusal: that is kept with the jump host (jump.hpp), whose Test, Trust or Edit ends it, and save_anyway
    // leaves it there.
    std::optional<ssh::Pool::Remembered> refused;
    [[nodiscard]] bool ok() const { return !problem; }
};
// A seat of the saved server's own connections for an Edit's login test, as Test takes one (TestSeat): held for
// the whole of it. Null: stopped while waiting for it. Empty: none to take (a new server, the command).
// The login test connects by itself, not through the saved server's pool, so whoever gives the seat also makes room
// for the connection: once the seat is granted, that pool's idle connections are closed (Pool::trim_idle) down to
// one less than its limit with those in use, or the server sees one more than its limit.
using TakeSeat = std::function<std::expected<std::shared_ptr<void>, std::string>(const std::stop_token& stop)>;
// Logs in once with the details typed, before anything is saved: as target_after has them, `keys` in memory only
// (Watch::known_hosts) and checked as known_hosts' are, before anything secret is sent; then does what Test does:
// its SFTP and home folder, the shell and sum commands, the find check, the checksum check. Nothing is written,
// whatever comes of it (grab.log aside): what the save would write is in Tried::found. A login refused before is
// tried again, as by Test. The words are a form's: they name the host as typed, no saved server. `watch`: whoever
// waits for it; cancelled, the error is "cancelled". Any other error is `seat`'s, or the save's own (a name taken, a
// bad field, a file that can't be read): there was nothing to try. A login there is nothing to make with, as when
// grab's store lost the password an Edit keeps, is a Tried whose problem names the field to fill in.
[[nodiscard]] std::expected<Tried, std::string> try_login(const Env& env, Save save, const servers::NewServer& wanted,
                                                          const std::optional<std::string>& secret,
                                                          const std::optional<HostKeys>& keys, const ssh::Watch& watch = {},
                                                          const TakeSeat& seat = {});
// Save anyway: the save, after a login test or a reading of the keys that failed with `why`, with `keys` as they
// were trusted, or none for a server that couldn't be reached. Refused, with nothing written, where
// may_save_anyway says no, and for a key file that can't log in (check_key). When `why` is the jump host's own
// refused login, that stays kept (jump::kept_failure), where any other save has it tried again. Returns the save's
// note.
[[nodiscard]] std::expected<std::string, std::string> save_anyway(const Env& env, Save save, const servers::NewServer& wanted,
                                                                  const std::optional<std::string>& secret,
                                                                  const std::optional<HostKeys>& keys, const ssh::Problem& why);

// A test's result as `grab server add | edit | test` print it, one line, and a failure's hint on its own:
//   grab: OK, home folder listed, searches with find (GNU find), checksums: md5sum, agreed:
//     curve25519-sha256 ssh-ed25519 chacha20-poly1305@openssh.com
//   grab: OK, logged in (used only as a jump host), agreed: ...
//   grab: FAILED: <why>
//   hint: <what to check>
//   not usable: [Box] connects through an ssh command (rclone.ssh in grab's store), which grab can't, ...
[[nodiscard]] std::vector<std::string> test_lines(const TestResult& t);

} // namespace grab::server_ops
