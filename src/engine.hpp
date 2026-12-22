#pragma once

// The steps behind both front ends (CLI and GUI): load a remote's context, search it, and
// download what was picked. Nothing here reads stdin or writes to the console.

#include "cli.hpp"
#include "config.hpp"
#include "guard.hpp"
#include "ini.hpp"
#include "local_name.hpp"
#include "passwords.hpp"
#include "process.hpp"
#include "remote.hpp"
#include "server_conf.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::ssh {
// ssh_find.hpp, which includes this file by way of file_list.hpp.
struct FindSpec;
struct FindOptions;
struct Found;
} // namespace grab::ssh

namespace grab::engine {

// Everything needed to talk to one server.
struct Context {
    GrabConfig config;
    RemoteSettings settings;
    RcloneRemote remote;  // connection details from grab.conf (server_conf::to_remote)
    std::vector<std::string> imported; // servers the import moved from rclone.conf into grab.conf just now
    GrabMethod grab_method = GrabMethod::probe; // how searches and lists run
    server_conf::Connection connection; // the server's grab.conf section
    std::filesystem::path passwords;    // grab's store of this configuration (passwords::path_in)
    std::vector<std::string> import_notes; // that import's notes, "[server] ..."
    // What keeps grab off the server (guard.hpp), from its settings, grab's store and the
    // environment, read when the context was made.
    guard::Settings guard;
    // Its jump host (JUMPHOSTS.md 3.1, 3.9), for a section with a `jump` line: the jump host's own
    // Context, made from the same grab.conf read, which its connections log in to first; or, when
    // grab can't follow the line, why grab doesn't connect to the server at all (jump_refused,
    // "[Box] jump = Mian: there's no server called Mian: ..."). Neither without a `jump` line.
    std::shared_ptr<const Context> jump;
    std::string jump_refused;
    // For a login test before a save (server_ops::try_login): grab's store as the save will leave it, in place
    // of the file at `passwords` (the jump host's Context has it too); and known_hosts' text with the keys just
    // trusted, for whether this server's key is trusted (its jump host's: as the file has it). Unset: the files.
    std::shared_ptr<const grab::passwords::Store> store;
    std::optional<std::string> known_hosts;
};

// The Context of `settings`, a server of `config` whose grab.conf section holds `connection`, in
// the configuration at `grab_conf` (whose state_dir keeps its passwords). The guard reads grab's
// store (one decryption) for the server's rclone extras; a server it has a reason for is refused
// wherever grab would connect to it (ssh_target), as there is nothing left to send it to. A `jump`
// line's jump host comes from `doc`, grab.conf as the caller read it (nullptr: read from
// grab_conf now), through jump_context; the server's own section mustn't set what the jump host
// does instead (a bind: the first hop's; a proxy grab's store keeps for it). `store`: grab's store as a
// save will leave it (Context::store); nullptr: the file.
[[nodiscard]] Context make_context(GrabConfig config, RemoteSettings settings, server_conf::Connection connection,
                                   const std::filesystem::path& grab_conf, const ini::Document* doc = nullptr,
                                   std::shared_ptr<const passwords::Store> store = nullptr);

// The jump host called `jump` of server `server` (its `jump` line, JUMPHOSTS.md 3.9), as grab.conf
// (`config`, `doc`) has it: the saved server of that name (as section names match: no two differ
// only in case), with its own Context and no jump host of its own (one hop, decision 2). Else why
// grab doesn't connect to `server` (3.13): no such server (`saved`: grab's store keeps the copy of
// a jump host saved for it, so the server was there and has gone since: "any more"), itself, one
// that goes through another, one without connection details or with details grab can't read, one
// grab doesn't connect to ("[Box] goes through Main, which grab doesn't connect to: <why>": its
// guard, a bind left in an old key).
[[nodiscard]] std::expected<std::shared_ptr<const Context>, std::string>
jump_context(const GrabConfig& config, const ini::Document& doc, std::string_view server, std::string_view jump,
             const std::filesystem::path& grab_conf, bool saved = false,
             std::shared_ptr<const passwords::Store> store = nullptr);

// grab.conf + the selected server's section. Errors are ready to show. With `import`, first the
// one-time move of servers from rclone.conf into grab.conf (rclone_import::apply), which takes
// the settings lock when a section waits for it; the window's UI thread passes false. `jump_only`: a
// server named that is used only as a jump host is given too (a Test, which only logs in there).
[[nodiscard]] std::expected<Context, std::string>
load_context(const std::filesystem::path& config_path, const std::optional<std::string>& remote_name,
             bool import = true, bool jump_only = false);

// Whether grab may reach the context's server: grab's known_hosts has a key for its [host]:port
// (server_conf::pinned, read now). Else "host key not trusted: use Trust", before grab's client
// dials (Main's fail2ban counts each handshake cut short). ssh_target asks it.
[[nodiscard]] std::expected<void, std::string> check_pinned(const Context& ctx);
// The same for `jump_host`, the jump host of server `server` (JUMPHOSTS.md 3.4: trust the jump host
// first): "[Box] goes through Main, whose host key isn't trusted yet: trust Main first (...)".
[[nodiscard]] std::expected<void, std::string> check_jump_pinned(const Context& jump_host, std::string_view server);

// What keeps grab off the context's server (guard.hpp): none for most servers.
[[nodiscard]] std::vector<guard::Reason> grab_blockers(const Context& ctx);

// A server's connection settings for one run (RCLONE-REPLACEMENT.md, phase 8 step 3 and phase 9
// step 7): grab.conf's bind, connect_timeout and io_timeout, then the command's --bind,
// --contimeout and --timeout (`given`), which win; a blank --bind clears the server's bind. The bind
// with the setting it came from, for messages ("bind in [Main]", "--bind"). A bind left in an old
// key with no `bind` key (old_bind: common_flags' or folder_flags' --bind, ssh_options' -o
// BindAddress or -b) is an error that says to write it as `bind`: grab doesn't connect to the
// server rather than connect from another address (a VPN or a firewall rule may count on it), so
// every connection refuses it, Trust's and Test's too. The old keys' --contimeout and --timeout
// aren't read (a notice says what to write instead).
// [grab]'s connect_timeout and io_timeout (`defaults`, SETTINGS.md 3.4) come after the server's
// own: the order is the command's flag, the server's key, [grab]'s key, then grab's own 30 s.
struct ConnectSettings {
    std::optional<std::string> bind;
    std::string bind_from;
    std::optional<std::chrono::milliseconds> connect_timeout; // 0: off; the command's or the server's own
    std::optional<std::chrono::milliseconds> io_timeout;      // the command's, the server's or [grab]'s
    // [grab]'s connect_timeout, which connect_time takes when neither the command nor the server
    // says one (0: off).
    std::optional<std::chrono::milliseconds> default_connect_timeout;
};
[[nodiscard]] std::expected<ConnectSettings, std::string> connect_settings(const RemoteSettings& settings,
                                                                           const ConnectOptions& given = {},
                                                                           const GrabDefaults& defaults = {});

// The time to connect through a proxy when neither grab.conf's connect_timeout nor the command's
// --contimeout says one (PROXIES.md 2, "Time"): Tor's own SocksTimeout, as a first Tor circuit can
// take a minute; it covers reaching the proxy, its handshake and its own connection to the server.
inline constexpr std::chrono::milliseconds proxy_connect_timeout{120'000};

// The time a connection of `reach` gets to connect (`proxied`: through a proxy): the command's or
// the server's own, as it is; else [grab]'s, through a proxy at least proxy_connect_timeout (0
// stays off: no limit); else proxy_connect_timeout through a proxy. nullopt: grab's own 30 s.
[[nodiscard]] std::optional<std::chrono::milliseconds> connect_time(const ConnectSettings& reach, bool proxied);

// The tries again of a download or upload of the context's configuration ([grab] retries, else
// default_retries), read when the transfer starts.
[[nodiscard]] int retries(const Context& ctx);

// How a download of the context's configuration names its files on this PC ([grab]
// name_replace): read when the download is added (the window) or the command starts.
[[nodiscard]] local::Mapping mapping(const Context& ctx);

// How grab's own SSH client logs in to the context's server: its grab.conf section, with the
// secrets grab's store keeps for exactly that login and its proxy (ssh::target_for, guard::route),
// once nothing keeps grab off it (grab_blockers; the error names the setting and how to clear it,
// guard::text; then a `jump` line grab can't follow, Context::jump_refused), its connection
// settings are usable (connect_settings, with the command's own `given`; through a proxy
// proxy_connect_timeout when neither sets connect_timeout) and check_pinned passes. Through a jump
// host (JUMPHOSTS.md 3.1) the jump host's own Target, as ssh_target makes it for the jump host's
// Context (its store, proxy, bind and times; `given` too: --contimeout and --timeout for both hops,
// --bind for the first), goes in Target::jump; its pin is checked first ("[Box] goes through Main,
// whose host key isn't trusted yet: trust Main first ...").
[[nodiscard]] std::expected<ssh::Target, std::string> ssh_target(const Context& ctx, const ConnectOptions& given = {});
// The route of `target` for -v, after "Box through grab's own SSH client": "" directly, else
// ", through the SOCKS5 proxy alice@127.0.0.1:9050 (2 min to connect)", never the password, or
// ", through the jump host Main (dragon@65.21.224.123:39909)" (JUMPHOSTS.md 3.12).
[[nodiscard]] std::string route_text(const ssh::Target& target);
// The times `target` connects with and the tries again of a transfer (`retries`), for -v: "30 s to
// connect, 30 s for each answer, 6 tries again" ("no time limit to connect" for off).
[[nodiscard]] std::string times_text(const ssh::Target& target, int retries);

// A search, list or Browse through grab's own SSH client: find over an exec channel where the
// server's check says it works, else the SFTP walk (RCLONE-REPLACEMENT.md, phase 4).
struct GrabSide {
    // The server's pool, shared with the program's other users of it (the window's downloads; a
    // command's download after its search, so it logs in once). None: one made for the call.
    std::shared_ptr<ssh::Pool> pool;
    // How many connections a walk takes, asked once the walk is chosen (the window takes its
    // fetch::Listing seat of up to 8 then). Unset: 4.
    std::function<int()> walk_seat;
    // How it goes (find or the walk), once chosen and before it starts.
    std::function<void(const ssh::Lookup&)> on_lookup;
    // Entries so far, now and then: found by find, looked at by the walk (from the walk's threads).
    std::function<void(std::size_t)> progress;
    // The find check's answers kept across runs (find_memory). None: asked once per pool.
    ssh::FindMemory memory;
};

struct SearchRequest {
    std::string target; // words, glob, or a remote path containing '/'
    Mode mode = Mode::file;
    bool exact = false;
    std::optional<int> depth; // overrides the remote's max_depth
    GrabSide grab;
};

struct Hit {
    std::string path;                  // remote path, in grab's form (rclone_enc::grab_path)
    std::string name;                  // last path component
    std::optional<std::uint64_t> size; // files only
    bool dir = false;                  // a folder, where one search returns both kinds (browse)
    std::optional<std::int64_t> modified{}; // Unix seconds
};

struct SearchResult {
    std::vector<Hit> hits; // ranked best first (see rank_matches)
    std::vector<std::string> roots; // searched roots ("" = login home), for messages
    int max_depth = 0;
    // What the lookup couldn't look at while the rest was found (review G55): folders it couldn't
    // read, a search root that failed, find's loop warnings ("a/b: permission denied").
    std::vector<std::string> notes;
};

// Called with each step grab's client takes on the server just before it does it ("sftp stat
// <path>", "exec <find command>", "sftp walk <roots>"), for --verbose and the window's details.
using CommandHook = std::function<void(const std::vector<std::string>&)>;

// The remote's search roots; "" (the login home) when none are set.
[[nodiscard]] std::vector<std::string> search_roots(const Context& ctx);

// A search's result from the entries found: duplicates dropped, ranked best first
// (rank_matches), sizes and dates kept.
[[nodiscard]] SearchResult make_result(const Context& ctx, const SearchRequest& req, std::vector<RemoteEntry> entries);

// Looks the target up through grab's own client: a path target is one SFTP STAT; a name search
// runs find or the walk (req.grab). An error means the lookup itself failed; no matches is a
// successful, empty result. Only `run.stop` of `run` counts.
[[nodiscard]] std::expected<SearchResult, std::string>
search(const Context& ctx, const SearchRequest& req, const proc::RunOptions& run = {},
       const CommandHook& on_command = {});
// Folders and files at once (the window's searches), `req.mode` aside: one find or one walk lists
// both kinds, where a search per kind walked the server twice (review G197).
[[nodiscard]] std::expected<std::pair<SearchResult, SearchResult>, std::string>
search_both(const Context& ctx, const SearchRequest& req, const proc::RunOptions& run = {},
            const CommandHook& on_command = {});

// The pool a lookup uses, `side`'s, else one made for it (of 4 connections).
[[nodiscard]] std::expected<std::shared_ptr<ssh::Pool>, std::string> grab_pool(const Context& ctx,
                                                                              const GrabSide& side);
// How a search or list goes there: ssh::choose_lookup with the context's method (the check asked
// once per pool, unless side.memory has its answer), told to side.on_lookup. "search cancelled"
// when stopped.
[[nodiscard]] std::expected<ssh::Lookup, std::string> grab_lookup(const Context& ctx, ssh::Pool& pool,
                                                                  const GrabSide& side, std::stop_token stop);
// find for a search or list on the way grab_lookup chose, shown to `on_command`. When it fails as
// it does where there's no find for grab (ssh::FindFailed::about_find) on an answer known from
// before (saved by an earlier run, or asked earlier in the program), the check is asked again at
// once (ssh::recheck_lookup) and `way` becomes its answer, told to side.on_lookup: find runs
// again, or nullopt says to walk. "search cancelled" when stopped.
[[nodiscard]] std::expected<std::optional<ssh::Found>, std::string>
grab_find(const Context& ctx, ssh::Pool& pool, const GrabSide& side, ssh::Lookup& way, const ssh::FindSpec& spec,
          const ssh::FindOptions& options, const CommandHook& on_command);
// The find check's answers for `target`'s login (user@host:port), kept in limits.json
// (`limits_file`, learned_limits_path) beside the learned connection limits, so the window and
// the command ask a server once a week rather than once per run (ssh::find_check_trust); a host,
// port or user changed is another login, asked again. `report` (may be empty) hears how each
// write went. `before`: gui.json's old "serverLimits", kept when an answer makes the file
// (save_find_check).
[[nodiscard]] ssh::FindMemory find_memory(const std::filesystem::path& limits_file, const ssh::Target& target,
                                          std::function<void(const std::expected<void, std::string>&)> report,
                                          std::map<std::string, int> before = {});
// The way chosen in words, after "searching" or "listing" (-v, the window): "with find (GNU
// find)", "by listing folders (a Storage Box has no find)", "by listing folders (its answer to
// grab's find check: ...)"; a saved answer with its date ("with find (GNU find, checked on
// 2026-10-27)"), one asked again with why.
[[nodiscard]] std::string lookup_text(const Context& ctx, const ssh::Lookup& way);

} // namespace grab::engine
