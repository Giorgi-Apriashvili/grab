#include "config.hpp"

#include "conn_budget.hpp"
#include "local_name.hpp"
#include "proxy.hpp"
#include "server_conf.hpp"
#include "ssh_target.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace grab {

const std::string_view example_config = R"(# grab.conf - settings for the `grab` CLI
#
# Location: %APPDATA%\grab\grab.conf  (override with --config PATH or the GRAB_CONFIG env var)
# Same INI dialect as rclone.conf: [section], key = value, comment lines start with ; or #.
# Comments must be on their own line; a ; or # after a value is part of the value.
#
# Each server's section holds its connection details (host, port, user, how it logs in).
# Passwords and key passphrases are NOT stored here: grab keeps them in its own encrypted
# store (%APPDATA%\grab\passwords), and host keys in %APPDATA%\grab\known_hosts. Add servers
# with `grab server add`, change them with `grab server edit NAME` (or grab's Settings).

[grab]
# The rclone.conf grab 0.19 and before kept servers in: a section without `host` takes its
# details from the remote there once (grab only reads it). Blank = grab's own
# (%APPDATA%\grab\rclone.conf, deleted once all its servers are here), then rclone's
# standard one.
rclone_config =
# Editor for `grab config`, e.g.  code --wait   Blank = $VISUAL, then $EDITOR, then notepad.
editor =
# Remote section to use when -r/--remote is not given. Optional when only one remote exists.
default_remote = hetzner
# Defaults for every server whose own section doesn't set them (grab's Settings, Connection): the
# time to reach a server (blank = 30s; off = as long as TCP tries; through a proxy at least 2m),
# the longest wait for it after that (blank = 30s; 1s to 24h), and how many times in a row a
# download or upload tries again after its connection fails, before it fails (blank = 6; 0 to 30;
# the waits between grow: 2, 4, 8, 16, 30, 30s). A run's --contimeout and --timeout win.
# connect_timeout = 30s
# io_timeout = 30s
# retries = 6
# The character a download puts in place of each one Windows can't have in a name (\ / : * ? " <
# > | and control characters), in the window and the grab command (grab's Settings, Transfers).
# Blank = grab's look-alikes (a fullwidth colon for :, and so on), which keep names readable and
# as earlier downloads saved them. A change applies to downloads added after it; files saved
# under the other names download again, and names can meet: a:b and a?b are both a_b, so the
# second is saved as a_b (2). One character Windows can use in a name and that shows: not a
# period, a control, an invisible or bidi character or a combining mark alone; a space in
# quotes: " ".
# name_replace = _
# A log of what grab does (grab's Settings, Logging), written by the window and the grab command
# alike, one line per event: logins and their failures, downloads and uploads, servers added,
# edited, removed, trusted and tested, update checks; the window also logs its changes to files
# on servers and to [grab]'s settings. It names servers, folders and files; a password,
# passphrase or key is never written. Blank = off. log_file: blank =
# %LOCALAPPDATA%\grab\logs\grab.log (another configuration: logs\<its folder>-<id>\grab.log),
# else a full path. At 10 MiB the file becomes grab.1.log and a new one starts; log_keep is how
# many older files stay (blank = 1; 0 = none; up to 99; -1 = all of them).
# log = on
# log_file = C:\Users\alice\grab.log
# log_keep = 1

# One section per server. The section name is what you pass to -r/--remote.
[hetzner]
# The server's address, SSH port (blank = 22) and login.
host = files.example.com
port = 22
user = alice
# How to log in: agent (the keys in Windows' ssh-agent; with key_file, only that one if it holds
# it; with agent_key = SHA256:..., as `ssh-add -l` shows a key, that one and never another), key
# (key_file; its passphrase, if any, in grab's store), password (in grab's store: enter it
# with `grab server edit hetzner`) or stored_key (a key imported from rclone.conf, kept in
# grab's store with its passphrase).
auth = key
key_file = C:\Users\alice\.ssh\id_ed25519
# What the server told grab's Test, which Verify goes by instead of asking again: its shell
# (unix, cmd, powershell, none) and its checksum commands. Left out = not known yet.
# shell_type = unix
# md5sum_command = md5sum
# The rclone remote grab 0.19 and before used for this server (default: this section's name).
# Kept in sections imported from rclone.conf: their partial downloads and 0.19 go by it.
# rclone_remote = hetzner
# How TARGET is located: auto = find where grab's check finds GNU find on the server, else by
# listing folders (Storage Boxes always); ssh = find only; walk = by listing folders (grab 0.19
# and before refuse walk: write rclone, which means the same, while one of them reads this file).
find = auto
# Comma-separated directories to search: absolute (/srv) or relative to the login home
# (learning). Blank or . = the home directory itself.
search_roots = /home/alice
# How deep below each root `find` may look (find -maxdepth).
max_depth = 4
# Connections downloads may open to this server at once, shared by all downloads from it.
# Blank = automatic: 14 on Hetzner Storage Boxes, 12 elsewhere. grab goes by a lower limit it
# learned from the server's refusals, never a higher one; another number here drops it.
max_connections =
# Used only as other servers' jump host (jump below): kept out of searches, downloads and the
# window's Browse and All servers, never the default server; its Test only logs in. Blank = false.
# jump_only = true
# Skip dot-directories such as .cache and .config while searching.
skip_hidden = true
# How every connection to this server is made: the local address to connect from (blank =
# any), the time to reach the server (blank = [grab]'s, else 30s; through a proxy at least 2m
# unless [grab] says off; off = as long as TCP tries, though a proxy's answer still gets
# io_timeout) and the longest wait for it
# after that (blank = [grab]'s, else 30s; 1s to 24h). A run's --bind, --contimeout and --timeout
# win over them.
# bind = 192.0.2.10
# connect_timeout = 30s
# io_timeout = 30s
# A proxy every connection to this server goes through: socks5://host:port (socks5h:// means
# the same) or http://host:port (HTTP CONNECT), with user@ before the host when it wants a
# login. Blank = directly, unless grab's store keeps a proxy for the server (from rclone, or
# the copy for older grabs): choose Directly in Edit to stop using it. The proxy's password is
# never written here: grab keeps it in its store (`grab server edit hetzner`, or Edit in grab's
# Settings). The proxy looks up the server's name, and grab never goes around it: if the proxy
# fails, so does the connection. Tor is 127.0.0.1:9050 (Tor Browser 9150), `ssh -D` often
# 1080, Squid 3128.
# proxy = socks5://127.0.0.1:9050
# proxy = http://alice@proxy.example.com:3128
# Another saved server every connection to this one goes through (a jump host, or bastion): grab
# logs in to it first, as its own section says (its login, host key and proxy), and connects
# onward from there; this server's host and port are as the jump host sees them, and the jump
# host looks the name up. Blank = no jump host. Never beside a proxy or this section's bind (set
# bind on the jump host), and one step only: the jump host can't go through another. grab never
# goes around it: if it fails, so does the connection. Trust the jump host first.
# jump = Main
)";

namespace {

[[nodiscard]] std::optional<std::string> nonblank(const ini::Section& s, std::string_view key) {
    auto v = s.get(key);
    if (!v) return std::nullopt;
    const auto t = util::trim(*v);
    if (t.empty()) return std::nullopt;
    return std::string(t);
}

[[nodiscard]] std::vector<std::string> flag_list(const ini::Section& s, std::string_view key,
                                                 std::string_view fallback) {
    // Present-but-empty means "no flags"; absent means "use the built-in default".
    if (auto v = s.get(key)) return util::split_args(*v);
    return util::split_args(fallback);
}

[[nodiscard]] std::expected<int, std::string> int_value(const ini::Section& s, std::string_view key,
                                                        int fallback) {
    auto v = nonblank(s, key);
    if (!v) return fallback;
    int out = 0;
    const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), out);
    if (ec != std::errc{} || ptr != v->data() + v->size()) {
        return util::failf("[{}] {} must be an integer, got '{}'", s.name, key, *v);
    }
    return out;
}

[[nodiscard]] std::expected<bool, std::string> bool_value(const ini::Section& s, std::string_view key,
                                                          bool fallback) {
    auto v = nonblank(s, key);
    if (!v) return fallback;
    const std::string lower = util::to_lower(*v);
    if (lower == "true" || lower == "yes" || lower == "on" || lower == "1") return true;
    if (lower == "false" || lower == "no" || lower == "off" || lower == "0") return false;
    return util::failf("[{}] {} must be true/false, got '{}'", s.name, key, *v);
}

// The keys grab reads in [grab] and in a server's section (server_conf::keys and its rclone.<key>
// lines aside); any other is named in a notice (N7), never an error.
constexpr std::array grab_keys{std::string_view("rclone"),          std::string_view("rclone_config"),
                               std::string_view("ssh"),             std::string_view("editor"),
                               std::string_view("default_remote"),  std::string_view("connect_timeout"),
                               std::string_view("io_timeout"),      std::string_view("retries"),
                               std::string_view("name_replace"),    std::string_view("log"),
                               std::string_view("log_file"),        std::string_view("log_keep")};
constexpr std::array server_keys{
    std::string_view("rclone_remote"),   std::string_view("search_roots"), std::string_view("find"),
    std::string_view("max_depth"),       std::string_view("max_connections"), std::string_view("jump_only"),
    std::string_view("skip_hidden"),     std::string_view("engine"),       std::string_view("bind"),
    std::string_view("connect_timeout"), std::string_view("io_timeout"),   std::string_view("ssh_options"),
    std::string_view("common_flags"),    std::string_view("folder_flags"), std::string_view("file_flags")};

bool known_server_key(std::string_view key) {
    return std::ranges::contains(server_keys, key) || std::ranges::contains(server_conf::keys, key) ||
           key.starts_with(server_conf::rclone_prefix);
}

// A time key (connect_timeout, io_timeout) as ssh::parse_duration reads it; nullopt when absent.
std::expected<std::optional<std::chrono::milliseconds>, std::string> time_value(const ini::Section& s,
                                                                                 std::string_view key, bool off) {
    auto v = nonblank(s, key);
    if (!v) return std::nullopt;
    const auto t = ssh::parse_duration(*v);
    if (off) {
        if (t) return t; // 0 (off) included
        return util::failf("[{}] {}: not a time grab can read (such as 30s, 1m30s or off)", s.name, key);
    }
    if (t && *t >= min_io_timeout && *t <= max_io_timeout) return t;
    return util::failf("[{}] {}: not a time grab can read (such as 30s or 1m30s; 1s to 24h)", s.name, key);
}

// [grab]'s defaults for every server: the time keys as a server's are read, and retries.
std::expected<GrabDefaults, std::string> grab_defaults(const ini::Section& g) {
    GrabDefaults out;
    auto connect = time_value(g, "connect_timeout", true);
    if (!connect) return util::fail(connect.error());
    out.connect_timeout = *connect;
    auto io = time_value(g, "io_timeout", false);
    if (!io) return util::fail(io.error());
    out.io_timeout = *io;
    if (const auto v = nonblank(g, "retries")) {
        int n = -1;
        const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), n);
        if (ec != std::errc{} || ptr != v->data() + v->size() || n < 0 || n > max_retries) {
            return util::failf("[{}] retries: not a number of tries grab can take (0 to {}), got '{}'", g.name,
                               max_retries, *v);
        }
        out.retries = n;
    }
    // One character, in quotes or not (a space only in quotes: the line is read trimmed).
    if (const auto v = nonblank(g, "name_replace")) {
        const std::string_view c = v->size() >= 2 && v->front() == '"' && v->back() == '"'
                                       ? std::string_view(*v).substr(1, v->size() - 2)
                                       : std::string_view(*v);
        if (const auto why = local::replace_problem(c); !why.empty()) {
            return util::failf("[{}] name_replace: {}, got '{}'", g.name, why, *v);
        }
        out.name_replace = std::string(c);
    }
    // The log (log.hpp): on or off, a full path, and how many older files a rotation keeps.
    if (const auto v = nonblank(g, "log")) {
        const std::string lower = util::to_lower(*v);
        if (lower == "true" || lower == "yes" || lower == "on" || lower == "1") out.log = true;
        else if (lower == "false" || lower == "no" || lower == "off" || lower == "0") out.log = false;
        else return util::failf("[{}] log: on or off, got '{}'", g.name, *v);
    }
    if (const auto v = nonblank(g, "log_file")) {
        const auto p = util::path_from_utf8(*v);
        if (!p.is_absolute() || !p.has_filename()) {
            return util::failf(R"([{}] log_file: not the full path of a file (such as C:\Users\alice\grab.log), got '{}')",
                               g.name, *v);
        }
        out.log_file = p;
    }
    if (const auto v = nonblank(g, "log_keep")) {
        int n = 0;
        const auto [ptr, ec] = std::from_chars(v->data(), v->data() + v->size(), n);
        if (ec != std::errc{} || ptr != v->data() + v->size() || n < min_log_keep || n > max_log_keep) {
            return util::failf("[{}] log_keep: not a number of older log files to keep (-1 for all of them, 0 to {}), got '{}'",
                               g.name, max_log_keep, *v);
        }
        out.log_keep = n;
    }
    return out;
}

} // namespace

std::string name_replace_value(std::string_view c) { return c == " " ? "\" \"" : std::string(c); }

std::string normalize_root(std::string_view root) {
    auto r = util::trim(root);
    if (r == "." || r == "~" || r == "~/") return {};
    if (r.starts_with("~/")) r.remove_prefix(2);
    if (r.starts_with("./")) r.remove_prefix(2);
    while (r.size() > 1 && r.ends_with('/')) r.remove_suffix(1);
    return std::string(r);
}

std::string search_roots_value(const std::vector<std::string>& roots) {
    std::vector<std::string> shown;
    for (const auto& r : roots) shown.push_back(r.empty() ? "~" : r);
    return util::join(shown, ", ");
}

GrabMethod resolve_grab_method(const RemoteSettings& settings, const RcloneRemote& remote) {
    switch (settings.find) {
    case FindMethod::ssh: return GrabMethod::find;
    case FindMethod::rclone: return GrabMethod::walk;
    case FindMethod::auto_detect: break;
    }
    return budget::is_storage_box(remote.host) ? GrabMethod::walk : GrabMethod::probe;
}

namespace {

// rclone's --bind in `flags` as pflag read it, the last one ("--bind=VALUE", "--bind VALUE"):
// nullopt when there is none; its value, or nullopt for one with no value after it.
std::optional<std::optional<std::string>> flag_bind(std::span<const std::string> flags) {
    std::optional<std::optional<std::string>> out;
    for (std::size_t i = 0; i < flags.size(); ++i) {
        const std::string& f = flags[i];
        if (f.starts_with("--bind=")) {
            out.emplace(f.substr(std::string_view("--bind=").size()));
        } else if (f == "--bind") {
            out.emplace(i + 1 < flags.size() && !flags[i + 1].starts_with('-') ? std::optional(flags[++i]) : std::nullopt);
        }
    }
    return out;
}

// ssh.exe's bind in `options` as OpenSSH read it: the first -o BindAddress or -b, its value trimmed.
std::optional<OldBind> option_bind(std::span<const std::string> options) {
    for (std::size_t i = 0; i < options.size(); ++i) {
        const std::string_view arg = options[i];
        if (arg.size() < 2 || arg[0] != '-' || (arg[1] != 'o' && arg[1] != 'b')) continue;
        const std::string_view value = arg.size() > 2 ? arg.substr(2)
                                       : i + 1 < options.size() ? std::string_view(options[++i])
                                                                : std::string_view();
        if (arg[1] == 'b') return OldBind{.key = "ssh_options", .flag = "-b", .value = std::string(util::trim(value))};
        // "Keyword=value" or "Keyword value"; keywords ignore case.
        const auto sep = value.find_first_of("= \t");
        if (util::to_lower(util::trim(value.substr(0, sep))) != "bindaddress") continue;
        std::string_view v = sep == std::string_view::npos ? std::string_view() : util::trim(value.substr(sep + 1));
        if (v.starts_with('=')) v = util::trim(v.substr(1));
        return OldBind{.key = "ssh_options", .flag = "-o BindAddress", .value = std::string(v)};
    }
    return std::nullopt;
}

} // namespace

std::optional<OldBind> old_bind(const RemoteSettings& settings) {
    for (const auto& [key, flags] :
         {std::pair{"common_flags", &settings.common_flags}, std::pair{"folder_flags", &settings.folder_flags}}) {
        const auto bind = flag_bind(*flags);
        if (!bind) continue;
        if (*bind && util::trim(**bind).empty()) continue; // "--bind=": no bind
        return OldBind{.key = key, .flag = "--bind", .value = std::string(util::trim(bind->value_or("")))};
    }
    if (auto bind = option_bind(settings.ssh_options); bind && !bind->value.empty()) return bind;
    return std::nullopt;
}

std::filesystem::path default_grab_config_path() {
    if (auto env = util::getenv_utf8("GRAB_CONFIG"); env && !util::trim(*env).empty()) {
        return util::path_from_utf8(util::trim(*env));
    }
    return util::config_home() / "grab" / "grab.conf";
}

std::string config_key(const std::filesystem::path& config_dir) {
    std::uint64_t h = 1469598103934665603ULL;
    for (const char16_t ch : util::path_from_utf8(util::to_lower(util::path_to_utf8(config_dir))).u16string()) {
        h = (h ^ static_cast<std::uint64_t>(ch)) * 1099511628211ULL;
    }
    return std::format("{:016x}", h);
}

std::optional<std::string> config_folder_name(const std::filesystem::path& grab_conf) {
    std::error_code ec;
    const auto dir = std::filesystem::absolute(grab_conf, ec).parent_path();
    const std::string key = config_key(dir);
    if (key == config_key(util::config_home() / "grab")) return std::nullopt;
    std::string name = util::path_to_utf8(dir.filename());
    return std::format("{}-{}", name.empty() ? "config" : name, key.substr(0, 8));
}

std::filesystem::path grab_rclone_config_path() { return util::config_home() / "grab" / "rclone.conf"; }

std::filesystem::path grab_known_hosts_path() { return util::config_home() / "grab" / "known_hosts"; }

std::filesystem::path standard_rclone_config_path() {
    // Same precedence as rclone itself.
    if (auto env = util::getenv_utf8("RCLONE_CONFIG"); env && !util::trim(*env).empty()) {
        return util::path_from_utf8(util::trim(*env));
    }
    return util::config_home() / "rclone" / "rclone.conf";
}

namespace {
// This thread's hold on the settings lock: how many SettingsLocks, and the file lock they share.
thread_local int settings_depth = 0;
thread_local util::FileLock settings_file;
} // namespace

std::expected<SettingsLock, std::string> lock_settings() {
    if (settings_depth == 0) {
        auto lock = util::lock_file(util::config_home() / "grab" / "settings.lock", std::chrono::seconds(30));
        if (!lock) return util::failf("another grab is still changing its settings ({})", lock.error());
        settings_file = std::move(*lock);
    }
    ++settings_depth;
    SettingsLock held;
    held.held_ = true;
    return held;
}

SettingsLock::SettingsLock(SettingsLock&& other) noexcept : held_(std::exchange(other.held_, false)) {}

SettingsLock::~SettingsLock() {
    if (held_ && --settings_depth == 0) settings_file = util::FileLock{};
}

std::expected<const RemoteSettings*, std::string>
GrabConfig::select(const std::optional<std::string>& name, bool jump_only) const {
    auto find = [&](std::string_view n) -> const RemoteSettings* {
        for (const auto& r : remotes) {
            if (r.name == n) return &r;
        }
        return nullptr;
    };
    auto available = [&]() {
        std::vector<std::string> names;
        for (const auto& r : remotes) names.push_back(r.name);
        return util::join(names, ", ");
    };

    if (remotes.empty()) return util::fail("no servers configured yet; add one with `grab server add`");
    if (name) {
        if (const auto* r = find(*name)) {
            if (r->jump_only && !jump_only) return util::fail(jump_only_text(r->name));
            return r;
        }
        return util::failf("remote '{}' is not defined in grab.conf (available: {})", *name,
                           available());
    }
    if (default_remote) {
        if (const auto* r = find(*default_remote)) {
            if (r->jump_only) {
                return util::failf("{}: pass -r NAME, or set default_remote to another server", jump_only_text(r->name));
            }
            return r;
        }
        return util::failf("default_remote '{}' is not defined in grab.conf (available: {})",
                           *default_remote, available());
    }
    // Jump-only servers aside (JUMPHOSTS.md decision 5).
    std::vector<const RemoteSettings*> usable;
    for (const auto& r : remotes) {
        if (!r.jump_only) usable.push_back(&r);
    }
    if (usable.size() == 1) return usable.front();
    if (usable.empty()) {
        return util::fail("every server is used only as a jump host (jump_only): add one to search with `grab server "
                          "add`, or set jump_only = false in one of them");
    }
    return util::failf("several remotes are defined ({}); pass -r NAME or set default_remote",
                       available());
}

std::vector<const RemoteSettings*> GrabConfig::listed() const {
    std::vector<const RemoteSettings*> out;
    for (const auto& r : remotes) {
        if (!r.jump_only) out.push_back(&r);
    }
    return out;
}

std::string GrabConfig::window_server(std::string_view last) const {
    const auto shown = listed();
    const auto has = [&](std::string_view name) {
        return std::ranges::any_of(shown, [&](const RemoteSettings* r) { return r->name == name; });
    };
    if (has(last) || (last == "*" && shown.size() > 1)) return std::string(last);
    if (default_remote && has(*default_remote)) return *default_remote;
    return shown.empty() ? std::string() : shown.front()->name;
}

std::string jump_only_text(std::string_view name) {
    return std::format("[{}] is used only as a jump host (jump_only in [{}]), so grab doesn't search, list or download "
                       "there",
                       name, name);
}

std::expected<GrabConfig, std::string> parse_grab_config(const ini::Document& doc) {
    GrabConfig cfg;

    if (const auto* g = doc.find("grab")) {
        cfg.rclone = nonblank(*g, "rclone").value_or("");
        if (auto v = nonblank(*g, "rclone_config")) cfg.rclone_config = util::path_from_utf8(*v);
        cfg.ssh = nonblank(*g, "ssh").value_or("");
        if (auto v = nonblank(*g, "editor")) cfg.editor = *v;
        if (auto v = nonblank(*g, "default_remote")) cfg.default_remote = *v;
        auto defaults = grab_defaults(*g);
        if (!defaults) return util::fail(defaults.error());
        cfg.defaults = *defaults;
    }

    for (const auto& s : doc.sections) {
        if (s.name.empty()) continue;
        for (const auto& [key, value] : s.values) {
            if (s.name == "grab" ? !std::ranges::contains(grab_keys, key) : !known_server_key(key)) {
                cfg.unknown_keys.emplace_back(s.name, key);
            }
        }
        if (s.name == "grab") continue;
        RemoteSettings r;
        r.name = s.name;
        r.rclone_remote = nonblank(s, "rclone_remote").value_or(s.name);
        if (auto v = s.get("search_roots")) {
            for (const auto& root : util::split(*v, ',')) {
                r.search_roots.push_back(normalize_root(root));
            }
        }
        if (auto v = nonblank(s, "find")) {
            const std::string method = util::to_lower(*v);
            if (method == "auto") {
                r.find = FindMethod::auto_detect;
            } else if (method == "ssh") {
                r.find = FindMethod::ssh;
            } else if (method == "rclone" || method == "walk") {
                r.find = FindMethod::rclone; // `walk` says it plainly; 0.19 knows only `rclone`
            } else {
                return util::failf("[{}] find must be auto, ssh, rclone or walk, got '{}'", s.name, *v);
            }
        }
        auto depth = int_value(s, "max_depth", 4);
        if (!depth) return util::fail(depth.error());
        if (*depth < 1) return util::failf("[{}] max_depth must be at least 1", s.name);
        r.max_depth = *depth;
        if (nonblank(s, "max_connections")) {
            auto conns = int_value(s, "max_connections", 0);
            if (!conns) return util::fail(conns.error());
            if (*conns < 1 || *conns > 64) {
                return util::failf("[{}] max_connections must be from 1 to 64", s.name);
            }
            r.max_connections = *conns;
        }
        auto jump_only = bool_value(s, "jump_only", false);
        if (!jump_only) return util::fail(jump_only.error());
        r.jump_only = *jump_only;
        auto hidden = bool_value(s, "skip_hidden", true);
        if (!hidden) return util::fail(hidden.error());
        r.skip_hidden = *hidden;
        // 0.20's `engine`, read for a notice only; a value 0.20 would refuse still fails the load,
        // so a file this grab takes still runs 0.20.1 (the way back).
        if (auto v = nonblank(s, "engine")) {
            const std::string engine = util::to_lower(*v);
            if (engine == "rclone") r.engine = Engine::rclone;
            else if (engine == "grab") r.engine = Engine::grab;
            else return util::failf("[{}] engine must be rclone or grab, got '{}'", s.name, *v);
        }
        if (auto v = nonblank(s, "bind")) {
            if (auto bad = server_conf::check_bind(*v)) return util::failf("[{}] bind: {}", s.name, *bad);
            r.bind = *v;
        }
        auto connect = time_value(s, "connect_timeout", true);
        if (!connect) return util::fail(connect.error());
        r.connect_timeout = *connect;
        auto io = time_value(s, "io_timeout", false);
        if (!io) return util::fail(io.error());
        r.io_timeout = *io;
        r.ssh_options = flag_list(s, "ssh_options", "");
        r.common_flags = flag_list(s, "common_flags", default_common_flags);
        r.folder_flags = flag_list(s, "folder_flags", default_folder_flags);
        r.file_flags = flag_list(s, "file_flags", default_file_flags);
        cfg.remotes.push_back(std::move(r));
    }

    return cfg; // no servers yet is valid: `grab server add` adds the first

}

std::expected<GrabConfig, std::string> load_grab_config(const std::filesystem::path& p) {
    auto doc = ini::parse_file(p);
    if (!doc) return util::fail(doc.error());
    auto cfg = parse_grab_config(*doc);
    if (!cfg) return util::failf("{}: {}", util::path_to_utf8(p), cfg.error());
    return cfg;
}

std::expected<RcloneRemote, std::string> parse_rclone_remote(const ini::Document& doc,
                                                             std::string_view name) {
    const auto* s = doc.find(name);
    if (s == nullptr) {
        return util::failf("rclone remote '{}' not found (available: {})", name,
                           util::join(doc.section_names(), ", "));
    }
    const auto type = nonblank(*s, "type").value_or("");
    if (type != "sftp") {
        return util::failf("rclone remote '{}' has type '{}', grab needs an sftp remote", name,
                           type);
    }
    RcloneRemote r;
    r.name = std::string(name);
    auto host = nonblank(*s, "host");
    if (!host) return util::failf("rclone remote '{}' has no host", name);
    r.host = *host;
    auto user = nonblank(*s, "user");
    if (!user) return util::failf("rclone remote '{}' has no user", name);
    r.user = *user;
    auto port = int_value(*s, "port", 22);
    if (!port) return util::fail(port.error());
    if (*port < 1 || *port > 65535) {
        return util::failf("rclone remote '{}' has an invalid port {}", name, *port);
    }
    r.port = *port;
    r.key_file = nonblank(*s, "key_file");
    r.known_hosts_file = nonblank(*s, "known_hosts_file");
    // rclone users write `known_hosts_file = none` to skip host key checks; passing that
    // literally to ssh (-o UserKnownHostsFile=none) disables its known_hosts handling.
    if (r.known_hosts_file && util::to_lower(*r.known_hosts_file) == "none") {
        r.known_hosts_file.reset();
    }
    auto agent = bool_value(*s, "key_use_agent", false);
    r.key_use_agent = agent && *agent;
    r.shell_type = nonblank(*s, "shell_type");
    r.md5sum_command = nonblank(*s, "md5sum_command");
    r.path_override = nonblank(*s, "path_override");
    return r;
}

std::vector<std::string> editor_command(const std::vector<std::string>& candidates,
                                        const std::filesystem::path& file) {
    std::vector<std::string> argv;
    for (const auto& candidate : candidates) {
        argv = util::split_args(candidate);
        if (!argv.empty()) break;
    }
    if (argv.empty()) {
#ifdef _WIN32
        argv = {"notepad"};
#else
        argv = {"vi"};
#endif
    }
    argv.push_back(util::path_to_utf8(file));
    return argv;
}

// ---- generating grab.conf from rclone.conf ---------------------------------------------------

std::string section_name_for(std::string_view remote) {
    return remote == "grab" ? std::string("grab_remote") : std::string(remote);
}

namespace {

// Splits rclone.conf into usable sftp remotes and "name (reason)" labels for the rest.
void classify_remotes(const ini::Document& rclone, std::vector<RcloneRemote>& usable,
                      std::vector<std::string>& skipped) {
    for (const auto& s : rclone.sections) {
        if (s.name.empty()) continue;
        const auto type = nonblank(s, "type").value_or("unknown type");
        if (type != "sftp") {
            skipped.push_back(std::format("{} ({})", s.name, type));
            continue;
        }
        if (auto r = parse_rclone_remote(rclone, s.name)) {
            usable.push_back(std::move(*r));
        } else {
            skipped.push_back(std::format("{} (sftp, incomplete: no host/user or bad port)", s.name));
        }
    }
}

} // namespace

bool is_encrypted_rclone_config(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3); // UTF-8 BOM
    return text.starts_with("# Encrypted rclone configuration") ||
           util::trim(text).starts_with("RCLONE_ENCRYPT_V");
}

std::vector<RcloneRemote> usable_sftp_remotes(const ini::Document& rclone) {
    std::vector<RcloneRemote> usable;
    std::vector<std::string> skipped;
    classify_remotes(rclone, usable, skipped);
    return usable;
}

std::vector<RcloneRemote> missing_remotes(const GrabConfig& cfg, const ini::Document& rclone) {
    std::vector<RcloneRemote> out;
    for (auto& r : usable_sftp_remotes(rclone)) {
        const bool referenced = std::ranges::any_of(
            cfg.remotes, [&](const RemoteSettings& s) { return s.rclone_remote == r.name; });
        if (!referenced) out.push_back(std::move(r));
    }
    return out;
}

std::string_view search_method(const RemoteSettings& settings, const RcloneRemote& remote) {
    switch (resolve_grab_method(settings, remote)) {
    case GrabMethod::find: return "find";
    case GrabMethod::walk: return "walk";
    case GrabMethod::probe: break;
    }
    return "probe";
}

std::string describe_remote(const RcloneRemote& remote, std::string_view method, std::string_view login) {
    if (method.empty()) method = search_method(RemoteSettings{}, remote);
    const char* lookup = method == "find"   ? "with find"
                         : method == "walk" ? "by listing folders"
                                            : "with find, else by listing folders";
    const std::string_view auth = !login.empty()          ? login
                                  : remote.key_use_agent ? "ssh-agent"
                                  : remote.key_file      ? "key file"
                                                         : "password";
    return std::format("{}@{}, {}, lookup {}", local::shown(remote.user), proxy::address(remote.host, remote.port), auth, lookup);
}

std::string lead_in(std::string_view name, std::string_view description) {
    return std::format("# server [{}]: {}", name, description);
}

std::string remote_section(const RcloneRemote& remote, const std::vector<std::string>& search_roots,
                           int max_depth, const std::vector<std::pair<std::string, std::string>>& connection) {
    std::string s;
    s += lead_in(section_name_for(remote.name), describe_remote(remote)) + "\n";
    s += std::format("[{}]\n", section_name_for(remote.name));
    if (connection.empty()) s += std::format("rclone_remote = {}\n", remote.name);
    for (const auto& [key, value] : connection) s += std::format("{} = {}\n", key, value);
    s += "# auto = find where grab's check finds GNU find on the server, else by listing folders\n";
    s += "# (Storage Boxes always); ssh = find only; walk = listing folders (grab 0.19 and before\n";
    s += "# refuse walk: write rclone, which means the same, while one of them reads this file).\n";
    s += "find = auto\n";
    s += "# Where to search: comma-separated absolute (/srv) or home-relative (media) dirs.\n";
    s += "# Blank = the login home. Narrow it to speed up searches on big servers.\n";
    s += search_roots.empty() ? std::string("search_roots =\n")
                              : std::format("search_roots = {}\n", search_roots_value(search_roots));
    s += std::format("max_depth = {}\n", max_depth);
    s += "skip_hidden = true\n";
    s += "# The local address to connect from, the time to reach the server (off = as long as TCP\n";
    s += "# tries) and the longest wait for it after that (1s to 24h). Blank = any, then [grab]'s,\n";
    s += "# else 30s (through a proxy at least 2m, unless [grab] says off) and 30s.\n";
    s += "# bind = 192.0.2.10\n";
    s += "# connect_timeout = 30s\n";
    s += "# io_timeout = 30s\n";
    return s;
}

std::string generate_grab_config(const ini::Document* rclone, std::string_view rclone_path) {
    std::vector<RcloneRemote> usable;
    std::vector<std::string> skipped;
    if (rclone != nullptr) classify_remotes(*rclone, usable, skipped);

    std::string out = "# grab.conf - settings for the `grab` CLI\n#\n";
    if (!usable.empty()) {
        out += "# Generated by `grab --init`; servers imported from\n";
        out += std::format("#   {}\n", rclone_path);
    } else {
        out += "# Generated by `grab --init`. No servers yet: add one with `grab server add`.\n";
    }
    out += "# Each server's section holds its connection details (host, port, user, auth); passwords\n"
           "# are kept in grab's own encrypted store, never here. Manage servers with\n"
           "# `grab server add | list | edit | test | trust | remove` or grab's Settings.\n"
           "# grab.conf.example explains every key.\n"
           "# Comments must be on their own line; a ; or # after a value is part of the value.\n";
    if (!skipped.empty()) {
        out += std::format("#\n# Skipped rclone remotes (grab needs sftp): {}\n",
                           util::join(skipped, ", "));
    }
    out += "\n[grab]\n";
    out += "# The rclone.conf whose remote a section without `host` takes its details from, once (grab\n"
           "# only reads it). Blank = grab's own (%APPDATA%\\grab\\rclone.conf), then rclone's.\n";
    out += "rclone_config =\n";
    out += "# Editor for `grab config`, e.g.  code --wait   Blank = $VISUAL, then $EDITOR, then notepad.\n";
    out += "editor =\n";
    out += "# Remote used when -r/--remote is not given.\n";
    out += std::format("default_remote = {}\n",
                       usable.empty() ? std::string{} : section_name_for(usable.front().name));
    out += "# Defaults for every server whose own section doesn't set them (grab's Settings, Connection):\n"
           "# the time to reach a server (off = as long as TCP tries; through a proxy at least 2m), the\n"
           "# longest wait for it after that (1s to 24h), and how many times in a row a download or\n"
           "# upload tries again after its connection fails (0 to 30; the waits grow: 2, 4, 8, 16, 30,\n"
           "# 30s). Blank = 30s, 30s and 6. A run's --contimeout and --timeout win.\n"
           "# connect_timeout = 30s\n"
           "# io_timeout = 30s\n"
           "# retries = 6\n"
           "# The character downloads put in place of each one Windows can't have in a name (\\ / : * ?\n"
           "# \" < > | and control characters), in the window and the command (Settings, Transfers).\n"
           "# Blank = grab's look-alikes (a fullwidth colon for :, and so on). A change applies to\n"
           "# downloads added after it; files saved under the other names download again, and names\n"
           "# can meet (a:b and a?b as a_b: the second gets \"a_b (2)\"). One character that shows: not\n"
           "# a period, a control, an invisible or bidi character or a combining mark alone; a space in\n"
           "# quotes: \" \".\n"
           "# name_replace = _\n"
           "# A log of what grab does (Settings, Logging), written by the window and the command alike:\n"
           "# logins, downloads and uploads, servers added, edited, removed, trusted and tested, update\n"
           "# checks (the window also logs its changes to files on servers and to [grab]'s settings),\n"
           "# with the names of servers, folders and files, never a password or key. Blank = off.\n"
           "# log_file: blank = %LOCALAPPDATA%\\grab\\logs\\grab.log (another configuration:\n"
           "# logs\\<its folder>-<id>\\grab.log), else a full path. At 10 MiB the file becomes grab.1.log\n"
           "# and a new one starts; log_keep is how many older files stay (blank = 1; 0 = none; up to\n"
           "# 99; -1 = all of them).\n"
           "# log = on\n"
           "# log_file = C:\\Users\\alice\\grab.log\n"
           "# log_keep = 1\n";
    for (const auto& r : usable) {
        out += '\n';
        out += remote_section(r);
    }
    return out;
}

} // namespace grab
