#include "server_ops.hpp"

#include "config.hpp"
#include "conn_budget.hpp"
#include "engine.hpp"
#include "file_list.hpp"
#include "gui_state.hpp"
#include "ini.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "key_file.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "passwords.hpp"
#include "pins.hpp"
#include "proxy.hpp"
#include "rclone_encoding.hpp"
#include "rclone_import.hpp"
#include "saveto.hpp"
#include "server_conf.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_find.hpp"
#include "ssh_hash.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <system_error>
#include <tuple>
#include <utility>

namespace grab::server_ops {

namespace {

std::expected<void, std::string> write_grab_conf(const Env& env, const std::string& text) {
    if (text == env.grab_text) return {};
    return util::write_file_atomic(env.grab_conf, text);
}

// grab.conf into `env`, its text and settings; a missing file is an empty config. True when the
// file exists.
std::expected<bool, std::string> read_grab_conf(Env& env) {
    auto text = util::read_file_if_exists(env.grab_conf);
    if (!text) return util::fail(text.error());
    if (!*text) {
        env.grab_text = generate_grab_config(nullptr, "");
        env.cfg = GrabConfig{};
        return false;
    }
    env.grab_text = std::move(**text);
    auto doc = ini::parse(env.grab_text);
    if (!doc) return util::failf("{}: {}", util::path_to_utf8(env.grab_conf), doc.error());
    auto cfg = parse_grab_config(*doc);
    if (!cfg) return util::failf("{}: {}", util::path_to_utf8(env.grab_conf), cfg.error());
    env.cfg = std::move(*cfg);
    return true;
}

// For a change: the settings lock, and grab.conf read again under it, so the change starts from
// the file as it is rather than as it was when `loaded` was read; another grab may have changed
// it meanwhile (review G175).
struct Locked {
    SettingsLock lock;
    Env env;
};

std::expected<Locked, std::string> lock_current(const Env& loaded) {
    auto lock = lock_settings();
    if (!lock) return util::fail(lock.error());
    Env env = loaded;
    if (auto read = read_grab_conf(env); !read) return util::fail(read.error());
    return Locked{.lock = std::move(*lock), .env = std::move(env)};
}

// The connection details of server `name` in `text` (grab.conf): nullopt when its section has
// none (not imported yet, or written by hand without them), the error when they can't be read.
std::expected<std::optional<server_conf::Connection>, std::string> connection_in(std::string_view text,
                                                                                 std::string_view name) {
    auto doc = ini::parse(text);
    if (!doc) return util::fail(doc.error());
    const auto* section = doc->find(name);
    if (section == nullptr) return std::nullopt;
    return server_conf::parse(*section);
}

// connection_in, and for a section only its `jump` line keeps from being read (beside a proxy,
// itself, a zone: server_conf::jump_refused) its details with that refusal, so that the list, Test
// and Edit's save all start from the details the section holds.
struct Details {
    std::expected<std::optional<server_conf::Connection>, std::string> connection;
    std::string refused;
};

Details details_in(std::string_view text, std::string_view name) {
    Details out{.connection = connection_in(text, name), .refused = {}};
    if (out.connection) return out;
    const auto doc = ini::parse(text);
    if (const auto* section = doc ? doc->find(name) : nullptr) {
        if (auto r = server_conf::jump_refused(*section)) {
            out.connection = std::optional(std::move(r->connection));
            out.refused = std::move(r->why);
        }
    }
    return out;
}

std::vector<std::string> section_names(const Env& env) {
    std::vector<std::string> names;
    if (auto doc = ini::parse(env.grab_text)) {
        for (const auto& s : doc->sections) {
            if (!s.name.empty()) names.push_back(s.name);
        }
    }
    return names;
}

// Whether something but the grab server `except` still needs host:port's keys in grab's
// known_hosts: another grab.conf section at that address (two logins on one machine share its
// host keys), or a remote of an explicit rclone_config whose known_hosts_file is grab's (one
// rclone, run on its own, still checks with them). Host names as written, as known_hosts readers
// compare them. grab's old rclone.conf doesn't count: it still lists every imported server. An
// explicit rclone.conf that can't be read counts as needing them.
bool used_by_another(const Env& env, std::string_view host, int port, std::string_view except) {
    if (auto doc = ini::parse(env.grab_text)) {
        for (const auto& s : doc->sections) {
            if (s.name.empty() || s.name == "grab" || s.name == except) continue;
            const auto c = server_conf::parse(s);
            if (c && *c && (*c)->host == host && (*c)->port == port) return true;
        }
    }
    if (!env.cfg.rclone_config) return false;
    auto text = util::read_file_if_exists(*env.cfg.rclone_config);
    if (!text) return true;
    if (!*text) return false;
    if (is_encrypted_rclone_config(**text)) return true;
    auto doc = ini::parse(**text);
    if (!doc) return true;
    const std::string grab_known = util::to_lower(util::path_to_utf8(env.known_hosts.lexically_normal()));
    for (const auto& section : doc->sections) {
        if (section.name.empty()) continue;
        const auto at = section.get("host");
        if (!at || util::trim(*at) != host) continue;
        int other_port = 22;
        if (const auto p = section.get("port"); p && !util::trim(*p).empty()) {
            const auto v = util::trim(*p);
            if (std::from_chars(v.data(), v.data() + v.size(), other_port).ec != std::errc{}) continue;
        }
        if (other_port != port) continue;
        const auto file = section.get("known_hosts_file");
        if (file && !util::trim(*file).empty() &&
            util::to_lower(util::path_to_utf8(util::path_from_utf8(util::trim(*file)).lexically_normal())) == grab_known) {
            return true;
        }
    }
    return false;
}

// host:port's keys out of grab's known_hosts once nothing needs them but the grab server
// `except`'s (review G87): why not, else "".
std::string forget_unused_keys(const Env& env, std::string_view host, int port, std::string_view except) {
    if (host.empty() || used_by_another(env, host, port, except)) return {};
    auto forgot = forget_host_keys(env.known_hosts, host, port);
    return forgot ? std::string{} : std::format("its host keys could not be removed from {}: {}",
                                                util::path_to_utf8(env.known_hosts), forgot.error());
}

// What grab learned about a server and keeps per name beside its configuration, dropped when the
// server goes or moves to another login (G122): its learned connection limit and the window's
// timings ("<step>:<server>" in gui.json). Why not, else "".
std::string forget_learned(const Env& env, const std::string& name) {
    std::vector<std::string> failed;
    if (auto dropped = save_learned_limit(learned_limits_path(env.grab_conf), name, std::nullopt); !dropped) {
        failed.push_back(std::format("its learned connection limit ({})", dropped.error()));
    }
    const auto gui = state_dir(env.grab_conf) / "gui.json";
    auto state = read_gui_state(gui); // one that can't be read is left alone
    if (state && *state) {
        const auto erased = std::erase_if((*state)->timings, [&](const auto& kv) {
            const auto colon = kv.first.find(':');
            return colon != std::string::npos && std::string_view(kv.first).substr(colon + 1) == name;
        });
        if (erased > 0) {
            if (auto saved = save_gui_state(gui, **state); !saved) {
                failed.push_back(std::format("its timings ({})", saved.error()));
            }
        }
    }
    return failed.empty() ? std::string{} : "grab couldn't forget " + util::join(failed, " and ");
}

// The window's pins of server `name` (Quick access, pins.hpp) dropped: when it is removed, and when
// a new server takes a name whose pins an older grab's Remove left (`leftover`). An Edit keeps
// them, as it keeps the Save-to folder. What to tell: a pins file that couldn't be read and was
// moved aside, and why they stay; else "".
std::string forget_pins(const Env& env, const std::string& name, bool leftover) {
    const auto done = pins::update(pins::path_for(env.grab_conf), [&](pins::Pins& p) -> std::expected<bool, std::string> {
        return pins::forget_server(p, name);
    });
    std::vector<std::string> notes;
    if (!done.aside.empty()) {
        notes.push_back(std::format("the window's pinned folders couldn't be read ({}) and were moved aside to {}", done.damaged,
                                    util::path_to_utf8(done.aside)));
    }
    if (!done.error.empty()) {
        if (!leftover) {
            notes.push_back(done.error); // "grab couldn't save Quick access: <why>"
        } else {
            std::string_view why = done.error;
            if (why.starts_with(pins::cant_save)) why.remove_prefix(pins::cant_save.size());
            notes.push_back(std::format("pins an older grab left under this name could not be removed: {}", why));
        }
    }
    return util::join(notes, "; ");
}

// The save-to rules of server `name` (saveto.hpp) changed by `edit`: all dropped when it is
// removed, or when a new server takes a name whose rules an older grab's Remove left (`leftover`);
// only the login folder kept for them on an Edit to another user, host or port. An Edit keeps the
// rules themselves, as it keeps the Save-to folder. What to tell: a rules file that couldn't be
// read and was moved aside, and why they stay; else "".
std::string change_saveto(const Env& env, bool leftover, const std::function<bool(saveto::Rules&)>& edit) {
    const auto done = saveto::update(saveto::path_for(env.grab_conf),
                                     [&](saveto::Rules& r) -> std::expected<bool, std::string> { return edit(r); });
    std::vector<std::string> notes;
    if (!done.aside.empty()) {
        notes.push_back(std::format("the window's save-to rules couldn't be read ({}) and were moved aside to {}", done.damaged,
                                    util::path_to_utf8(done.aside)));
    }
    if (!done.error.empty()) {
        if (!leftover) {
            notes.push_back(done.error); // "grab couldn't save the save-to rules: <why>"
        } else {
            std::string_view why = done.error;
            if (why.starts_with(saveto::cant_save)) why.remove_prefix(saveto::cant_save.size());
            notes.push_back(std::format("save-to rules an older grab left under this name could not be removed: {}", why));
        }
    }
    return util::join(notes, "; ");
}

// The window's Save-to folder of server `name` (gui.json `destinations`) dropped: when it is
// removed, and when a new server takes a name an older grab's Remove left one under (SAVETO.md
// 3.10). An Edit keeps it. A gui.json that can't be read is left alone. Why not, else "".
std::string forget_save_to(const Env& env, const std::string& name) {
    const auto gui = state_dir(env.grab_conf) / "gui.json";
    auto state = read_gui_state(gui);
    if (!state || !*state || (*state)->destinations.erase(name) == 0) return {};
    if (auto saved = save_gui_state(gui, **state); !saved) {
        return std::format("grab couldn't forget its Save-to folder ({})", saved.error());
    }
    return {};
}

// grab's store, for a change, and what the change has to tell. One that can't be read at all is
// an error; one that can't be decrypted or parsed is moved aside (passwords::load_for_change, as
// G211 did for the old store) and the change starts from an empty one, so that a reset Windows
// password never leaves grab without a way out. `note` then names the file it went to and the
// servers but `except` that need their secret again: a password is typed again with Edit, a key
// kept in the store can't be (the import never redoes a server), so that one switches to a key
// file or ssh-agent.
struct StoreForChange {
    passwords::Store store;
    std::string note;
};

std::expected<StoreForChange, std::string> load_store(const Env& env, std::string_view except) {
    auto loaded = passwords::load_for_change(env.passwords);
    if (!loaded) {
        return util::failf("grab's saved passwords ({}) can't be read: {}", util::path_to_utf8(env.passwords),
                           loaded.error());
    }
    StoreForChange out{.store = std::move(loaded->store), .note = {}};
    if (!loaded->set_aside) return out;
    std::vector<std::string> typed;
    std::vector<std::string> stored_key;
    for (const auto& name : section_names(env)) {
        if (name == "grab" || name == except) continue;
        const auto c = connection_in(env.grab_text, name);
        if (!c || !*c) continue;
        if ((*c)->auth == servers::Auth::password) typed.push_back(name);
        if ((*c)->auth == servers::Auth::stored_key) stored_key.push_back(name);
    }
    out.note = std::format("grab's saved passwords couldn't be read (another Windows account's, or damaged) and were "
                           "moved aside to {}, with any proxy or ssh command a server kept there (such a server now "
                           "connects directly, or through the proxy its grab.conf section gives it, whose password "
                           "is typed again with Edit)",
                           util::path_to_utf8(*loaded->set_aside));
    if (!typed.empty()) out.note += std::format("; enter the password of {} again with Edit", util::join(typed, ", "));
    if (!stored_key.empty()) {
        out.note += std::format("; {} logged in with a key kept in grab's store: choose a key file or ssh-agent for {} "
                                "with Edit",
                                util::join(stored_key, ", "), stored_key.size() == 1 ? "it" : "them");
    }
    return out;
}

// The grab.conf keys of `c` set in [name], each only when it differs; a key `c` leaves out is
// blanked where the section has it. A key the section lacked goes after the one before it in
// server_conf::keys' order (after the header when it has none), so they stay in that order.
std::expected<std::string, std::string> set_connection(std::string text, std::string_view name,
                                                       const server_conf::Connection& c) {
    auto doc = ini::parse(text);
    if (!doc) return util::fail(doc.error());
    const auto* section = doc->find(name);
    const auto wanted = server_conf::lines(c);
    std::map<std::string, std::string, std::less<>> values(wanted.begin(), wanted.end());
    const std::span<const std::string_view> keys = server_conf::keys;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::string_view key = keys[i];
        const auto found = values.find(key);
        const std::string value = found == values.end() ? std::string() : found->second;
        const auto now = section != nullptr ? section->get(key) : std::nullopt;
        if (util::trim(now.value_or("")) == value || (value.empty() && !now)) continue;
        auto set = servers::set_value(text, name, key, value, keys.first(i));
        if (!set) return util::fail(set.error());
        text = std::move(*set);
    }
    return text;
}

server_conf::Connection connection_of(const servers::NewServer& s) {
    server_conf::Connection c;
    c.host = s.host;
    c.port = s.port;
    c.user = s.user;
    c.auth = s.auth;
    if ((s.auth == servers::Auth::key || s.auth == servers::Auth::agent) && !s.key_file.empty()) c.key_file = s.key_file;
    if (s.auth == servers::Auth::agent) c.agent_key = s.agent_key.value_or("");
    return c;
}

// ---- proxies (PROXIES.md 3.3) -----------------------------------------------------------------

// The proxy of server `name`'s `proxy` line in `env`'s grab.conf, read whether or not the rest of
// its section can be: kind none when it has none, the error ("[Box] proxy: ...") when grab can't
// read it.
std::expected<proxy::Proxy, std::string> line_proxy(const Env& env, std::string_view name) {
    auto doc = ini::parse(env.grab_text);
    if (!doc) return util::fail(doc.error());
    const auto* section = doc->find(name);
    if (section == nullptr) return proxy::Proxy{};
    const auto line = section->get("proxy");
    if (!line || util::trim(*line).empty()) return proxy::Proxy{};
    auto p = proxy::parse(util::trim(*line), name);
    if (!p) return util::failf("[{}] proxy: {}", name, p.error());
    return p;
}

constexpr std::string_view socks_copy = "rclone.socks_proxy";
constexpr std::string_view http_copy = "rclone.http_proxy";
constexpr std::array<std::string_view, 3> proxy_keys{passwords::proxy_password, socks_copy, http_copy};

using Values = std::map<std::string, passwords::Secret, std::less<>>;

// What the store keeps of server `name`'s proxy `p` (with its password; none: directly), bound to
// `login`, the server's: the proxy password, only with a user, bound to the proxy's own
// user@host:port; the copy for older grabs in rclone's form (decision 6), bound to the login, as
// the import kept one, so that 0.21-0.25 refuse the server and 0.20.1 goes through it.
Values proxy_entries(const proxy::Proxy& p, const passwords::Binding& login) {
    Values out;
    if (p.kind == proxy::Kind::none) return out;
    if (!p.user.empty() && !p.password.empty()) {
        out.emplace(passwords::proxy_password, passwords::Secret{.binding = guard::proxy_login(p), .value = p.password});
    }
    out.emplace(p.kind == proxy::Kind::socks5 ? socks_copy : http_copy,
                passwords::Secret{.binding = login, .value = proxy::rclone_text(p)});
    return out;
}

// Whether `store` holds exactly `entries` of server `name`'s proxy keys.
bool holds_entries(const passwords::Store& store, std::string_view name, const Values& entries) {
    return std::ranges::all_of(proxy_keys, [&](std::string_view key) {
        const auto* have = passwords::find(store, name, key);
        const auto want = entries.find(key);
        return want == entries.end() ? have == nullptr : have != nullptr && *have == want->second;
    });
}

// Server `name`'s proxy keys in `store` replaced by `entries`.
void set_entries(passwords::Store& store, const std::string& name, const Values& entries) {
    auto& values = store[name];
    for (const std::string_view key : proxy_keys) {
        if (const auto it = values.find(key); it != values.end()) values.erase(it);
    }
    for (const auto& [key, secret] : entries) values.insert_or_assign(key, secret);
    if (values.empty()) store.erase(name);
}

bool same_proxy(const proxy::Proxy& a, const proxy::Proxy& b) {
    return a.kind == b.kind && a.host == b.host && a.port == b.port && a.user == b.user;
}

// The proxy server `wanted.name` has after an edit to `wanted`, with the password its store entries
// then hold: the wanted one (none: directly), its password typed, else the one saved for that
// very proxy and user; unset, its `proxy` line (`line`), else the one proxy the store keeps for it
// in rclone's form, of any login (the edit binds it to the new one), which moves into the line
// (3.7). nullopt: the store's proxies stay as they are (it keeps none, or ones grab won't use,
// which go on refusing the server). A line that can't be read offers no saved password (Edit's
// prompt then says Enter means none), so none is taken from the store's copy either.
std::optional<proxy::Proxy> proxy_after(const passwords::Store& store, const servers::NewServer& wanted,
                                        const std::expected<proxy::Proxy, std::string>& line) {
    if (!line) {
        if (!wanted.proxy) return std::nullopt; // the save refuses this (update_server)
        if (wanted.proxy->kind == proxy::Kind::none) return proxy::Proxy{};
        proxy::Proxy p = *wanted.proxy;
        if (p.user.empty()) p.password.clear(); // sent only with a user
        return p;
    }
    server_conf::Connection now;
    now.proxy = *line;
    auto current = guard::route(store, wanted.name, now, true);
    if (wanted.proxy) {
        proxy::Proxy p = *wanted.proxy;
        if (p.kind == proxy::Kind::none) return proxy::Proxy{};
        if (p.password.empty() && current && same_proxy(current->proxy, p)) p.password = current->proxy.password;
        if (p.user.empty()) p.password.clear(); // sent only with a user
        return p;
    }
    if (!current || current->from == guard::ProxyFrom::none) return std::nullopt;
    return std::move(current->proxy);
}

// The `agent_key` line of [name] as written, "" for none: read whatever else of the section can't be.
std::string line_agent_key(const Env& env, std::string_view name) {
    const auto doc = ini::parse(env.grab_text);
    const auto* section = doc ? doc->find(name) : nullptr;
    const auto value = section != nullptr ? section->get("agent_key") : std::nullopt;
    return value ? std::string(util::trim(*value)) : std::string();
}

// ---- jump hosts (JUMPHOSTS.md 3.9) ------------------------------------------------------------------

// Server `name`'s `jump` line in `env`'s grab.conf, read whether or not the rest of its section can
// be: "" when it has none.
std::string line_jump(const Env& env, std::string_view name) {
    auto doc = ini::parse(env.grab_text);
    if (!doc) return {};
    const auto* section = doc->find(name);
    if (section == nullptr) return {};
    return std::string(util::trim(section->get("jump").value_or("")));
}

// The sections of `doc` whose `jump` line names server `name` (as section names match), in file
// order.
std::vector<std::string> going_through(const ini::Document& doc, std::string_view name) {
    std::vector<std::string> out;
    for (const auto& s : doc.sections) {
        if (s.name.empty() || s.name == "grab" || s.name == name) continue;
        const std::string jump(util::trim(s.get("jump").value_or("")));
        if (!jump.empty() && server_conf::same_ignoring_case(jump, name)) out.push_back(s.name);
    }
    return out;
}

std::vector<std::string> going_through(const Env& env, std::string_view name) {
    auto doc = ini::parse(env.grab_text);
    return doc ? going_through(*doc, name) : std::vector<std::string>{};
}

// The saved server called `name` as section names match: as written, else ignoring case (no two may
// differ only in case); nullptr when there's none.
const RemoteSettings* named_server(const GrabConfig& cfg, std::string_view name) {
    const auto as_written = std::ranges::find(cfg.remotes, name, &RemoteSettings::name);
    const auto found = as_written != cfg.remotes.end()
                           ? as_written
                           : std::ranges::find_if(cfg.remotes, [&](const RemoteSettings& r) {
                                 return server_conf::same_ignoring_case(r.name, name);
                             });
    return found != cfg.remotes.end() ? &*found : nullptr;
}

// "Box goes through Main, so Main connects directly or through a proxy": why server `name`, which
// `others` go through, can't go through a jump host itself (one hop).
std::string others_go_through_text(const std::vector<std::string>& others, std::string_view name) {
    return std::format("{} {} through {}, so {} connects directly or through a proxy", util::join(others, ", "),
                       others.size() == 1 ? "goes" : "go", name, name);
}

// The jump host `jump` (not blank) a save gives server `name`: its section's name as spelled (as
// section names match), or why it can't be (no such server; itself; one that goes through another,
// as grab takes one jump host; `name` being another server's jump host), the reason alone (a save
// says it as the field's: "jump: ...").
std::expected<std::string, std::string> saved_jump(const Env& env, std::string_view name, std::string_view jump) {
    // Itself first, as the load has it (engine::jump_context): a new server isn't saved yet.
    if (server_conf::same_ignoring_case(jump, name)) return util::fail("a server can't be its own jump host");
    const auto* found = named_server(env.cfg, jump);
    if (found == nullptr) return util::failf("there's no server called {}", jump);
    if (const auto others = going_through(env, name); !others.empty()) {
        return util::fail(others_go_through_text(others, name));
    }
    if (const std::string further = line_jump(env, found->name); !further.empty()) {
        return util::failf("{} goes through {} itself, and grab takes one jump host: choose {}, or connect {} directly",
                           found->name, further, further, found->name);
    }
    return found->name;
}

// The keys a new `jump_only` line follows, as max_connections' run keys.
constexpr std::array<std::string_view, 2> jump_only_after{"max_depth", "max_connections"};

// A jump host as its copy for older grabs names it: its name, its connection details (nullopt when
// they can't be read) and its bind; `whole_route`: its `proxy` is the whole of its route (a save's,
// which writes what it keeps in the store), else a proxy the store keeps for it counts too.
struct CopiedJump {
    std::string name;
    std::optional<server_conf::Connection> connection;
    std::optional<std::string> bind;
    bool whole_route = false;
};

// Jump host `name` as `env`'s grab.conf has it.
CopiedJump copied_jump(const Env& env, std::string_view name) {
    // Named as the load matches it (engine::jump_context): as written, else ignoring case.
    const auto as_written = std::ranges::find(env.cfg.remotes, name, &RemoteSettings::name);
    const auto found = as_written != env.cfg.remotes.end()
                           ? as_written
                           : std::ranges::find_if(env.cfg.remotes, [&](const RemoteSettings& r) {
                                 return server_conf::same_ignoring_case(r.name, name);
                             });
    CopiedJump out{.name = found != env.cfg.remotes.end() ? found->name : std::string(name),
                   .connection = std::nullopt,
                   .bind = std::nullopt,
                   .whole_route = false};
    if (auto c = connection_in(env.grab_text, out.name); c && *c) out.connection = std::move(**c);
    if (found != env.cfg.remotes.end()) out.bind = found->bind;
    return out;
}

// grab's copy of `jump` for server login `login` (guard::jump_copy), bound to that login: the form
// that goes through it when it connects directly from any address (no proxy in its line or, unless
// that is its whole route, kept for it in `store`, nullptr when that can't be read; no bind); else
// the one ssh.exe refuses. A jump host whose details can't be read is named alone, in the refused
// form.
passwords::Secret copy_of(const CopiedJump& jump, const passwords::Store* store, const passwords::Binding& login) {
    if (!jump.connection) {
        return {.binding = login, .value = guard::jump_copy({.user = "", .host = jump.name, .port = 22}, false, login)};
    }
    const auto& c = *jump.connection;
    bool direct = c.proxy.kind == proxy::Kind::none && !jump.bind && (jump.whole_route || store != nullptr);
    if (direct && !jump.whole_route) {
        auto route = guard::route(*store, jump.name, c);
        direct = route && route->proxy.kind == proxy::Kind::none;
        if (route) std::ranges::fill(route->proxy.password, '\0');
    }
    return {.binding = login, .value = guard::jump_copy({.user = c.user, .host = c.host, .port = c.port}, direct, login)};
}

// Whether server `name`'s copy of a jump host in `store` isn't `want` (nullopt: none). An
// rclone.ssh that isn't grab's own copy (the import kept it) stays as it is: it goes on refusing the
// server.
bool copy_differs(const passwords::Store& store, std::string_view name, const std::optional<passwords::Secret>& want) {
    const auto* have = passwords::find(store, name, guard::jump_copy_key);
    if (have != nullptr && !guard::own_jump_copy(have->value, std::nullopt)) return false;
    if (!want) return have != nullptr;
    return have == nullptr || !(*have == *want);
}

// Server `name`'s copy of a jump host in `store` made `want`, as copy_differs tells.
void set_copy(passwords::Store& store, const std::string& name, const std::optional<passwords::Secret>& want) {
    if (!copy_differs(store, name, want)) return;
    if (!want) {
        auto& values = store[name];
        values.erase(values.find(guard::jump_copy_key));
        if (values.empty()) store.erase(name);
        return;
    }
    store[name].insert_or_assign(std::string(guard::jump_copy_key), *want);
}

// The copies of `jump` for the servers going through it (`servers`, sections of `env`), as `jump` is
// after a change: each one's rewritten (written for one whose `jump` line was written by hand),
// bound to its login. Servers whose details can't be read are left alone.
std::map<std::string, passwords::Secret> dependent_copies(const Env& env, const passwords::Store* store,
                                                          const CopiedJump& jump, const std::vector<std::string>& servers) {
    std::map<std::string, passwords::Secret> out;
    for (const auto& name : servers) {
        const auto c = connection_in(env.grab_text, name);
        if (!c || !*c) continue;
        out.emplace(name, copy_of(jump, store, {.user = (*c)->user, .host = (*c)->host, .port = (*c)->port}));
    }
    return out;
}

// A Test, Trust or save of server `name` (JUMPHOSTS.md 3.3): a refused login of it as a jump host,
// or of its jump host, that the jump-host registry keeps is tried again by the next request.
void forget_refused_logins(const Env& env, std::string_view name) {
    const auto* s = find_server(env.cfg, name);
    if (s == nullptr) return;
    auto c = connection_in(env.grab_text, name);
    if (!c || !*c) return;
    const auto doc = ini::parse(env.grab_text);
    const auto ctx = engine::make_context(env.cfg, *s, std::move(**c), env.grab_conf, doc ? &*doc : nullptr);
    if (const auto target = engine::ssh_target(ctx)) {
        jump::forget_failure(*target);
        if (target->jump) jump::forget_failure(target->jump->target);
    }
}

// The keys of host:port are trusted (or found to be): what stopped for the changed one goes on. Its record
// goes, and what the jump-host registry keeps of a server there as a jump host, unless that is a login refused
// for another reason.
void key_settled(const Env& env, std::string_view host, int port) {
    key_check::forget_changed(host, port);
    const auto doc = ini::parse(env.grab_text);
    for (const auto& name : servers_at(env, host, port)) {
        const auto* s = find_server(env.cfg, name);
        auto c = connection_in(env.grab_text, name);
        if (s == nullptr || !c || !*c) continue;
        const auto ctx = engine::make_context(env.cfg, *s, std::move(**c), env.grab_conf, doc ? &*doc : nullptr);
        const auto target = engine::ssh_target(ctx);
        if (!target) continue;
        if (const auto kept = jump::kept_failure(*target); kept && ssh::about_host_key(kept->problem.kind)) {
            jump::forget_failure(*target);
        }
    }
}

} // namespace

std::expected<Env, std::string> load_env(const std::filesystem::path& grab_conf) {
    Env env;
    env.grab_conf = grab_conf;
    if (auto applied = rclone_import::apply(rclone_import::files_for(grab_conf)); !applied) {
        env.import_notes.push_back(applied.error());
    } else {
        for (const auto& server : applied->imported) env.imported.push_back(server.name);
        for (const auto& note : applied->notes) env.import_notes.push_back(std::format("[{}] {}", note.server, note.text));
        env.old_files = std::move(applied->old_files);
        env.old_files_recorded = applied->old_files_recorded;
    }
    if (auto exists = read_grab_conf(env); !exists) return util::fail(exists.error());
    env.known_hosts = grab_known_hosts_path();
    env.passwords = passwords::path_in(state_dir(grab_conf));
    return env;
}

// ---- lists ---------------------------------------------------------------------------------

bool is_default_server(const GrabConfig& cfg, std::string_view name) {
    // A server used only as a jump host is never the default (JUMPHOSTS.md decision 5), not even
    // the only one.
    if (const auto* r = find_server(cfg, name); r && r->jump_only) return false;
    if (cfg.default_remote) return *cfg.default_remote == name;
    return cfg.remotes.size() == 1 && cfg.remotes.front().name == name;
}

const RemoteSettings* find_server(const GrabConfig& cfg, std::string_view name) {
    for (const auto& r : cfg.remotes) {
        if (r.name == name) return &r;
    }
    return nullptr;
}

namespace {

// The default server once `name` is no longer it: the first other server that isn't jump-only,
// else none (blank).
std::string next_default(const GrabConfig& cfg, std::string_view name) {
    const auto it =
        std::ranges::find_if(cfg.remotes, [&](const RemoteSettings& r) { return r.name != name && !r.jump_only; });
    return it == cfg.remotes.end() ? std::string() : it->name;
}

// A time as grab.conf takes it: "30s", "1500ms", "off".
std::string time_text(std::chrono::milliseconds t) {
    if (t.count() == 0) return "off";
    return t.count() % 1000 == 0 ? std::format("{}s", t.count() / 1000) : std::format("{}ms", t.count());
}

// The guard's reasons, the proxy (without its password) and the search method of server `s` as
// make_context and ssh_target resolve them (a `store` that can't be read may hold a route; its
// proxy is then the line's).
struct Resolved {
    std::vector<guard::Reason> guard;
    std::string search;
    proxy::Proxy proxy;
    guard::ProxyFrom proxy_from = guard::ProxyFrom::none;
};
Resolved resolve(const RemoteSettings& s, const server_conf::Connection& conn, const RcloneRemote& remote,
                 const std::expected<passwords::Store, std::string>& store) {
    const passwords::Binding login{.user = conn.user, .host = conn.host, .port = conn.port};
    auto sources = guard::sources(s, conn, store ? guard::store_extras(*store, s.name, login)
                                                 : std::vector<std::pair<std::string, std::string>>{});
    auto found = guard::evaluate(sources);
    // Its copy of the extras (a proxy can hold a password), wiped as make_context does.
    for (auto& [key, value] : sources.extras) std::ranges::fill(value, '\0');
    Resolved out;
    out.proxy = conn.proxy;
    out.proxy_from = conn.proxy.kind == proxy::Kind::none ? guard::ProxyFrom::none : guard::ProxyFrom::line;
    if (!store) {
        guard::add_unreadable_store(found);
    } else if (auto route = guard::route(*store, s.name, conn); !route) {
        guard::add_route_problem(found, route.error());
    } else {
        out.proxy = std::move(route->proxy);
        out.proxy_from = route->from;
    }
    std::ranges::fill(out.proxy.password, '\0');
    out.proxy.password.clear();
    out.guard = guard::reasons(found);
    out.search = std::string(search_method(s, remote));
    return out;
}

// What grab's comment above a section says how it logs in, when the remote can't say it.
std::string_view login_said(const server_conf::Connection& conn) {
    return conn.auth == servers::Auth::stored_key ? "key in grab's store" : "";
}

// How a server logs in, for grab's log (log.hpp): the kind only, in the words `grab server list`
// uses, never whether a password is saved or anything of it.
std::string_view login_logged(servers::Auth auth) {
    switch (auth) {
    case servers::Auth::agent: return "ssh-agent";
    case servers::Auth::key: return "key file";
    case servers::Auth::stored_key: return "key in grab's store";
    case servers::Auth::password: return "password";
    }
    return "password";
}

} // namespace

std::vector<ServerInfo> list_servers(const Env& env) {
    std::vector<ServerInfo> out;
    // Read when asked (G209): pinned is what the file holds now.
    const std::string known = util::read_file_if_exists(env.known_hosts).value_or(std::nullopt).value_or("");
    const auto store = passwords::load(env.passwords); // only what is saved is said, never a value
    const auto doc = ini::parse(env.grab_text);
    for (const auto& s : env.cfg.remotes) {
        ServerInfo info;
        info.name = s.name;
        info.rclone_remote = s.rclone_remote;
        info.is_default = is_default_server(env.cfg, s.name);
        for (const auto& r : s.search_roots) info.search_roots.push_back(r.empty() ? "~" : r);
        info.max_depth = s.max_depth;
        info.max_connections = s.max_connections;
        info.jump_only = s.jump_only;
        if (doc) info.jump_for = going_through(*doc, s.name);
        std::vector<std::string> keys;
        if (s.bind) keys.push_back("bind " + *s.bind);
        if (s.connect_timeout) keys.push_back("connect_timeout " + time_text(*s.connect_timeout));
        if (s.io_timeout) keys.push_back("io_timeout " + time_text(*s.io_timeout));
        info.connection_keys = util::join(keys, ", ");
        info.bind = s.bind;
        info.connect_timeout = s.connect_timeout;
        info.io_timeout = s.io_timeout;
        // A section only its `jump` line keeps from being read (beside a proxy, itself, a zone): its
        // details, and the refusal said as every refusal is, not as a section grab can't read.
        auto [c, refused] = details_in(env.grab_text, s.name);
        if (!c) {
            info.error = c.error();
        } else if (!*c) {
            info.error = std::format("[{}] has no connection details (host, port, user, auth) in grab.conf: fill them in "
                                     "with Edit (grab server edit {})",
                                     s.name, s.name);
            // Why the import couldn't fill them in, when this load tried.
            const std::string tag = std::format("[{}] ", s.name);
            for (const auto& note : env.import_notes) {
                if (note.starts_with(tag + "not imported")) info.error += " (" + note.substr(tag.size()) + ")";
            }
        } else {
            const auto& conn = **c;
            const RcloneRemote remote = server_conf::to_remote(s.rclone_remote, conn, env.known_hosts);
            info.host = conn.host;
            info.user = conn.user;
            info.port = conn.port;
            info.auth = conn.auth;
            info.key_file = conn.key_file.value_or("");
            info.host_key_pinned = server_conf::pinned(known, conn.host, conn.port);
            info.host_key_changed = info.host_key_pinned && key_check::changed(conn.host, conn.port, known);
            info.default_connections = budget::default_budget(conn.host);
            const std::string_view key = conn.auth == servers::Auth::password ? passwords::password
                                         : conn.auth == servers::Auth::key    ? passwords::passphrase
                                         : conn.auth == servers::Auth::stored_key ? passwords::key_pem
                                                                                  : std::string_view{};
            const passwords::Binding login{.user = conn.user, .host = conn.host, .port = conn.port};
            if (!key.empty() && store) info.secret_saved = passwords::value_for(*store, s.name, key, login).has_value();
            if (!store) info.store_error = store.error();
            auto resolved = resolve(s, conn, remote, store);
            info.guard = std::move(resolved.guard);
            info.search = std::move(resolved.search);
            info.proxy = std::move(resolved.proxy);
            info.proxy_from = resolved.proxy_from;
            info.jump = conn.jump;
            if (!info.guard.empty()) {
                info.unusable = guard::text(s.name, info.guard);
            } else if (!refused.empty()) {
                info.unusable = std::move(refused);
            } else if (!conn.jump.empty() && doc) {
                // As every connection checks it (engine::make_context): a line grab can't follow.
                info.unusable = engine::make_context(env.cfg, s, conn, env.grab_conf, &*doc).jump_refused;
            }
            if (info.unusable.empty()) {
                if (auto reach = engine::connect_settings(s, {}, env.cfg.defaults); !reach) info.unusable = reach.error();
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

// ---- host keys -----------------------------------------------------------------------------

std::expected<HostKeys, ssh::Problem> scan_host_keys(const std::string& host, int port, const ssh::Watch& watch,
                                                     const ssh::Reach& reach) {
    // A Trust or a save of a server through a jump host tries a refused login of it again (3.3).
    if (reach.jump) jump::forget_failure(reach.jump->target);
    auto scanned = ssh::scan_host_keys(host, port, watch, reach);
    if (!scanned) {
        if (!watch.stop.stop_requested()) {
            std::vector<std::string> line{"host key not read"};
            for (auto& field : ssh::log_fields("", scanned.error())) line.push_back(std::move(field));
            log::write("server", line);
        }
        return std::unexpected(std::move(scanned.error()));
    }
    HostKeys keys;
    for (const auto& key : *scanned) {
        keys.lines.push_back(ssh::known_host_line(host, port, key));
        keys.fingerprints.push_back(servers::Fingerprint{.hash = key.fingerprint, .type = servers::key_label(key.type)});
    }
    return keys;
}

std::vector<std::string> servers_at(const Env& env, std::string_view host, int port) {
    std::vector<std::string> out;
    for (const auto& s : env.cfg.remotes) {
        const auto c = details_in(env.grab_text, s.name).connection;
        if (c && *c && (*c)->host == host && (*c)->port == port) out.push_back(s.name);
    }
    return out;
}

std::expected<ReadKeys, ssh::Problem> read_host_keys(const Env& env, const std::string& host, int port,
                                                     const ssh::Watch& watch, const ssh::Reach& reach) {
    auto scanned = server_ops::scan_host_keys(host, port, watch, reach);
    if (!scanned) return std::unexpected(std::move(scanned.error()));
    ReadKeys out{.keys = std::move(*scanned), .check = {}, .servers = servers_at(env, host, port)};
    // A known_hosts that can't be read pins nothing here, as for every login; the save then says why.
    const std::string known = util::read_file_if_exists(env.known_hosts).value_or(std::nullopt).value_or("");
    out.check = key_check::compare(host, port, known, out.keys.lines);
    out.keys.as = out.check.is;
    if (out.check.is == key_check::Case::same) {
        key_settled(env, host, port);
    } else if (out.check.is == key_check::Case::changed) {
        std::vector<std::string> line{"host key changed", proxy::address(host, port)};
        for (const auto& r : key_check::rows(out.check)) {
            if (!r.hash.empty()) line.push_back(std::format("{} {} {}", r.trusted ? "trusted" : "now", r.type, r.hash));
        }
        log::write("server", line);
        key_check::note_changed(host, port, out.check.shown);
    }
    return out;
}

namespace {

// What keeps server `name` off grab: for one with connection details, what list_servers says
// (resolve); for a section without them, its own settings and the environment; for a server
// grab.conf doesn't have yet, the environment alone (an inherited RCLONE_SFTP_* covers every
// server). A store that can't be read counts only beside details: what it keeps is bound to a login.
// For an Edit's fetch, what the save will leave (reach_for); `proxy_given`: the Edit gives the
// proxy, which replaces any the store keeps (reach_for_save).
std::vector<guard::Reason> guard_of(const Env& env, std::string_view name, Purpose purpose, bool proxy_given = false) {
    const auto* s = find_server(env.cfg, name);
    if (s != nullptr && purpose == Purpose::edit) {
        // The section's rclone.* lines as they are: set_connection keeps them, read or not.
        server_conf::Connection lines;
        if (auto doc = ini::parse(env.grab_text)) {
            if (const auto* section = doc->find(name)) {
                for (const auto& [key, value] : section->values) {
                    const auto v = util::trim(value);
                    if (key.starts_with(server_conf::rclone_prefix) && !v.empty()) {
                        lines.rclone.emplace_back(key.substr(server_conf::rclone_prefix.size()), v);
                    }
                }
            }
        }
        std::vector<std::pair<std::string, std::string>> extras;
        std::optional<guard::RouteProblem> problem;
        if (const auto store = passwords::load(env.passwords)) {
            if (const auto it = store->find(name); it != store->end()) {
                for (const auto& [key, saved] : it->second) {
                    if (!key.starts_with(passwords::rclone_prefix)) continue;
                    // grab's own copy of a jump host: the save rewrites or removes it, whatever
                    // login it is bound to (JUMPHOSTS.md 3.9).
                    if (key == guard::jump_copy_key && guard::own_jump_copy(saved.value, std::nullopt)) continue;
                    extras.emplace_back(key.substr(passwords::rclone_prefix.size()), saved.value);
                }
            }
            // The kept proxies of any login, unless the `proxy` line wins (one grab can't read
            // is reach_for's to refuse) or the Edit gives its own.
            lines.proxy = line_proxy(env, name).value_or(proxy::Proxy{});
            if (auto route = guard::route(*store, name, lines, true); !route && !proxy_given) {
                problem = std::move(route.error());
            }
        }
        auto sources = guard::sources(*s, lines, std::move(extras));
        auto found = guard::evaluate(sources);
        for (auto& [key, value] : sources.extras) std::ranges::fill(value, '\0');
        if (problem) guard::add_route_problem(found, *problem);
        return guard::reasons(found);
    }
    if (s != nullptr) {
        if (const auto c = connection_in(env.grab_text, name); c && *c) {
            const RcloneRemote remote = server_conf::to_remote(s->rclone_remote, **c, env.known_hosts);
            return resolve(*s, **c, remote, passwords::load(env.passwords)).guard;
        }
    }
    RemoteSettings settings;
    if (s != nullptr) settings = *s;
    return guard::reasons(guard::evaluate(guard::sources(settings, server_conf::Connection{}, {})));
}

} // namespace

namespace {

// A host-key fetch waits as a login does (ADD-SERVER.md 5.3): engine::connect_time to connect, then the
// io timeout for each answer.
void set_times(ssh::Reach& out, const engine::ConnectSettings& reach, bool proxied) {
    out.connect_timeout = engine::connect_time(reach, proxied);
    out.io_timeout = reach.io_timeout;
}

// The settings a host-key fetch of server `name` connects with: its section's (none yet: blank),
// with the form's own connection keys in their place when it gives them.
RemoteSettings fetch_settings(const Env& env, std::string_view name, const servers::NewServer* wanted) {
    RemoteSettings settings;
    settings.name = std::string(name);
    if (const auto* s = find_server(env.cfg, name)) settings = *s;
    if (wanted != nullptr && wanted->connect) {
        settings.bind = wanted->connect->bind;
        settings.connect_timeout = wanted->connect->connect_timeout;
        settings.io_timeout = wanted->connect->io_timeout;
    }
    return settings;
}

} // namespace

namespace {

// How a host-key fetch of server `name` reaches its jump host `jump` (JUMPHOSTS.md 3.4): the jump
// host's own Target as its connections take it (engine::ssh_target of its Context), once it is a
// server grab connects to (engine::jump_context) and its key is pinned ("trust Main first").
std::expected<ssh::JumpRef, std::string> fetch_jump(const Env& env, std::string_view name, std::string_view jump) {
    auto doc = ini::parse(env.grab_text);
    if (!doc) return util::fail(doc.error());
    bool saved = false; // grab's copy of a jump host is kept for it: one was chosen
    if (const auto store = passwords::load(env.passwords)) {
        const auto* copy = passwords::find(*store, name, guard::jump_copy_key);
        saved = copy != nullptr && guard::own_jump_copy(copy->value, std::nullopt);
    }
    auto via = engine::jump_context(env.cfg, *doc, name, jump, env.grab_conf, saved);
    if (!via) return util::fail(via.error());
    const engine::Context& host = **via;
    if (auto pinned = engine::check_jump_pinned(host, name); !pinned) return util::fail(pinned.error());
    auto target = engine::ssh_target(host);
    if (!target) {
        return util::failf("[{}] goes through {}, which grab doesn't connect to: {}", name, host.settings.name,
                           target.error());
    }
    return ssh::JumpRef(ssh::Jump{.name = local::shown(host.settings.name), .target = std::move(*target), .server = local::shown(name)});
}

// "[Box] bind: Box's connections leave this PC through Main: set bind on Main instead".
std::string jump_bind_text(std::string_view name, std::string_view jump) {
    return std::format("[{}] bind: {}'s connections leave this PC through {}: set bind on {} instead", name, name, jump,
                       jump);
}

// reach_for through the jump host `jump` (none: as the section's proxy says).
std::expected<ssh::Reach, std::string> reach_of(const Env& env, std::string_view name, Purpose purpose,
                                                std::string_view jump) {
    // Not even its host key is fetched (phase 9 step 6).
    if (const auto blocked = guard_of(env, name, purpose); !blocked.empty()) {
        return util::fail(guard::text(name, blocked));
    }
    const auto* s = find_server(env.cfg, name);
    auto reach = engine::connect_settings(fetch_settings(env, name, nullptr), {}, env.cfg.defaults);
    if (!reach) return util::fail(reach.error());
    ssh::Reach out;
    if (s == nullptr) {
        // A new server (Add): directly, or through the jump host its form gives.
        if (!jump.empty()) {
            auto via = fetch_jump(env, name, jump);
            if (!via) return util::fail(via.error());
            out.jump = std::move(*via);
        }
        set_times(out, *reach, false);
        return out;
    }

    // Its proxy as its connections take it (guard::route), or as an Edit leaves it; never around
    // a `proxy` line grab can't read.
    const auto line = line_proxy(env, name);
    if (!line) return util::fail(line.error());
    server_conf::Connection c;
    const auto details = connection_in(env.grab_text, name);
    const bool known = details && *details;
    if (known) c = **details;
    c.proxy = *line;
    if (const auto store = passwords::load(env.passwords)) {
        // Without details there is no login to match: a kept proxy of any login goes, rather than
        // none (the guard has refused what Trust won't use before this).
        auto route = guard::route(*store, name, c, purpose == Purpose::edit || !known);
        if (!route) return util::fail(guard::route_text(name, route.error()));
        out.proxy = std::move(route->proxy);
    } else if (purpose == Purpose::edit) {
        // An Edit sets a store that can't be read aside, and what it kept with it.
        out.proxy = *line;
    } else {
        // Trust is refused for a store that can't be read (the guard), also one that failed since
        // the guard read it: it may keep the server's proxy.
        guard::Settings unreadable;
        guard::add_unreadable_store(unreadable);
        return util::fail(guard::text(name, guard::reasons(unreadable)));
    }
    if (!jump.empty()) {
        // Through its jump host, which carries each handshake (JUMPHOSTS.md 3.4); never beside a
        // proxy or a bind of its own (3.8, 3.9).
        if (out.proxy.kind != proxy::Kind::none) return util::fail(server_conf::jump_and_proxy_text(name));
        if (reach->bind) return util::fail(jump_bind_text(name, jump));
        auto via = fetch_jump(env, name, jump);
        if (!via) return util::fail(via.error());
        out.jump = std::move(*via);
        set_times(out, *reach, false);
        return out;
    }
    if (reach->bind) {
        out.bind = *reach->bind;
        out.bind_from = reach->bind_from;
    }
    set_times(out, *reach, out.proxy.kind != proxy::Kind::none);
    return out;
}

} // namespace

std::expected<ssh::Reach, std::string> reach_for(const Env& env, std::string_view name, Purpose purpose) {
    auto out = reach_of(env, name, purpose, line_jump(env, name));
    // A saved server's messages name it with its login (Trust); a form's say the host typed.
    if (out && purpose == Purpose::trust && find_server(env.cfg, name) != nullptr) {
        out->server = std::string(name);
        if (const auto c = connection_in(env.grab_text, name); c && *c) out->user = (*c)->user;
    }
    return out;
}

std::expected<ssh::Reach, std::string> reach_for_save(const Env& env, const servers::NewServer& wanted) {
    // The jump host the save leaves (JUMPHOSTS.md 3.9): the one given, else the section's line.
    const std::string jump = wanted.jump ? *wanted.jump : line_jump(env, wanted.name);
    if (!jump.empty()) {
        if (wanted.proxy && wanted.proxy->kind != proxy::Kind::none) {
            return util::fail(server_conf::jump_and_proxy_text(wanted.name));
        }
        if (!wanted.proxy && !wanted.connect) return reach_of(env, wanted.name, Purpose::edit, jump);
        if (const auto blocked = guard_of(env, wanted.name, Purpose::edit, true); !blocked.empty()) {
            return util::fail(guard::text(wanted.name, blocked));
        }
        auto reach = engine::connect_settings(fetch_settings(env, wanted.name, &wanted), {}, env.cfg.defaults);
        if (!reach) return util::fail(reach.error());
        if (reach->bind) return util::fail(jump_bind_text(wanted.name, jump));
        if (!wanted.proxy && find_server(env.cfg, wanted.name) != nullptr) {
            // The proxy the save keeps (its line, or one grab's store keeps for it): never beside it.
            const auto line = line_proxy(env, wanted.name);
            if (!line) return util::fail(line.error());
            const auto store = passwords::load(env.passwords);
            auto kept = store ? proxy_after(*store, wanted, line) : std::optional<proxy::Proxy>(*line);
            const bool proxied = kept && kept->kind != proxy::Kind::none;
            if (kept) std::ranges::fill(kept->password, '\0');
            if (proxied) return util::fail(server_conf::jump_and_proxy_text(wanted.name));
        }
        auto via = fetch_jump(env, wanted.name, jump);
        if (!via) return util::fail(via.error());
        ssh::Reach out;
        out.jump = std::move(*via);
        set_times(out, *reach, false);
        return out;
    }
    if (!wanted.proxy && !wanted.connect) return reach_of(env, wanted.name, Purpose::edit, jump);
    if (!wanted.proxy) {
        // The section's route, with the form's bind and time.
        auto out = reach_of(env, wanted.name, Purpose::edit, jump);
        if (!out) return out;
        auto reach = engine::connect_settings(fetch_settings(env, wanted.name, &wanted), {}, env.cfg.defaults);
        if (!reach) return util::fail(reach.error());
        out->bind = reach->bind.value_or("");
        out->bind_from = reach->bind ? reach->bind_from : std::string("--bind");
        set_times(*out, *reach, out->proxy.kind != proxy::Kind::none);
        return out;
    }
    if (const auto blocked = guard_of(env, wanted.name, Purpose::edit, true); !blocked.empty()) {
        return util::fail(guard::text(wanted.name, blocked));
    }
    ssh::Reach out;
    out.proxy = *wanted.proxy;
    auto reach = engine::connect_settings(fetch_settings(env, wanted.name, &wanted), {}, env.cfg.defaults);
    if (!reach) return util::fail(reach.error());
    if (reach->bind) {
        out.bind = *reach->bind;
        out.bind_from = reach->bind_from;
    }
    if (find_server(env.cfg, wanted.name) != nullptr) {
        // The password as the save keeps it (proxy_after): typed, else the one saved for that
        // very proxy and user. A store that can't be read is set aside by the save, with it.
        if (const auto store = passwords::load(env.passwords)) {
            out.proxy = proxy_after(*store, wanted, line_proxy(env, wanted.name)).value_or(proxy::Proxy{});
        }
    }
    // A new server's name may still have what a removed one left in the store: Add never uses it.
    if (out.proxy.user.empty()) out.proxy.password.clear(); // sent only with a user
    set_times(out, *reach, out.proxy.kind != proxy::Kind::none);
    return out;
}

namespace {

// known_hosts changed by `edit` under the settings lock, written in one step when it changed. One
// that can't be read is never replaced: every other server's pins would go with it (review G89).
std::expected<void, std::string> edit_known_hosts(const std::filesystem::path& known_hosts,
                                                  const std::function<std::string(std::string_view)>& edit) {
    auto lock = lock_settings();
    if (!lock) return util::fail(lock.error());
    auto existing = util::read_file_if_exists(known_hosts);
    if (!existing) return util::fail(existing.error());
    const std::string before = existing->value_or("");
    std::string after = edit(before);
    if (after == before && (existing->has_value() || after.empty())) return {}; // nothing to write
    return util::write_file_atomic(known_hosts, after);
}

} // namespace

namespace {

// Whether `lines` are keys read from host:port, so that nothing else is ever pinned for it.
std::expected<void, std::string> check_key_lines(std::string_view host, int port, const std::vector<std::string>& lines) {
    if (lines.empty()) return util::failf("no host keys of {} to pin", proxy::address(host, port));
    for (const auto& line : lines) {
        const auto t = util::trim(line);
        const auto names = util::split(t.substr(0, t.find_first_of(" \t")), ',');
        if (std::ranges::none_of(names, [&](const std::string& n) { return servers::names_host(n, host, port); })) {
            return util::failf("the host keys to pin aren't {}'s; read them again", proxy::address(host, port));
        }
    }
    return {};
}

// `keys`, read from host:port and answered as `keys.as` says, into grab's known_hosts: in place of the ones
// pinned there, whole, in one write. Under the settings lock, so the pins are looked at once more: the ones
// trusted already stay as they are, to the byte, unless a login wouldn't take them so written
// (key_check::mended); and another key than one that is pinned is never taken by an answer that wasn't told so
// (another grab may have trusted or forgotten one there since). Whether known_hosts was written.
std::expected<bool, std::string> take_keys(const Env& env, std::string_view host, int port, const HostKeys& keys) {
    using key_check::Case;
    if (auto ok = check_key_lines(host, port, keys.lines); !ok) return util::fail(ok.error());
    const auto existing = util::read_file_if_exists(env.known_hosts);
    if (!existing) return util::fail(existing.error());
    const std::string known = existing->value_or("");
    const auto check = key_check::compare(host, port, known, keys.lines);
    const Case now = check.is;
    const auto pin = [&](const std::vector<std::string>& lines) {
        return pin_host_keys(env.known_hosts, host, port, lines).transform([] { return true; });
    };
    if (now == Case::same) {
        const auto lines = key_check::mended(host, port, known, check);
        return lines.empty() ? std::expected<bool, std::string>(false) : pin(lines);
    }
    if ((now == Case::changed && keys.as != Case::changed) || (now == Case::fresh && keys.as == Case::same)) {
        return util::failf("the host key trusted for {} was changed by another grab meanwhile: try again", proxy::address(host, port));
    }
    return pin(keys.lines);
}

} // namespace

std::expected<void, std::string> pin_host_keys(const std::filesystem::path& known_hosts, std::string_view host,
                                               int port, const std::vector<std::string>& lines) {
    if (auto ok = check_key_lines(host, port, lines); !ok) return ok;
    return edit_known_hosts(known_hosts, [&](std::string_view text) {
        return servers::merge_known_hosts(servers::forget_host(text, host, port), lines);
    });
}

std::expected<void, std::string> forget_host_keys(const std::filesystem::path& known_hosts, std::string_view host,
                                                  int port) {
    return edit_known_hosts(known_hosts, [&](std::string_view text) { return servers::forget_host(text, host, port); });
}

std::optional<std::string> name_taken(const Env& env, const std::string& name) {
    return server_conf::check_new_name(name, section_names(env));
}

namespace {

// A proxy's host, port and user each checked on its own, so that the window says a problem beside
// its field ("proxy" the host, "proxyPort", "proxyUser"), then the grab.conf line's checks on the
// whole (server_conf::check_proxy). What the host field holds is never quoted: a whole proxy
// pasted there may hold a password.
std::optional<Problem> check_proxy_fields(const proxy::Proxy& p, std::string_view server) {
    const auto problem = [](std::string field, std::string why) {
        return Problem{.field = std::move(field), .why = std::move(why)};
    };
    if (p.host.contains("://") || p.host.contains('@')) {
        return problem("proxy", "give the proxy's host alone: its kind, port and user name have their own fields");
    }
    if (util::trim(p.host).empty()) return problem("proxy", "enter the proxy's host: a name or an IP address");
    // host:port typed together (an IPv6 address has two ':' at least).
    if (std::ranges::count(p.host, ':') == 1) return problem("proxy", "give the proxy's port in its own field");
    if (p.port == 0) return problem("proxyPort", "give the proxy's port (Tor 9050, ssh -D often 1080, Squid 3128)");
    if (server_conf::check_port(p.port)) return problem("proxyPort", "the proxy's port must be from 1 to 65535");
    proxy::Proxy bare = p;
    bare.user.clear();
    bare.password.clear();
    if (auto why = server_conf::check_proxy(bare, server)) return problem("proxy", std::move(*why));
    // rclone's "user:password" form: the password would land in grab.conf and in messages, and the
    // copy for older grabs splits at the ':' (an HTTP user is refused it by check_proxy, for Basic).
    if (p.kind == proxy::Kind::socks5 && p.user.contains(':')) {
        return problem("proxyUser", "a proxy user name can't hold ':' here: its password has a field of its own "
                                    "(the copy for older grabs can't hold it either)");
    }
    bare.user = p.user;
    if (auto why = server_conf::check_proxy(bare, server)) return problem("proxyUser", std::move(*why));
    return std::nullopt;
}

} // namespace

std::string form_name(std::string_view sent, bool saved) { return std::string(saved ? util::trim(sent) : util::trim_typed(sent)); }

std::optional<Problem> check_server(const servers::NewServer& s, std::string_view saved_user) {
    const auto hint = [](std::string_view typed) {
        return local::hidden_character(typed).empty() ? std::string() : std::string(ssh::retype_hint);
    };
    if (auto why = server_conf::check_host(s.host)) return Problem{.field = "host", .why = std::move(*why), .hint = hint(s.host)};
    if (auto why = server_conf::check_port(s.port)) return Problem{.field = "port", .why = std::move(*why)};
    if (auto why = server_conf::check_typed_user(s.user, saved_user)) {
        return Problem{.field = "user", .why = std::move(*why), .hint = hint(s.user)};
    }
    if (s.auth == servers::Auth::key || (s.auth == servers::Auth::agent && !s.key_file.empty())) {
        std::error_code ec;
        const bool there = std::filesystem::is_regular_file(util::path_from_utf8(s.key_file), ec);
        if (auto why = server_conf::check_key_file(s.key_file, there)) return Problem{.field = "keyFile", .why = std::move(*why)};
    }
    if (s.auth == servers::Auth::agent && s.agent_key && !s.agent_key->empty()) {
        if (auto why = server_conf::check_agent_key(*s.agent_key)) return Problem{.field = "agentKey", .why = std::move(*why)};
    }
    if (s.proxy && s.proxy->kind != proxy::Kind::none) {
        const proxy::Proxy& p = *s.proxy;
        if (auto problem = check_proxy_fields(p, s.name)) return problem;
        if (s.host.contains('%')) {
            return Problem{.field = "host", .why = "an address with a zone can't go through a proxy"};
        }
        if (p.kind == proxy::Kind::socks5 && p.password.size() > 255) {
            return Problem{.field = "proxySecret",
                           .why = "the proxy's password is longer than SOCKS5 allows (255 bytes)"};
        }
    }
    // A jump host (JUMPHOSTS.md 3.9), as far as the form tells: whether it is a saved server grab
    // can go through is the save's to check (saved_jump), its trust the fetch's.
    if (s.jump && !s.jump->empty()) {
        const std::string& j = *s.jump;
        if (auto why = server_conf::check_value(j)) return Problem{.field = "jump", .why = std::move(*why)};
        if (server_conf::same_ignoring_case(j, s.name)) {
            return Problem{.field = "jump", .why = "a server can't be its own jump host"};
        }
        if (s.proxy && s.proxy->kind != proxy::Kind::none) {
            return Problem{.field = "jump",
                           .why = "choose a proxy or a jump host, not both (a jump host's own proxy carries the first step)"};
        }
        if (s.host.contains('%')) {
            return Problem{.field = "host", .why = "an address with a zone can't be reached through a jump host"};
        }
        if (s.connect && s.connect->bind) {
            return Problem{.field = "bind",
                           .why = std::format("{}'s connections leave this PC through {}: set bind on {} instead", s.name,
                                              j, j)};
        }
    }
    for (const auto& root : s.search_roots) {
        if (auto why = server_conf::check_search_root(root)) return Problem{.field = "roots", .why = std::move(*why)};
    }
    if (s.connect) {
        // As grab.conf's load takes them (parse_grab_config), so a save never makes it unreadable.
        if (const auto& bind = s.connect->bind) {
            if (auto why = server_conf::check_bind(*bind)) return Problem{.field = "bind", .why = std::move(*why)};
        }
        if (const auto t = s.connect->connect_timeout; t && (t->count() < 0 || *t > max_io_timeout)) {
            return Problem{.field = "connectTimeout", .why = "a whole number of seconds from 0 (no limit) to 86400 (24 hours)"};
        }
        if (const auto t = s.connect->io_timeout; t && (*t < min_io_timeout || *t > max_io_timeout)) {
            return Problem{.field = "ioTimeout", .why = "a whole number of seconds from 1 to 86400 (24 hours)"};
        }
    }
    return std::nullopt;
}

std::optional<ssh::Problem> check_key(const Env& env, const servers::NewServer& s, const std::string& typed) {
    if (s.auth != servers::Auth::key) return std::nullopt;
    std::string passphrase = typed;
    if (find_server(env.cfg, s.name) != nullptr) {
        const auto now = details_in(env.grab_text, s.name).connection;
        const auto store = passwords::load(env.passwords);
        if (now && *now && store) {
            // What update_server keeps of the store: the passphrase, not from one key file to another; and
            // a password beside the key (an imported server's), for the same login, which logs in where the
            // key can't: a key this Edit leaves alone doesn't stop it.
            const auto& was = **now;
            const bool key_before = was.auth == servers::Auth::key;
            const passwords::Binding login{.user = was.user, .host = was.host, .port = was.port};
            const bool same_login = login == passwords::Binding{.user = s.user, .host = s.host, .port = s.port};
            const bool same_key = key_before && was.key_file == s.key_file && typed.empty();
            if (same_key && same_login && passwords::value_for(*store, s.name, passwords::password, login)) return std::nullopt;
            if (passphrase.empty() && (!key_before || was.key_file == s.key_file)) {
                passphrase = passwords::value_for(*store, s.name, passwords::passphrase, login).value_or("");
            }
        }
    }
    const auto file = util::path_from_utf8(s.key_file);
    const auto look = key_file::look(file, passphrase);
    std::ranges::fill(passphrase, '\0');
    if (look.state == key_file::State::opens) return std::nullopt;
    // The words of a server that isn't saved: the form, or the next question, is where it is put right.
    auto why = ssh::key_problem(ssh::About{.server = {}, .user = s.user, .host = s.host, .port = s.port}, file, look);
    std::vector<std::string> line{"key not usable", s.name};
    for (auto& field : ssh::log_fields("", why)) line.push_back(std::move(field));
    log::write("server", line);
    return why;
}

namespace {

// The form's connection keys (`keys`) into [name] of `text`, after `max_connections` and the keys
// before them; one unset removes its line. A time grab.conf holds in another form ("1m30s") that
// means the same is left as written (`current`: the section's settings, if any).
std::expected<std::string, std::string> set_connect_keys(std::string text, std::string_view name,
                                                         const servers::NewServer::ConnectKeys& keys,
                                                         const RemoteSettings* current) {
    static constexpr std::array<std::string_view, 7> order{"max_depth", "max_connections", "skip_hidden", "find",
                                                          "search_roots", "bind", "connect_timeout"};
    auto set = [&](std::string_view key, const std::optional<std::string>& value, std::size_t after) {
        if (!value) {
            text = servers::remove_value(text, name, key);
            return std::expected<void, std::string>{};
        }
        auto next = servers::set_value(text, name, key, *value, std::span(order).first(after));
        if (!next) return std::expected<void, std::string>(std::unexpect, next.error());
        text = std::move(*next);
        return std::expected<void, std::string>{};
    };
    auto time = [&](const std::optional<std::chrono::milliseconds>& wanted,
                    const std::optional<std::chrono::milliseconds>& now) -> std::optional<std::optional<std::string>> {
        if (wanted && now && *wanted == *now) return std::nullopt; // as it is
        return wanted ? std::optional(time_text(*wanted)) : std::optional<std::string>();
    };
    const bool same_bind = current != nullptr && current->bind == keys.bind;
    if (!same_bind) {
        if (auto r = set("bind", keys.bind, 5); !r) return util::fail(r.error());
    }
    if (const auto v = time(keys.connect_timeout, current ? current->connect_timeout : std::nullopt)) {
        if (auto r = set("connect_timeout", *v, 6); !r) return util::fail(r.error());
    }
    if (const auto v = time(keys.io_timeout, current ? current->io_timeout : std::nullopt)) {
        if (auto r = set("io_timeout", *v, 7); !r) return util::fail(r.error());
    }
    return text;
}

} // namespace

// ---- changes -------------------------------------------------------------------------------

std::expected<std::string, std::string> add_server(const Env& loaded, const servers::NewServer& s,
                                                   const std::optional<std::string>& secret, const HostKeys& keys) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    // The name once more, now that no other change can come in between.
    if (auto why = name_taken(env, s.name)) return util::fail(*why);
    if (auto problem = check_server(s)) return util::failf("{}: {}", problem->field, problem->why);
    if (s.auth == servers::Auth::stored_key) return util::fail("a key kept in grab's store can only be imported");
    if (s.auth == servers::Auth::password && (!secret || secret->empty())) return util::fail("enter the password");
    server_conf::Connection c = connection_of(s);
    if (s.proxy) {
        c.proxy = *s.proxy;
        c.proxy.password.clear(); // the store's, never grab.conf's
    }
    // Its jump host, as that server's section spells it (JUMPHOSTS.md 3.9).
    if (s.jump && !s.jump->empty()) {
        auto jump = saved_jump(env, s.name, *s.jump);
        if (!jump) return util::fail("jump: " + jump.error());
        c.jump = std::move(*jump);
    }
    if (auto bad = server_conf::check(s.name, c); !bad.empty()) return util::fail(bad.front());

    // (Before the rest: chunk 5 turns this order around, ADD-SERVER.md 5.5.)
    if (auto pinned = take_keys(env, s.host, s.port, keys); !pinned) return util::fail(pinned.error());
    // Its secret, in place of anything a server of that name left in the store.
    auto loaded_store = load_store(env, s.name);
    if (!loaded_store) return util::fail(loaded_store.error());
    const std::string note = std::move(loaded_store->note);
    const passwords::Store before = std::move(loaded_store->store);
    passwords::Store store = before;
    store.erase(s.name);
    const passwords::Binding login{.user = c.user, .host = c.host, .port = c.port};
    if (secret && !secret->empty() && (s.auth == servers::Auth::password || s.auth == servers::Auth::key)) {
        const auto key = s.auth == servers::Auth::password ? passwords::password : passwords::passphrase;
        store[s.name][std::string(key)] = passwords::Secret{.binding = login, .value = *secret};
    }
    // Its proxy's password and the copy for older grabs.
    if (s.proxy) {
        proxy::Proxy p = *s.proxy;
        if (p.user.empty()) p.password.clear(); // sent only with a user
        set_entries(store, s.name, proxy_entries(p, login));
    }
    // grab's copy of its jump host for older grabs; and the copies of servers left going through a
    // jump host of this name that was removed, which this one is now.
    if (!c.jump.empty()) set_copy(store, s.name, copy_of(copied_jump(env, c.jump), &before, login));
    // (Its store entry starts afresh: its `proxy` line is the whole of its route.)
    const CopiedJump self{
        .name = s.name, .connection = c, .bind = s.connect ? s.connect->bind : std::nullopt, .whole_route = true};
    for (const auto& [name, copy] : dependent_copies(env, &before, self, going_through(env, s.name))) {
        set_copy(store, name, copy);
    }
    if (store != before) {
        if (auto saved = passwords::save(env.passwords, store); !saved) return util::fail(saved.error());
    }
    // From here a failure puts the store back, so that the name can be added once more (G218).
    auto undo = [&](std::string why) {
        if (store != before) {
            if (auto back = passwords::save(env.passwords, before); !back) {
                why += std::format("; its saved password could not be removed again: {}", back.error());
            }
        }
        if (!note.empty()) why += "; " + note;
        return util::fail(std::move(why));
    };

    const RcloneRemote remote = server_conf::to_remote(s.name, c, env.known_hosts);
    std::string text = servers::append_section(env.grab_text,
                                               remote_section(remote, s.search_roots, s.max_depth, server_conf::lines(c)));
    std::expected<std::string, std::string> set = text;
    if (s.max_connections) set = servers::set_value(text, s.name, "max_connections", std::to_string(*s.max_connections));
    if (set && s.jump_only == true) set = servers::set_value(*set, s.name, "jump_only", "true", jump_only_after);
    if (set && s.connect) set = set_connect_keys(*set, s.name, *s.connect, nullptr);
    // A jump-only server is never the default: nothing is searched there (JUMPHOSTS.md decision 5).
    if (set && s.jump_only != true && (!env.cfg.default_remote || env.cfg.remotes.empty())) {
        set = servers::set_value(*set, "grab", "default_remote", s.name);
    }
    if (!set) return undo(set.error());
    if (auto written = write_grab_conf(env, *set); !written) return undo(written.error());
    log::write("server", {"added", local::shown(s.name), std::format("{}@{}", local::shown(c.user), proxy::address(c.host, c.port)), login_logged(c.auth)});
    // A new server starts with no pins, save-to rules or Save-to folder, whatever was left under
    // its name.
    std::vector<std::string> notes;
    if (!note.empty()) notes.push_back(note);
    if (auto why = forget_pins(env, s.name, true); !why.empty()) notes.push_back(std::move(why));
    if (auto why = change_saveto(env, true, [&](saveto::Rules& r) { return saveto::forget_server(r, s.name); }); !why.empty()) {
        notes.push_back(std::move(why));
    }
    if (auto why = forget_save_to(env, s.name); !why.empty()) notes.push_back(std::move(why));
    // A refused login kept for it as a jump host, or for its jump host, goes with the save.
    if (Env after = env; read_grab_conf(after)) {
        forget_refused_logins(after, s.name);
        key_settled(after, s.host, s.port);
    }
    return util::join(notes, "; ");
}

servers::NewServer edit_defaults(const ServerInfo& current) {
    servers::NewServer s;
    s.name = current.name;
    if (current.error.empty()) {
        s.host = current.host;
        s.port = current.port;
        s.user = current.user;
        s.auth = current.auth;
        s.key_file = current.key_file;
    }
    for (const auto& root : current.search_roots) s.search_roots.push_back(normalize_root(root));
    s.max_depth = current.max_depth;
    s.max_connections = current.max_connections;
    return s;
}

ProxyOffer edit_proxy(const Env& env, std::string_view name) {
    return edit_proxy(env, name, passwords::load(env.passwords));
}

ProxyOffer edit_proxy(const Env& env, std::string_view name, const std::expected<passwords::Store, std::string>& store) {
    const auto line = line_proxy(env, name);
    if (!line) {
        return ProxyOffer{.proxy = std::nullopt, .from = guard::ProxyFrom::none, .password_saved = false,
                          .why = line.error()};
    }
    const auto from_line = line->kind == proxy::Kind::none ? guard::ProxyFrom::none : guard::ProxyFrom::line;
    if (!store) return ProxyOffer{.proxy = *line, .from = from_line, .password_saved = false, .why = {}};
    // As proxy_after finds it for a save that leaves the proxy unset.
    server_conf::Connection now;
    now.proxy = *line;
    auto route = guard::route(*store, name, now, true);
    if (!route) {
        return ProxyOffer{.proxy = std::nullopt, .from = guard::ProxyFrom::none, .password_saved = false,
                          .why = guard::route_text(name, route.error())};
    }
    ProxyOffer out{
        .proxy = route->proxy, .from = route->from, .password_saved = !route->proxy.password.empty(), .why = {}};
    std::ranges::fill(route->proxy.password, '\0');
    std::ranges::fill(out.proxy->password, '\0');
    out.proxy->password.clear();
    return out;
}

JumpOffer edit_jump(const Env& env, std::string_view name) {
    return edit_jump(env, name, passwords::load(env.passwords));
}

JumpOffer edit_jump(const Env& env, std::string_view name, const std::expected<passwords::Store, std::string>& store) {
    JumpOffer out;
    const auto* self = find_server(env.cfg, name);
    const auto doc = ini::parse(env.grab_text);
    const auto jump_of = [&](std::string_view server) {
        const auto* section = doc ? doc->find(server) : nullptr;
        return section != nullptr ? std::string(util::trim(section->get("jump").value_or(""))) : std::string();
    };
    // Its line, in the jump host's own spelling when it names a saved server.
    out.jump = jump_of(name);
    if (const auto* j = named_server(env.cfg, out.jump); j != nullptr && !out.jump.empty()) out.jump = j->name;
    out.jump_only = self != nullptr && self->jump_only;
    // No line, but a jump host was chosen for it (grab's own copy kept, as fetch_jump finds it).
    if (out.jump.empty()) {
        if (store) {
            const auto* copy = passwords::find(*store, name, guard::jump_copy_key);
            if (copy != nullptr && guard::own_jump_copy(copy->value, std::nullopt)) {
                out.lost = std::format("[{}] has a jump host kept in grab's store but no jump line in grab.conf: choose "
                                       "its jump host (4), or Directly (1)",
                                       name);
            }
        }
    }
    const auto others = doc ? going_through(*doc, name) : std::vector<std::string>{};
    out.asks_jump_only = self != nullptr && (!others.empty() || out.jump_only);
    // The servers it could go through: not itself, nor one that goes through another (one hop).
    for (const auto& r : env.cfg.remotes) {
        if (!server_conf::same_ignoring_case(r.name, name) && jump_of(r.name).empty()) out.servers.push_back(r.name);
    }
    if (!others.empty()) {
        out.why_not = others_go_through_text(others, name);
    } else if (out.servers.empty()) {
        out.why_not = "there's no saved server to go through yet (one that connects directly or through a proxy): add "
                      "the jump host first with grab server add";
    } else if (self != nullptr && self->bind) {
        // The first hop leaves this PC from the jump host (3.9): a bind is the jump host's.
        out.why_not = std::format("{} has a bind line, and through a jump host its connections leave this PC through "
                                  "the jump host: set bind on the jump host instead (take it out of [{}] with grab "
                                  "config)",
                                  name, name);
    }
    return out;
}

std::expected<std::string, std::string> check_jump(const Env& env, std::string_view name, std::string_view jump) {
    if (auto why = server_conf::check_value(jump)) return util::fail(*why);
    auto named = saved_jump(env, name, jump);
    if (!named) return named;
    // As the host-key fetch through it finds it (3.4): one grab connects to, its key trusted.
    if (auto via = fetch_jump(env, name, *named); !via) return util::fail(via.error());
    return named;
}

std::optional<Problem> check_jump_field(const Env& env, std::string_view name, std::string_view jump) {
    if (util::trim(jump).empty()) return Problem{.field = "jump", .why = "choose the server to go through"};
    auto checked = check_jump(env, name, jump);
    if (checked) return std::nullopt;
    std::string why = std::move(checked.error());
    // Its host key not trusted yet (3.4): what to do there, in the window's words.
    if (const auto* j = named_server(env.cfg, jump); j != nullptr && why == jump::untrusted_text(j->name, name)) {
        why = std::format("{}'s host key isn't trusted yet: Trust {} first (Trust… on {}'s card)", j->name, j->name, j->name);
    }
    return Problem{.field = "jump", .why = std::move(why)};
}

bool edit_needs_host_key(const ServerInfo& current, const servers::NewServer& wanted) {
    return !current.error.empty() || !current.host_key_pinned || current.host != wanted.host ||
           current.port != wanted.port;
}

bool edit_needs_password(const ServerInfo& current, const servers::NewServer& wanted) {
    if (wanted.auth != servers::Auth::password) return false;
    // As the store's binding compares them: exactly.
    return !current.error.empty() || current.auth != servers::Auth::password || !current.secret_saved.value_or(false) ||
           current.host != wanted.host || current.port != wanted.port || current.user != wanted.user;
}

std::expected<std::string, std::string> update_server(const Env& loaded, const servers::NewServer& wanted,
                                                      const std::optional<std::string>& secret,
                                                      const std::optional<HostKeys>& keys) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    const auto* settings = find_server(env.cfg, wanted.name);
    if (settings == nullptr) return util::failf("no server called {} in grab.conf", wanted.name);
    // Details that can't be read are replaced, as if there were none; those only the `jump` line
    // keeps from being read are what the save compares with (the password, key and agent key kept).
    const auto read = details_in(env.grab_text, wanted.name).connection;
    const std::optional<server_conf::Connection> current = read ? *read : std::nullopt;
    if (auto problem = check_server(wanted, current ? std::string_view(current->user) : std::string_view())) {
        return util::failf("{}: {}", problem->field, problem->why);
    }
    const bool typed = secret && !secret->empty();
    // The `proxy` line, read whatever else of the section can't be: one grab can't read stops the
    // save unless it sets another, rather than blank it (the server would connect directly).
    const auto line = line_proxy(env, wanted.name);
    if (!line && !wanted.proxy) {
        return util::failf("{}; correct the proxy line in [{}] (grab config) first", line.error(), wanted.name);
    }
    const auto readable = passwords::load(env.passwords);
    // The proxy the save leaves, with the password the store then keeps for it (an unreadable
    // store is set aside below: nothing of it is kept).
    const auto proxy_next = proxy_after(readable ? *readable : passwords::Store{}, wanted, line);

    server_conf::Connection next = current.value_or(server_conf::Connection{});
    next.host = wanted.host;
    next.port = wanted.port;
    next.user = wanted.user;
    next.auth = wanted.auth;
    next.proxy = proxy_next.value_or(proxy::Proxy{});
    next.proxy.password.clear(); // the store's, never grab.conf's
    if (wanted.auth == servers::Auth::stored_key && (!current || current->auth != servers::Auth::stored_key)) {
        return util::fail("a key kept in grab's store can only be imported: choose another way to log in");
    }
    // The key file of `key`; beside `agent` (which agent key) the one given, else the one it had.
    const bool agent_kept = wanted.auth == servers::Auth::agent && wanted.key_file.empty() && current &&
                            current->auth == servers::Auth::agent;
    if (!agent_kept) next.key_file = connection_of(wanted).key_file;
    // Only this key of the agent's stays through a save that doesn't say, as long as the agent logs in; a
    // line grab can't read stops the save, rather than let the agent offer every key it holds.
    next.agent_key = connection_of(wanted).agent_key;
    if (wanted.auth == servers::Auth::agent && !wanted.agent_key) {
        next.agent_key = line_agent_key(env, wanted.name);
        if (auto bad = next.agent_key.empty() ? std::nullopt : server_conf::check_agent_key(next.agent_key)) {
            return util::failf("[{}] agent_key: {}; correct the line (grab config) first", wanted.name, *bad);
        }
    }
    const bool moved = !current || current->host != next.host || current->port != next.port || current->user != next.user;
    const bool method = !current || current->auth != next.auth;
    // Another key file: the old one's passphrase goes unless a new one is typed (it was the old
    // key's; 0.20's rclone refused an unencrypted key given one).
    const bool key_changed = current && current->auth == servers::Auth::key && next.auth == servers::Auth::key &&
                             current->key_file != next.key_file;
    if (moved) {
        // What the old server answered (ssh::learn_commands): the next Test asks the new one.
        next.shell_type.reset();
        next.md5sum_command.reset();
        next.sha1sum_command.reset();
    }
    if (wanted.auth == servers::Auth::password && !typed && (moved || method)) {
        return util::fail("enter the password again: it is only kept for the same user, host and port");
    }
    // Its jump host (JUMPHOSTS.md 3.9): the one given, as that server's section spells it, else the
    // `jump` line as written, read whatever else of the section can't be (never dropped by a save).
    next.jump = line_jump(env, wanted.name);
    if (wanted.jump) {
        next.jump.clear();
        if (!wanted.jump->empty()) {
            auto jump = saved_jump(env, wanted.name, *wanted.jump);
            if (!jump) return util::fail("jump: " + jump.error());
            next.jump = std::move(*jump);
        }
    } else if (const auto it = std::ranges::find_if(
                   env.cfg.remotes, [&](const RemoteSettings& r) { return server_conf::same_ignoring_case(r.name, next.jump); });
               !next.jump.empty() && it != env.cfg.remotes.end()) {
        next.jump = it->name; // a line kept as written by hand: saved in the jump host's own spelling
    }
    if (auto bad = server_conf::check(wanted.name, next); !bad.empty()) return util::fail(bad.front());

    if (keys) {
        if (auto pinned = take_keys(env, wanted.host, wanted.port, *keys); !pinned) return util::fail(pinned.error());
    }

    // The store, only when the login method, the secret or the login changes (G85), or when it
    // can't be read: grab then connects to no server, and saving one with Edit, changed or not, is
    // the way out the messages give (load_store sets the file aside). A store that still can't be
    // read stops only an Edit that needs it.
    std::optional<passwords::Store> before;
    passwords::Store store;
    std::string store_note;
    const passwords::Binding login{.user = next.user, .host = next.host, .port = next.port};
    // The proxy's password and the copy for older grabs, kept in step with the line.
    const Values entries = proxy_next ? proxy_entries(*proxy_next, login) : Values{};
    const bool proxy_changes = proxy_next && !(readable && holds_entries(*readable, wanted.name, entries));
    // grab's copy of its jump host, and those of the servers going through it, which follow its
    // login, proxy and bind (JUMPHOSTS.md 3.9), kept in step with the lines.
    const passwords::Store* known = readable ? &*readable : nullptr;
    const std::optional<passwords::Secret> own_copy =
        next.jump.empty() ? std::nullopt : std::optional(copy_of(copied_jump(env, next.jump), known, login));
    // As the save leaves it: its proxy after the save when the save sets the store's (proxy_after),
    // else whatever the store keeps for it as well.
    const CopiedJump self{.name = wanted.name,
                          .connection = next,
                          .bind = wanted.connect ? wanted.connect->bind : settings->bind,
                          .whole_route = proxy_next.has_value()};
    const auto copies = dependent_copies(env, known, self, going_through(env, wanted.name));
    // (A store that can't be read is loaded below anyway, and the copies written into what it gives.)
    const bool copies_change = readable && (copy_differs(*readable, wanted.name, own_copy) ||
                                            std::ranges::any_of(copies, [&](const auto& kv) {
                                                return copy_differs(*readable, kv.first, kv.second);
                                            }));
    const bool secret_kind = wanted.auth == servers::Auth::password || wanted.auth == servers::Auth::key;
    const bool needs_store = method || moved || key_changed || (typed && secret_kind) || proxy_changes || copies_change;
    const bool unreadable = !readable.has_value();
    std::optional<StoreForChange> loaded_store;
    if (needs_store || unreadable) {
        auto got = load_store(env, wanted.name);
        if (!got && needs_store) return util::fail(got.error());
        if (got) loaded_store = std::move(*got);
    }
    if (loaded_store) {
        store_note = std::move(loaded_store->note);
        before = loaded_store->store;
        store = std::move(loaded_store->store);
        if (const auto it = store.find(wanted.name); it != store.end()) {
            auto& values = it->second;
            if (method) {
                // The old method's secrets go; rclone extras stay.
                for (const std::string_view key : {passwords::password, passwords::passphrase, passwords::key_pem}) {
                    const bool kept = (key == passwords::passphrase && next.auth == servers::Auth::key) ||
                                      (key == passwords::password && next.auth == servers::Auth::password);
                    if (!kept) values.erase(std::string(key));
                }
            }
            // A password goes only to the login it was typed for (G40); the key's passphrase, an
            // imported key and rclone extras belong to this server wherever it moved. The proxy's
            // password stays bound to its proxy.
            if (moved) values.erase(std::string(passwords::password));
            if (key_changed && !typed) values.erase(std::string(passwords::passphrase));
            for (auto& [key, saved] : values) {
                if (key != passwords::proxy_password) saved.binding = login;
            }
            if (values.empty()) store.erase(it);
        }
        if (typed && secret_kind) {
            const auto key = wanted.auth == servers::Auth::password ? passwords::password : passwords::passphrase;
            store[wanted.name][std::string(key)] = passwords::Secret{.binding = login, .value = *secret};
        }
        if (proxy_next) set_entries(store, wanted.name, entries);
        set_copy(store, wanted.name, own_copy);
        for (const auto& [name, copy] : copies) set_copy(store, name, copy);
        if (store != *before) {
            if (auto saved = passwords::save(env.passwords, store); !saved) return util::fail(saved.error());
        }
    }
    auto undo = [&](std::string why) {
        if (before && store != *before) {
            if (auto back = passwords::save(env.passwords, *before); !back) {
                why += std::format("; the saved passwords could not be put back: {}", back.error());
            }
        }
        if (!store_note.empty()) why += "; " + store_note;
        return util::fail(std::move(why));
    };

    auto text = set_connection(env.grab_text, wanted.name, next);
    if (text) text = servers::set_value(*text, wanted.name, "search_roots", search_roots_value(wanted.search_roots));
    if (text) text = servers::set_value(*text, wanted.name, "max_depth", std::to_string(wanted.max_depth));
    // Blank means automatic; the key is only written once it has been set.
    if (text && (wanted.max_connections || settings->max_connections)) {
        text = servers::set_value(*text, wanted.name, "max_connections",
                                  wanted.max_connections ? std::to_string(*wanted.max_connections) : "");
    }
    if (text && wanted.jump_only && *wanted.jump_only != settings->jump_only) {
        if (*wanted.jump_only) text = servers::set_value(*text, wanted.name, "jump_only", "true", jump_only_after);
        else text = servers::remove_value(*text, wanted.name, "jump_only");
        // Nothing is searched on a jump-only server: the default moves on, as Remove moves it.
        if (text && *wanted.jump_only && env.cfg.default_remote == wanted.name) {
            text = servers::set_value(*text, "grab", "default_remote", next_default(env.cfg, wanted.name));
        }
    }
    if (text && wanted.connect) text = set_connect_keys(*text, wanted.name, *wanted.connect, settings);
    if (!text) return undo(text.error());
    const RcloneRemote remote = server_conf::to_remote(settings->rclone_remote, next, env.known_hosts);
    // The lookup as the next run resolves it, the guard's included (the store as just saved).
    const auto resolved = resolve(*settings, next, remote, passwords::load(env.passwords));
    const std::string described = servers::replace_lead_in(
        *text, wanted.name, lead_in(wanted.name, describe_remote(remote, resolved.search, login_said(next))));
    if (auto written = write_grab_conf(env, described); !written) return undo(written.error());
    log::write("server", {"edited", local::shown(wanted.name), std::format("{}@{}", local::shown(next.user), proxy::address(next.host, next.port)),
                          login_logged(next.auth)});

    std::vector<std::string> notes;
    if (!store_note.empty()) notes.push_back(std::move(store_note));
    if (current && moved) {
        if (current->host != next.host || current->port != next.port) {
            Env after = env;
            after.grab_text = described;
            if (auto why = forget_unused_keys(after, current->host, current->port, wanted.name); !why.empty()) {
                notes.push_back(std::move(why));
            }
        }
        if (auto why = forget_learned(env, wanted.name); !why.empty()) notes.push_back(std::move(why));
        // Its save-to rules stay; the login folder kept for them was the old account's.
        if (auto why = change_saveto(env, false, [&](saveto::Rules& r) { return saveto::forget_home(r, wanted.name); });
            !why.empty()) {
            notes.push_back(std::move(why));
        }
    }
    // A refused login kept for it as a jump host, or for its jump host, goes with the save.
    if (Env after = env; read_grab_conf(after)) {
        forget_refused_logins(after, wanted.name);
        if (keys) key_settled(after, wanted.host, wanted.port);
    }
    return util::join(notes, "; ");
}

std::expected<bool, std::string> trust_server(const Env& loaded, std::string_view name, const HostKeys& keys) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    if (find_server(env.cfg, name) == nullptr) return util::failf("no server called {} in grab.conf", name);
    auto c = connection_in(env.grab_text, name);
    if (!c) return util::fail(c.error());
    if (!*c) {
        return util::failf("[{}] has no connection details in grab.conf: fill them in with Edit (grab server edit {})",
                           local::shown(name), local::shown(name));
    }
    auto pinned = take_keys(env, (*c)->host, (*c)->port, keys);
    if (pinned) {
        // Trusted already, and nothing written: a login refused for another reason stays so.
        if (*pinned || keys.as != key_check::Case::same) {
            log::write("server", {"trusted", local::shown(name), proxy::address((*c)->host, (*c)->port)});
            forget_refused_logins(env, name);
        }
        key_settled(env, (*c)->host, (*c)->port);
    }
    return pinned;
}

std::expected<std::string, std::string> remove_server(const Env& loaded, std::string_view name) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    if (find_server(env.cfg, name) == nullptr) return util::failf("no server called {} in grab.conf", name);
    const auto read = connection_in(env.grab_text, name);
    const std::optional<server_conf::Connection> c = read ? *read : std::nullopt; // its address, for its keys
    std::expected<std::string, std::string> text = servers::remove_section(env.grab_text, name);
    if (text && env.cfg.default_remote == name) {
        text = servers::set_value(*text, "grab", "default_remote", next_default(env.cfg, name));
    }
    if (!text) return util::fail(text.error());
    if (auto written = write_grab_conf(env, *text); !written) return util::fail(written.error());
    log::write("server", {"removed", local::shown(name)});

    // The server is gone from grab either way; what couldn't be cleaned up is said.
    const std::string server(name);
    std::vector<std::string> notes;
    if (auto store = load_store(env, name); !store) {
        notes.push_back("its saved password could not be removed: " + store.error());
    } else {
        if (!store->note.empty()) notes.push_back(std::move(store->note));
        if (store->store.erase(server) > 0) {
            if (auto saved = passwords::save(env.passwords, store->store); !saved) {
                notes.push_back("its saved password could not be removed: " + saved.error());
            }
        }
    }
    if (c) {
        Env after = env;
        after.grab_text = *text;
        if (auto why = forget_unused_keys(after, c->host, c->port, name); !why.empty()) notes.push_back(std::move(why));
    }
    std::error_code ec;
    if (std::filesystem::remove(file_list::path_for(file_list::dir_for(env.grab_conf), server), ec); ec) {
        notes.push_back(std::format("its file list could not be removed: {}", ec.message()));
    }
    if (auto why = forget_learned(env, server); !why.empty()) notes.push_back(std::move(why));
    if (auto why = forget_pins(env, server, false); !why.empty()) notes.push_back(std::move(why));
    if (auto why = change_saveto(env, false, [&](saveto::Rules& r) { return saveto::forget_server(r, server); }); !why.empty()) {
        notes.push_back(std::move(why));
    }
    if (auto why = forget_save_to(env, server); !why.empty()) notes.push_back(std::move(why));
    return util::join(notes, "; ");
}

std::expected<void, std::string> set_default(const Env& loaded, std::string_view name) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    const auto* s = find_server(env.cfg, name);
    if (s == nullptr) return util::failf("no server called {} in grab.conf", name);
    if (s->jump_only) return util::fail(jump_only_text(name)); // nothing is searched there
    auto text = servers::set_value(env.grab_text, "grab", "default_remote", name);
    if (!text) return util::fail(text.error());
    auto written = write_grab_conf(env, *text);
    if (written) log::write("server", {"default", local::shown(name)});
    return written;
}

std::expected<GrabDefaults, std::string> set_grab_default(const std::filesystem::path& grab_conf, std::string_view key,
                                                         const std::optional<std::string>& value) {
    // The keys before it in [grab], which a new line follows.
    static constexpr std::array<std::string_view, 9> order{"rclone_config", "editor",       "default_remote",
                                                          "connect_timeout", "io_timeout", "retries",
                                                          "name_replace",    "log",        "log_file"};
    const std::size_t after = key == "connect_timeout" ? 3
                              : key == "io_timeout"    ? 4
                              : key == "retries"       ? 5
                              : key == "name_replace"  ? 6
                              : key == "log"           ? 7
                              : key == "log_file"      ? 8
                              : key == "log_keep"      ? 9
                                                       : 0;
    if (after == 0) return util::failf("[grab] {} isn't a setting the window changes", key);
    Env loaded;
    loaded.grab_conf = grab_conf;
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    std::string text;
    if (value) {
        auto set = servers::set_value(env.grab_text, "grab", key, *value, std::span(order).first(after));
        if (!set) return util::fail(set.error());
        text = std::move(*set);
    } else {
        text = servers::remove_value(env.grab_text, "grab", key);
    }
    // Read back as every grab will read it: a value it can't take is never written.
    auto doc = ini::parse(text);
    if (!doc) return util::fail(doc.error());
    auto cfg = parse_grab_config(*doc);
    if (!cfg) return util::fail(cfg.error());
    if (auto written = write_grab_conf(env, text); !written) return util::fail(written.error());
    // The change itself (a value grab.conf holds, never a secret: these keys hold none).
    log::write("setting", {std::format("[grab] {}", key), value ? *value : std::string("default")});
    return cfg->defaults;
}

std::expected<void, std::string> describe_servers(const Env& loaded) {
    auto locked = lock_current(loaded);
    if (!locked) return util::fail(locked.error());
    const Env& env = locked->env;
    const auto store = passwords::load(env.passwords);
    std::string text = env.grab_text;
    for (const auto& s : env.cfg.remotes) {
        const auto c = connection_in(text, s.name);
        if (!c || !*c) continue; // no details yet: the comment stays as it is
        const RcloneRemote remote = server_conf::to_remote(s.rclone_remote, **c, env.known_hosts);
        const auto resolved = resolve(s, **c, remote, store);
        text = servers::replace_lead_in(text, s.name,
                                        lead_in(s.name, describe_remote(remote, resolved.search, login_said(**c))));
    }
    return write_grab_conf(env, text);
}

// ---- texts ---------------------------------------------------------------------------------

std::string login_text(const ServerInfo& s) {
    using servers::Auth;
    if (s.auth == Auth::agent) return "ssh-agent";
    if (!s.secret_saved) {
        const char* how = s.auth == Auth::key ? "key file" : s.auth == Auth::stored_key ? "key in grab's store" : "password";
        return std::format("{} (grab's saved passwords can't be read: {})", how, s.store_error);
    }
    switch (s.auth) {
    case Auth::key: return *s.secret_saved ? "key file, passphrase saved" : "key file";
    case Auth::stored_key:
        return *s.secret_saved ? std::string("key in grab's store")
                               : std::format("no key in grab's store (grab server edit {})", local::shown(s.name));
    default: break;
    }
    return *s.secret_saved ? std::string("password saved") : std::format("no password saved (grab server edit {})", local::shown(s.name));
}

std::string host_key_text(const ServerInfo& s) {
    return s.host_key_pinned ? std::string("host key pinned")
                             : std::format("host key not trusted (grab server trust {})", local::shown(s.name));
}

budget::Under limit_under(const ServerInfo& s) {
    return budget::Under{.ceiling = budget::ceiling(s.max_connections, s.default_connections),
                         .route = server_conf::limit_route(s.user, s.host, s.port,
                                                           s.proxy_from == guard::ProxyFrom::line ? s.proxy : proxy::Proxy{},
                                                           s.jump)};
}

std::optional<budget::Learned> learned_limit(const Env& env, const ServerInfo& s) {
    if (!s.error.empty()) return std::nullopt;
    return budget::applies(load_limit_entry(learned_limits_path(env.grab_conf), s.name), limit_under(s));
}

std::expected<bool, std::string> forget_limit(const Env& env, const std::string& name) {
    bool had = false;
    auto dropped = change_limit_entry(learned_limits_path(env.grab_conf), name,
                                      [&](const std::optional<budget::Learned>& e) -> std::optional<budget::Learned> {
                                          had = e.has_value();
                                          return std::nullopt;
                                      });
    if (!dropped) return util::fail(dropped.error());
    return had;
}

std::string route_text(const ServerInfo& s) {
    std::vector<std::string> parts;
    if (s.proxy.kind != proxy::Kind::none && s.proxy_from == guard::ProxyFrom::kept) {
        parts.push_back(std::format("through {} (kept in grab's store: from rclone, or a proxy line since removed; grab "
                                    "server edit {} writes it into grab.conf)",
                                    proxy::said(s.proxy), local::shown(s.name)));
    } else if (s.proxy.kind != proxy::Kind::none) {
        parts.push_back(std::format("through {} (in grab.conf)", proxy::said(s.proxy)));
    }
    if (!s.jump.empty()) parts.push_back("through the jump host " + local::shown(s.jump));
    return util::join(parts, ", ");
}

std::string jump_host_text(const ServerInfo& s) {
    if (s.jump_for.empty()) return s.jump_only ? "jump host only" : "";
    return std::format("jump host for {}{}", local::shown(util::join(s.jump_for, ", ")), s.jump_only ? " (jump host only)" : "");
}

std::string test_route_text(const std::vector<ServerInfo>& all, const ServerInfo& s) {
    if (!s.jump.empty()) {
        if (!s.unusable.empty()) return {};
        // Named as the load matches it: as written, else ignoring case.
        auto j = std::ranges::find(all, s.jump, &ServerInfo::name);
        if (j == all.end()) {
            j = std::ranges::find_if(all, [&](const ServerInfo& i) { return server_conf::same_ignoring_case(i.name, s.jump); });
        }
        if (j == all.end() || !j->error.empty()) return "through the jump host " + local::shown(s.jump);
        return std::format("through the jump host {} ({}@{})", local::shown(j->name), local::shown(j->user), proxy::address(j->host, j->port));
    }
    return s.proxy.kind == proxy::Kind::none ? std::string() : "through " + proxy::said(s.proxy);
}

std::string remove_warning(const Env& env, std::string_view name) {
    const auto others = going_through(env, name);
    if (others.empty()) return {};
    // "Box", "Box and Lab", "Box, Lab and Pi".
    std::string who;
    for (std::size_t i = 0; i < others.size(); ++i) {
        if (i > 0) who += i + 1 == others.size() ? " and " : ", ";
        who += local::shown(others[i]);
    }
    const bool one = others.size() == 1;
    return std::format("{} {} through {}. After removing {} {} won't connect until you choose another way for {} in "
                       "Edit.",
                       who, one ? "goes" : "go", local::shown(name), local::shown(name), one ? "it" : "they", one ? "it" : "them");
}

namespace {

// Whether every key in `keys` is pinned for host:port in known_hosts already (one that can't be
// read holds none).
bool all_pinned(const std::filesystem::path& known_hosts, std::string_view host, int port, const HostKeys& keys) {
    const std::string text = util::read_file_if_exists(known_hosts).value_or(std::nullopt).value_or("");
    const auto check = key_check::compare(host, port, text, keys.lines);
    return check.shown.size() == keys.lines.size() && check.is == key_check::Case::same && check.beside.empty();
}

} // namespace

std::string fetch_note(const std::filesystem::path& known_hosts, std::string_view host, int port, const HostKeys& keys,
                       const proxy::Proxy& through) {
    if (through.kind == proxy::Kind::none || all_pinned(known_hosts, host, port, keys)) return {};
    return std::format("Read through {}. A proxy can show its own key here; if you can, compare these fingerprints "
                       "with the server's owner.",
                       proxy::said(through));
}

std::string fetch_note(const std::filesystem::path& known_hosts, std::string_view host, int port, const HostKeys& keys,
                       const ssh::Reach& through) {
    if (!through.jump) return fetch_note(known_hosts, host, port, keys, through.proxy);
    if (all_pinned(known_hosts, host, port, keys)) return {};
    const std::string& j = through.jump->name;
    return std::format("Read through the jump host {}. {} could connect grab to another machine and show its key here; "
                       "if you can, compare these fingerprints with the server's owner.",
                       j, j);
}

std::string import_banner(const std::vector<std::string>& names, const std::vector<ServerInfo>& servers,
                          const std::vector<std::string>& notes) {
    std::vector<std::string> moved;
    std::vector<std::string> lines;
    std::vector<std::string> trust; // servers a line already tells to Trust
    std::vector<std::string> typed; // and to enter their password
    bool secrets = false;           // one of them has a password, passphrase or key in grab's store
    for (const auto& name : names) {
        const auto s = std::ranges::find(servers, name, &ServerInfo::name);
        if (s == servers.end()) continue; // removed since
        moved.push_back(name);
        secrets = secrets || s->secret_saved == true;
        if (!s->error.empty()) {
            lines.push_back(s->error);
            continue;
        }
        if (!s->host_key_pinned) {
            trust.push_back(name);
            lines.push_back(std::format("{}: its host key isn't trusted yet: use Trust in Settings, which shows its "
                                        "fingerprints to compare.",
                                        name));
        }
        if (s->auth == servers::Auth::password && s->secret_saved == false) {
            typed.push_back(name);
            lines.push_back(std::format("{}: no password is saved for it: enter it with Edit.", name));
        }
    }
    for (const auto& note : notes) {
        // "[server] text"
        const auto close = note.find("] ");
        const std::string server = note.starts_with('[') && close != std::string::npos ? note.substr(1, close - 1) : "";
        const bool told_trust = std::ranges::contains(trust, server) && note.find("Trust") != std::string::npos;
        const bool told_password = std::ranges::contains(typed, server) && note.find("password") != std::string::npos;
        if (!told_trust && !told_password) lines.push_back(note);
    }
    if (moved.empty() && lines.empty()) return {};
    std::vector<std::string> out;
    if (!moved.empty()) {
        out.push_back(std::format("Servers are kept in grab.conf now: the connection details of {} moved there from "
                                  "rclone.conf.{}",
                                  util::join(moved, ", "),
                                  secrets ? " Their passwords are in grab's own encrypted store." : ""));
    }
    out.insert(out.end(), lines.begin(), lines.end());
    return util::join(out, "\n");
}

namespace {

// What the test learned (ssh::learn_commands) into grab.conf, under the settings lock and from
// the file as it is then: only keys the section still lacks, and only while it is at the login
// that answered, so neither another grab's change nor an edit meanwhile is overwritten.
void save_commands(const Env& env, std::string_view name, const server_conf::Connection& asked,
                   const ssh::ServerCommands& learned) {
    auto lock = lock_settings();
    if (!lock) return;
    auto text = util::read_file(env.grab_conf);
    if (!text) return;
    auto now = connection_in(*text, name);
    if (!now || !*now) return;
    auto& c = **now;
    if (c.host != asked.host || c.port != asked.port || c.user != asked.user) return;
    std::expected<std::string, std::string> changed = *text;
    for (const auto& [key, have, value] : {std::tuple{"shell_type", &c.shell_type, &learned.shell_type},
                                          std::tuple{"md5sum_command", &c.md5sum_command, &learned.md5sum_command},
                                          std::tuple{"sha1sum_command", &c.sha1sum_command, &learned.sha1sum_command}}) {
        if (!changed || *have || !*value) continue;
        // After host, port, user, auth and the like, in server_conf::keys' order.
        const std::span<const std::string_view> keys = server_conf::keys;
        const auto before = keys.first(static_cast<std::size_t>(std::ranges::find(keys, key) - keys.begin()));
        changed = servers::set_value(*changed, name, key, **value, before);
    }
    if (changed && *changed != *text) {
        if (auto written = util::write_file_atomic(env.grab_conf, *changed); !written) {
            // Asked again by the next Test.
        }
    }
}

// The test: a login through grab's own client (the target downloads use) and its home folder
// listed, then the server's shell and sum commands (saved in grab.conf), then the find check on
// that connection, which says how searches go; its answer replaces the one saved in `limits_file`
// (engine::find_memory), so a server changed since is searched the new way by the next command
// (the window drops its pool's answer, App::test_server). The hash check last, which says whether
// downloads can be verified there (phase 5). Nothing is set when stopped. With `on`, all of it on the
// window's seat of the server's own pool (TestSeat), its checks asked again there.
void test_grab(const Env& env, engine::Context& ctx, const std::filesystem::path& limits_file, const std::stop_token& stop,
               const TestOn& on, TestResult& result) {
    auto failed = [&](std::string why) {
        result.grab_ok = false;
        result.grab_error = std::move(why);
    };
    // A failure with its hint and the library's own text.
    auto failed_by = [&](ssh::Problem p) {
        result.grab_kind = p.kind;
        result.grab_hint = std::move(p.hint);
        result.grab_detail = std::move(p.detail);
        failed(std::move(p.what));
    };
    auto target = engine::ssh_target(ctx);
    if (!target) return failed(target.error());
    // The route the test takes, said with its result (the window's "through the ... proxy", "through
    // Main").
    result.proxy = target->proxy;
    std::ranges::fill(result.proxy.password, '\0');
    result.proxy.password.clear();
    if (target->jump) result.jump = target->jump->name;
    // A Test of a jump host, or of a server through one, tries a refused login of it again (3.3).
    jump::forget_failure(*target);
    if (target->jump) jump::forget_failure(target->jump->target);
    TestSeat seated;
    if (on) {
        auto got = on(stop);
        if (!got) return failed(got.error());
        seated = std::move(*got);
        if (!seated.pool) return; // stopped while waiting for its seat
        // Asked again, as with a pool of its own: not the answers the server's pool kept.
        seated.pool->forget_find_check();
        seated.pool->set_hash_check(std::nullopt);
    } else {
        ssh::Pool::Options options;
        options.limit = 1;
        options.idle_timer = false;
        seated.pool = std::make_shared<ssh::Pool>(
            [target = *target, name = ctx.settings.name](const std::stop_token& cancel) {
                return ssh::open_session(target, name, ssh::Watch{.stop = cancel, .trying = {}});
            },
            options);
    }
    ssh::Pool& pool = *seated.pool;
    try {
        // A new login, never one the window's pool kept: the Test proves the login works now (at
        // the limit, the oldest idle connection is closed to make room), also past a refusal the
        // pool remembers (ADD-SERVER.md 5.9), which ends once it works. Cancel cuts it short (5.3).
        auto lease = pool.acquire_new(stop, ssh::interactive_retry, true);
        if (!lease) return;
        // What it agreed to (decision 3), for the window's line.
        if (const auto* c = (*lease)->connection()) {
            result.agreed = c->agreed();
            result.without_password = c->without_password();
        }
        // A jump-only server's Test only logs in (decision 5): such bastions often allow forwarding
        // and nothing else.
        if (ctx.settings.jump_only) {
            result.login_only = true;
            result.grab_ok = true;
            return;
        }
        // Its login folder listed (phase 7 step 8). One that can't be isn't needed where Search in names other
        // folders, as its hint says to do: the first of those that lists stands for it.
        auto& client = (*lease)->sftp();
        if (auto home = sftp::list(client, "."); !home) {
            const auto& roots = ctx.settings.search_roots;
            const auto other = std::ranges::find_if(
                roots, [&](const std::string& r) { return !r.empty() && sftp::list(client, rclone_enc::raw_path(r)).has_value(); });
            if (other == roots.end()) return failed_by(ssh::home_problem(sftp::describe(home.error())));
            result.listed = *other;
        }
    } catch (const ssh::Error& e) {
        return failed_by(ssh::problem_of(e));
    } catch (const sftp::Broken& e) {
        if (auto why = pool.trouble(e.what())) return failed_by(std::move(*why)); // the server has no SFTP for the account
        return failed(e.what());
    }
    // Once per server (and again after its login moves): verification needn't ask on every run.
    const ssh::ServerCommands known{.shell_type = ctx.connection.shell_type,
                                    .md5sum_command = ctx.connection.md5sum_command,
                                    .sha1sum_command = ctx.connection.sha1sum_command};
    const auto learned = ssh::learn_commands(pool, known, stop, ssh::interactive_retry);
    if (stop.stop_requested()) return;
    if (learned != known) {
        save_commands(env, ctx.settings.name, ctx.connection, learned);
        ctx.connection.shell_type = learned.shell_type;
        ctx.connection.md5sum_command = learned.md5sum_command;
        ctx.connection.sha1sum_command = learned.sha1sum_command;
        ctx.remote.shell_type = learned.shell_type;
        ctx.remote.md5sum_command = learned.md5sum_command;
    }
    {
        // Asked whatever was saved; a save that fails is only asked again by the next search.
        // gui.json's old limits, kept if this answer makes limits.json (review G195).
        auto gui = read_gui_state(limits_file.parent_path() / "gui.json");
        auto old_limits = gui && *gui ? std::move((*gui)->server_limits) : std::map<std::string, int>{};
        auto memory = engine::find_memory(limits_file, *target, {}, std::move(old_limits));
        memory.load = {};
        auto way = ssh::choose_lookup(pool, ctx.grab_method, ctx.settings.name, stop, ssh::interactive_retry, memory);
        if (stop.stop_requested()) return;
        if (!way) return failed(way.error());
        result.grab_search = engine::lookup_text(ctx, *way);
    }
    // Whether verification can run: grab.conf's keys, then the server's md5sum.
    if (auto blocked = ssh::hash_blocked(ctx.remote)) {
        result.checksums = "verify can't run: " + blocked->why;
    } else {
        const auto check = ssh::hash_check(pool, stop, ssh::interactive_retry);
        if (!check) return; // stopped
        // The login worked a moment ago: one failing now is the test's failure, not the check's.
        if (!check->works && check->failure == ssh::HashFailure::login) return failed(check->answer);
        result.checksums = check->works ? "checksums: md5sum" : "verify can't run: " + ssh::hash_check_failed(*check).why;
    }
    result.grab_ok = true;
}

} // namespace

std::expected<TestResult, std::string> test_connection(const Env& env, std::string_view name, std::stop_token stop,
                                                       const TestOn& on) {
    const auto* s = find_server(env.cfg, name);
    if (s == nullptr) return util::failf("no server called {} in grab.conf", name);
    auto [c, refused] = details_in(env.grab_text, name);
    if (!refused.empty()) {
        // A `jump` line the section alone refuses: not usable, as list_servers says it.
        TestResult result;
        result.unusable = std::move(refused);
        return result;
    }
    if (!c) return util::fail(c.error());
    if (!*c) {
        return util::failf("[{}] has no connection details in grab.conf: fill them in with Edit (grab server edit {})",
                           local::shown(name), local::shown(name));
    }

    const auto doc = ini::parse(env.grab_text);
    engine::Context ctx = engine::make_context(env.cfg, *s, std::move(**c), env.grab_conf, doc ? &*doc : nullptr);
    TestResult result;
    // A server grab doesn't connect to says why, and nothing is tried (phase 9 steps 6 and 7), nor
    // for a `jump` line grab can't follow (JUMPHOSTS.md 3.9).
    if (const auto blocked = engine::grab_blockers(ctx); !blocked.empty()) {
        result.unusable = guard::text(name, blocked);
        return result;
    }
    if (!ctx.jump_refused.empty()) {
        result.unusable = ctx.jump_refused;
        return result;
    }
    if (auto reach = engine::connect_settings(ctx.settings, {}, ctx.config.defaults); !reach) {
        result.unusable = reach.error();
        return result;
    }
    // A server grab has no key for is refused before anything dials (Main's fail2ban counts each
    // handshake cut short); so is one behind a jump host that has none (trusted first, 3.4), its
    // route said with the refusal (the window's "through Main").
    if (ctx.jump) {
        result.jump = local::shown(ctx.jump->settings.name);
        if (auto pinned = engine::check_jump_pinned(*ctx.jump, name); !pinned) {
            result.grab_ok = false;
            result.grab_error = pinned.error();
            return result;
        }
    }
    if (auto pinned = engine::check_pinned(ctx); !pinned) {
        result.grab_ok = false;
        result.grab_error = pinned.error();
        return result;
    }
    test_grab(env, ctx, learned_limits_path(env.grab_conf), stop, on, result);
    if (stop.stop_requested()) return util::fail("cancelled");
    // The test's own line beside its login's (the pool's open_session wrote that one).
    std::vector<std::string> line{"tested", local::shown(name), result.ok() ? "ok" : "failed",
                                  result.ok() ? result.grab_search + (result.checksums.empty() ? "" : ", " + result.checksums)
                                              : result.grab_error};
    if (result.grab_kind == ssh::Kind::home_unreadable) line.push_back("hint: " + result.grab_hint);
    log::write("server", line);
    return result;
}

std::vector<std::string> test_lines(const TestResult& t) {
    if (!t.unusable.empty()) return {"not usable: " + t.unusable};
    if (!t.grab_ok) return {};
    if (!*t.grab_ok) {
        std::vector<std::string> out{"grab: FAILED: " + t.grab_error};
        if (!t.grab_hint.empty()) out.push_back("hint: " + t.grab_hint);
        return out;
    }
    std::string how = "grab: OK, ";
    if (t.without_password) how += "logged in without a password (the server asks for none)";
    else if (t.login_only) how += "logged in";
    const std::string listed = t.listed.empty() ? std::string("home folder") : local::shown(t.listed);
    if (t.login_only) how += " (used only as a jump host)";
    else how += std::format("{}{} listed", t.without_password ? ", " : "", listed);
    if (!t.grab_search.empty()) how += ", searches " + t.grab_search;
    if (!t.checksums.empty()) how += ", " + t.checksums;
    // What the server agreed to (decision 3), as the window's Test says it.
    if (const auto& a = t.agreed; !a.kex.empty()) {
        how += std::format(", agreed: {} {} {}{}", a.kex, a.host_key, a.cipher, a.mac.empty() ? std::string() : " " + a.mac);
    }
    return {how};
}

} // namespace grab::server_ops
