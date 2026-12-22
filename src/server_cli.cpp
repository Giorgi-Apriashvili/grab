#include "server_cli.hpp"

#include "cli_console.hpp"
#include "config.hpp"
#include "conn_budget.hpp"
#include "guard.hpp"
#include "gui_state.hpp"
#include "key_check.hpp"
#include "learned_limit.hpp"
#include "local_name.hpp"
#include "notices.hpp"
#include "process.hpp"
#include "proxy.hpp"
#include "saveto.hpp"
#include "server_conf.hpp"
#include "server_ops.hpp"
#include "server_prompt.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab {

namespace {

using server_ops::Env;

constexpr int exit_ok = 0;
constexpr int exit_usage = 1;
constexpr int exit_config = 2;
constexpr int exit_not_found = 3;

// A server's name in them can't hold a character that doesn't show (local::log_visible).
void error(std::string_view msg) { std::println(stderr, "grab: error: {}", local::log_visible(msg)); }
void note(std::string_view text) { std::println(stderr, "grab: note: {}", local::log_visible(text)); }
// A server that can't be reached: what happened, and a hint of what to check.
void error(const ssh::Problem& why) {
    for (const auto& line : ssh::error_lines(why)) std::println(stderr, "{}", local::log_visible(line));
}

// Prompts on stderr; Enter keeps `def`. nullopt at end of input.
std::optional<std::string> ask(std::string_view prompt, std::string_view def = {}) {
    if (def.empty()) std::print(stderr, "{}: ", prompt);
    else std::print(stderr, "{} [{}]: ", prompt, local::shown(def));
    std::fflush(stderr);
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    const auto t = util::trim_typed(line);
    return t.empty() ? std::string(def) : std::string(t);
}

bool confirm(std::string_view prompt) {
    auto a = ask(std::format("{} [y/N]", prompt));
    if (!a) return false;
    const auto lower = util::to_lower(*a);
    return lower == "y" || lower == "yes";
}

// " through the SOCKS5 proxy alice@127.0.0.1:9050" (never its password), or "" directly.
std::string through(const proxy::Proxy& p) {
    return p.kind == proxy::Kind::none ? std::string() : " through " + proxy::said(p);
}

// What asks for a server's host keys: `nothing` as Ctrl+C says it ("nothing was added"), the command to run
// again on a console ("grab server add"), and the server whose key it is, for `grab server trust`.
struct KeyAsker {
    std::string_view nothing;
    std::string again;
    std::string trusts{};
};

// A changed host key (ADD-SERVER.md 5.4): the warning, and the question a console alone can answer with the
// full word yes. Whether it is taken; else why not is printed.
bool take_changed_key(const std::string& host, int port, const server_ops::ReadKeys& read, const std::string& note,
                      const KeyAsker& by) {
    const auto whose = by.trusts.empty() ? read.servers : std::vector{by.trusts};
    std::println(stderr, "");
    for (const auto& line : server_prompt::changed_warning(host, port, read.check, whose, read.servers)) {
        std::println(stderr, "{}", local::log_visible(line));
    }
    if (!note.empty()) std::println(stderr, "{}", note);
    const bool console = util::stdin_is_tty();
    if (!console) {
        // Nothing is read from the pipe: its next line answers another question.
        error("the host key has changed; nothing was changed");
        const std::string run = read.servers.empty() ? by.again : ssh::trust_command(whose.front());
        std::println(stderr, "hint: {}", local::log_visible(server_prompt::changed_piped_hint(run)));
        return false;
    }
    const auto answer = ask(server_prompt::changed_question, "no");
    if (server_prompt::accept_changed_key(console, answer.value_or(""))) return true;
    error("host key not trusted; nothing was changed");
    return false;
}

// Scans the server's host keys, shows their fingerprints and asks to trust them; else the exit code,
// with why printed. Nothing is written before the yes; Ctrl+C while the server is asked says so and is 130.
// The keys grab trusts for that address already ask nothing (HostKeys::as same: there is nothing to pin);
// others than those are taken only through take_changed_key. `reach`: the server's bind, times and proxy
// (server_ops::reach_for, reach_for_save, which refuse a server grab doesn't connect to), or its
// jump host; a key read through a proxy or a jump host that grab's known_hosts doesn't hold yet
// gets the note to compare it.
std::expected<server_ops::HostKeys, int> fetch_host_key(const Env& env, const std::string& host, int port,
                                                        const ssh::Reach& reach, const KeyAsker& by) {
    std::println(stderr, "Connecting to {}{} ...", proxy::address(host, port),
                 reach.jump ? " through the jump host " + local::shown(reach.jump->name) : through(reach.proxy));
    std::expected<server_ops::ReadKeys, ssh::Problem> read;
    {
        const StopOnCtrlC ctrl_c;
        {
            const StillWaiting waiting([] { std::println(stderr, "still waiting (Ctrl+C stops) ..."); });
            read = server_ops::read_host_keys(env, host, port, ssh::Watch{.stop = ctrl_c.token(), .trying = {}}, reach);
        }
        if (ctrl_c.token().stop_requested()) {
            std::println(stderr, "\n{}", by.nothing);
            return std::unexpected(proc::exit_stopped);
        }
    }
    if (!read) {
        error(read.error());
        return std::unexpected(exit_config);
    }
    server_ops::HostKeys& keys = read->keys;
    const std::string note = server_ops::fetch_note(env.known_hosts, host, port, keys, reach);
    if (read->check.is == key_check::Case::changed) {
        if (!take_changed_key(host, port, *read, note, by)) return std::unexpected(exit_config);
        return std::move(keys);
    }

    std::println(stderr, "\nThe server presents these keys:");
    for (const auto& f : keys.fingerprints) std::println(stderr, "  {:<8} {}", f.type, f.hash);
    if (read->check.is == key_check::Case::same) {
        std::println(stderr, "{}", local::log_visible(key_check::same_text(read->servers, host, port)));
        if (const auto beside = key_check::beside_text(read->check); !beside.empty()) std::println(stderr, "{}", beside);
        return std::move(keys);
    }
    std::println(stderr, "Compare with the fingerprint your provider shows, or run on the server:");
    std::println(stderr, "  ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub\n");
    if (!note.empty()) std::println(stderr, "{}\n", note);
    if (!confirm("Trust this server?")) {
        error("host key not trusted; nothing was changed");
        return std::unexpected(exit_config);
    }
    return std::move(keys);
}

// The server called `name` as `grab server list` shows it, or nullopt with the error printed;
// `all`, when given, gets every server as listed (its jump host's details, say).
std::optional<server_ops::ServerInfo> server_named(const Env& env, std::string_view name,
                                                   std::vector<server_ops::ServerInfo>* all = nullptr) {
    auto list = server_ops::list_servers(env);
    const auto s = std::ranges::find(list, name, &server_ops::ServerInfo::name);
    if (s == list.end()) {
        error(std::format("no server called {} in grab.conf", local::shown(name)));
        return std::nullopt;
    }
    server_ops::ServerInfo found = *s;
    if (all != nullptr) *all = std::move(list);
    return found;
}

// ---- list ------------------------------------------------------------------------------------

int server_list(const Env& env) {
    if (env.cfg.remotes.empty()) {
        std::println("No servers yet. Add one with:  grab server add");
        return exit_ok;
    }
    std::println("Servers in {}", util::path_to_utf8(env.grab_conf));
    // The save-to rules made in the window, which a download without DEST goes by (SAVETO.md 3.9):
    // read as they are, never moved aside or written.
    const auto rules = saveto::peek(saveto::path_for(env.grab_conf));
    if (!rules.damaged.empty()) std::println(stderr, "grab: note: the save-to rules couldn't be read ({})", rules.damaged);
    // A server's rules, under its line.
    const auto rules_line = [&](const std::string& name) {
        if (const auto text = saveto::list_text(rules.rules, name); !text.empty()) std::println("  {:<14} {}", "", text);
    };
    for (const auto& s : server_ops::list_servers(env)) {
        const std::string mark = s.is_default ? "*" : " ";
        if (!s.error.empty()) {
            std::println("{} {:<14} not usable: {}", mark, local::shown(s.name), local::log_visible(s.error));
            rules_line(s.name);
            continue;
        }
        // How it searches: with find or by listing folders. A server grab doesn't connect to says
        // why below.
        const char* search = s.search == "find"   ? "search with find"
                             : s.search == "walk" ? "search by listing folders"
                                                  : "search with find or by listing folders";
        const std::string route = local::log_visible(server_ops::route_text(s));
        // What it is to the servers that go through it (JUMPHOSTS.md 3.12).
        const std::string jump_host = local::log_visible(server_ops::jump_host_text(s));
        // A connection limit grab learned, only while it applies (LIMITS.md 3.9).
        const auto learned = server_ops::learned_limit(env, s);
        std::println("{} {:<14} {}@{}  {}, {}, {}{}{}{}{}", mark, local::shown(s.name), local::shown(s.user), proxy::address(s.host, s.port),
                     server_ops::login_text(s), search, server_ops::host_key_text(s),
                     s.connection_keys.empty() ? std::string() : ", " + s.connection_keys,
                     route.empty() ? std::string() : ", " + route, jump_host.empty() ? std::string() : ", " + jump_host,
                     learned ? learned::list_text(*learned) : std::string());
        if (!s.unusable.empty()) std::println("  {:<14} not usable: {}", "", local::log_visible(s.unusable));
        rules_line(s.name);
    }
    return exit_ok;
}

// ---- add / edit / test -----------------------------------------------------------------------

std::optional<int> parse_int(std::string_view s, int lo, int hi) {
    int v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size() || v < lo || v > hi) return std::nullopt;
    return v;
}

// Re-asks until `valid` accepts the answer; nullopt at end of input.
template <class Valid>
std::optional<std::string> ask_until(std::string_view prompt, std::string_view def, Valid valid) {
    for (;;) {
        auto a = ask(prompt, def);
        if (!a) return std::nullopt;
        if (auto why = valid(*a)) {
            std::println(stderr, "  {}", *why);
            if (!local::hidden_character(*a).empty()) std::println(stderr, "  hint: {}", ssh::retype_hint);
            continue;
        }
        return a;
    }
}

// A secret typed without echo; Enter is an empty answer. nullopt at end of input.
std::optional<std::string> ask_secret(std::string_view prompt) {
    std::print(stderr, "{}: ", prompt);
    std::fflush(stderr);
    return util::read_secret_line();
}

// The console for server_prompt's questions: this file's own prompts.
server_prompt::Console console() {
    return server_prompt::Console{
        .ask = [](std::string_view prompt, std::string_view def) { return ask(prompt, def); },
        .secret = [](std::string_view prompt) { return ask_secret(prompt); },
        .say = [](std::string_view line) { std::println(stderr, "{}", local::log_visible(line)); },
    };
}

// The questions `grab server add` and `edit` share, from the host to the search depth, with `s`
// as the defaults; the answers go into `s`, a password or passphrase typed into `secret`, the
// proxy (with its password, typed) into s.proxy, the jump host into s.jump and, when asked, the
// jump-only answer into s.jump_only. `current` is the server being edited (nullptr for a new one):
// Enter keeps its saved password only while user, host and port stay the same
// (server_ops::edit_needs_password), and its saved passphrase while it logs in with a key file.
// `proxy` and `jump`: the route offered (server_ops::edit_proxy, edit_jump; directly for a new
// server). False when the input ran out.
bool ask_details(const Env& env, servers::NewServer& s, std::optional<std::string>& secret,
                 const server_ops::ServerInfo* current, const server_ops::ProxyOffer& proxy,
                 const server_ops::JumpOffer& jump) {
    using servers::Auth;
    auto host = ask_until("Host name or IP", s.host, [](const std::string& v) {
        return server_conf::check_host(v, server_conf::Asked::command);
    });
    if (!host) return false;
    s.host = *host;
    auto port = ask_until("SSH port", std::to_string(s.port), [](const std::string& v) -> std::optional<std::string> {
        return server_conf::check_port(parse_int(v, 1, 65535).value_or(0));
    });
    if (!port) return false;
    s.port = *parse_int(*port, 1, 65535);
    // An Edit's user left as it was stays, whatever it holds: only what is typed is looked at for characters
    // that don't show.
    auto user = ask_until("User name", s.user, [&](const std::string& v) {
        return server_conf::check_typed_user(v, current != nullptr ? std::string_view(current->user) : std::string_view());
    });
    if (!user) return false;
    s.user = *user;

    // An imported key kept in grab's store can only be kept, never chosen.
    const bool stored = current != nullptr && s.auth == Auth::stored_key;
    const std::string choices = stored ? "1) password  2) key file  3) ssh-agent  4) the key kept in grab's store"
                                       : "1) password  2) key file  3) ssh-agent";
    const std::string_view was = s.auth == Auth::key          ? "2"
                                 : s.auth == Auth::agent      ? "3"
                                 : s.auth == Auth::stored_key ? "4"
                                                              : "1";
    auto auth = ask_until("Log in with  " + choices, was, [&](const std::string& v) -> std::optional<std::string> {
        if (v == "1" || v == "2" || v == "3" || (stored && v == "4")) return std::nullopt;
        return stored ? "1, 2, 3 or 4" : "1, 2 or 3";
    });
    if (!auth) return false;
    const Auth before = s.auth;
    const std::string before_key = s.key_file;
    s.auth = *auth == "1" ? Auth::password : *auth == "2" ? Auth::key : *auth == "3" ? Auth::agent : Auth::stored_key;
    // Beside ssh-agent an edit keeps the key file the section names (which agent key to use).
    s.key_file.clear();
    if (s.auth == Auth::password) {
        const bool keeps = current != nullptr && !server_ops::edit_needs_password(*current, s);
        for (;;) {
            auto pw = ask_secret(keeps ? "Password (not shown; Enter keeps the saved one)" : "Password (not shown)");
            if (!pw) return false;
            if (!pw->empty()) {
                secret = std::move(*pw);
                break;
            }
            if (keeps) break;
            std::println(stderr, "  required");
        }
    } else if (s.auth == Auth::key) {
        auto key = ask_until("Private key file", before == Auth::key || before == Auth::agent ? before_key : "",
                             [](const std::string& v) {
                                 std::error_code ec;
                                 return server_conf::check_key_file(
                                     v, std::filesystem::is_regular_file(util::path_from_utf8(v), ec));
                             });
        if (!key) return false;
        s.key_file = *key;
        // Another key file drops the old one's passphrase (server_ops::update_server).
        const bool keeps = current != nullptr && before == Auth::key && *key == before_key &&
                           current->secret_saved.value_or(false);
        auto pass = ask_secret(keeps ? "Key passphrase (not shown; Enter keeps the saved one)"
                                     : "Key passphrase (not shown; Enter if none)");
        if (!pass) return false;
        if (!pass->empty()) secret = std::move(*pass);
    }

    // The route, as the window's form asks it (PROXIES.md decision 5, JUMPHOSTS.md 3.12): always
    // sent, never "keep": a proxy (kind none: none), a jump host ("" none).
    const server_prompt::Jumps jumps{
        .offer = jump,
        .check = [&](std::string_view name) { return server_ops::check_jump(env, s.name, name); },
    };
    auto route = server_prompt::ask_route(console(), proxy, jumps, s);
    if (!route) return false;
    s.proxy = std::move(route->proxy);
    s.jump = std::move(route->jump);
    if (route->jump_only) s.jump_only = route->jump_only;

    auto roots = ask_until(current != nullptr ? "Folders to search, comma-separated (~ = the login home)"
                                              : "Folders to search, comma-separated (Enter = the login home)",
                           search_roots_value(s.search_roots),
                           [](const std::string& v) { return server_conf::check_value(v); });
    if (!roots) return false;
    s.search_roots.clear();
    for (const auto& r : util::split(*roots, ',')) s.search_roots.push_back(normalize_root(r));
    auto depth = ask_until("Search depth", std::to_string(s.max_depth), [](const std::string& v) -> std::optional<std::string> {
        return parse_int(v, 1, 64) ? std::nullopt : std::optional<std::string>("a number from 1 to 64");
    });
    if (!depth) return false;
    s.max_depth = *parse_int(*depth, 1, 64);
    return true;
}

// Whether the key file of `s` can't log in, said with `nothing` ("nothing was added"): before the server
// is asked anything.
bool key_refused(const Env& env, const servers::NewServer& s, const std::optional<std::string>& secret, std::string_view nothing) {
    const auto why = server_ops::check_key(env, s, secret.value_or(""));
    if (!why) return false;
    error(*why);
    std::println(stderr, "{}", nothing);
    return true;
}

// The connection test, printed: the same path searches, downloads, previews, Play and
// verification use. exit_ok when it passed, exit_stopped when Ctrl+C ended it.
// `trust`: set when the server's host key, or its jump host's, is what failed: `grab server edit` doesn't put
// that right, and the hint says what does.
int print_test(const Env& env, const std::string& name, bool& trust) {
    const StopOnCtrlC ctrl_c;
    auto test = [&] {
        const StillStopping said(ctrl_c.token(), [] {
            std::println(stderr, "\nstopping: waiting for the server's answer (Ctrl+C again ends grab now) ...");
        });
        return server_ops::test_connection(env, name, ctrl_c.token());
    }();
    if (ctrl_c.token().stop_requested()) return proc::exit_stopped;
    if (!test) {
        error(test.error());
        return exit_config;
    }
    for (const auto& line : server_ops::test_lines(*test)) std::println(stderr, "  {}", local::log_visible(line));
    trust = test->grab_kind == ssh::Kind::host_key_changed || test->grab_kind == ssh::Kind::host_key_unsupported;
    return test->ok() ? exit_ok : exit_config;
}

// After a change: the test, with the configuration read again so that it sees what was written.
int test_saved(const Env& env, const std::string& name) {
    auto fresh = server_ops::load_env(env.grab_conf);
    if (!fresh) {
        error(fresh.error());
        return exit_config;
    }
    // The route as it was saved.
    const auto saved = server_ops::list_servers(*fresh);
    const auto s = std::ranges::find(saved, name, &server_ops::ServerInfo::name);
    const std::string route = s == saved.end() ? std::string() : server_ops::test_route_text(saved, *s);
    std::println(stderr, "Testing the connection{} ...", route.empty() ? std::string() : " " + local::log_visible(route));
    // The change may have let grab delete its own old files (the last password saved): said now.
    if (!fresh->old_files.empty()) {
        if (!fresh->old_files_recorded) note(fresh->old_files);
        for (const auto& n : notices::take_fresh(fresh->grab_conf)) note(n.text);
    }
    bool trust = false;
    const int rc = print_test(*fresh, name, trust);
    const std::string said = local::shown(name);
    if (rc == proc::exit_stopped) {
        std::println(stderr, "\nThe test was stopped; {} is saved. Test it with: grab server test {}", said, said);
        return rc;
    }
    if (rc == exit_ok) {
        // A jump-only server is never searched or downloaded from (-r refuses it).
        if (s != saved.end() && s->jump_only) std::println(stderr, "\nReady: other servers can go through {}.", said);
        else std::println(stderr, "\nReady:  grab -r {} WORDS [DEST]", said);
        return exit_ok;
    }
    std::println(stderr, "\nThe server is saved; fix the problem above{}, or remove it with: grab server remove {}",
                 trust ? std::string() : std::format(" with `grab server edit {}`", said), said);
    return exit_config;
}

// Answers come from the console, or from piped stdin one per line (scriptable); running out
// of input aborts without writing anything.
int server_add(const Env& env, const std::string& prefill) {
    auto taken = [&](const std::string& name) { return server_ops::name_taken(env, name); };

    std::println(stderr, "Add a server (Enter keeps the value in brackets, Ctrl+C cancels).\n");
    auto aborted = [] {
        std::println(stderr, "\nno more input; nothing was added");
        return exit_usage;
    };
    servers::NewServer s;
    auto name = ask_until("Name (used with -r)", util::trim_typed(prefill), taken);
    if (!name) return aborted();
    s.name = *name;
    std::optional<std::string> secret;
    const server_ops::ProxyOffer directly{
        .proxy = proxy::Proxy{}, .from = guard::ProxyFrom::none, .password_saved = false, .why = {}};
    // No jump host offered, and no jump-only question for a new server (JUMPHOSTS.md 3.12).
    if (!ask_details(env, s, secret, nullptr, directly, server_ops::edit_jump(env, s.name))) return aborted();
    if (key_refused(env, s, secret, "nothing was added")) return exit_config;

    // Host key first: nothing is written unless the user trusts the server. Not fetched past a
    // route grab can't take (an inherited RCLONE_SFTP_SOCKS_PROXY covers a new server too); through
    // the proxy just given.
    auto reach = server_ops::reach_for_save(env, s);
    if (!reach) {
        error(reach.error());
        return exit_config;
    }
    auto keys = fetch_host_key(env, s.host, s.port, *reach, {.nothing = "nothing was added", .again = "grab server add"});
    if (!keys) return keys.error();

    auto added = server_ops::add_server(env, s, secret, *keys);
    if (!added) {
        error(added.error());
        return exit_config;
    }
    if (!added->empty()) std::println(stderr, "note: {}", local::log_visible(*added));
    std::println(stderr, "\nSaved {} to {}.", s.name, util::path_to_utf8(env.grab_conf));
    return test_saved(env, s.name);
}

// The add questions with the server's answers as defaults; its name stays (it keys partial
// downloads, lists, limits and the store). A section without connection details is filled in
// this way. Nothing is written when the input runs out or the host key isn't trusted.
int server_edit(const Env& env, const std::string& name) {
    const auto current = server_named(env, name);
    if (!current) return exit_not_found;
    std::println(stderr, "Edit {} (Enter keeps the value in brackets, Ctrl+C cancels).\n", local::shown(name));
    if (!current->error.empty()) std::println(stderr, "{}\n", local::log_visible(current->error));
    servers::NewServer s = server_ops::edit_defaults(*current);
    std::optional<std::string> secret;
    if (!ask_details(env, s, secret, &*current, server_ops::edit_proxy(env, name), server_ops::edit_jump(env, name))) {
        std::println(stderr, "\nno more input; nothing was changed");
        return exit_usage;
    }
    if (key_refused(env, s, secret, "nothing was changed")) return exit_config;

    // A new address, or one never pinned: its host key first, as for add, through the proxy just
    // given.
    std::optional<server_ops::HostKeys> keys;
    if (server_ops::edit_needs_host_key(*current, s)) {
        auto reach = server_ops::reach_for_save(env, s);
        if (!reach) {
            error(reach.error());
            return exit_config;
        }
        auto fetched = fetch_host_key(env, s.host, s.port, *reach,
                                      {.nothing = "nothing was changed", .again = "grab server edit " + local::shown(name)});
        if (!fetched) return fetched.error();
        keys = std::move(*fetched);
    }
    auto done = server_ops::update_server(env, s, secret, keys);
    if (!done) {
        error(done.error());
        return exit_config;
    }
    if (!done->empty()) std::println(stderr, "note: {}", local::log_visible(*done));
    std::println(stderr, "\nSaved {} in {}.", local::shown(name), util::path_to_utf8(env.grab_conf));
    return test_saved(env, name);
}

// `again`: the server's notices (notices.hpp) not printed already, which a test repeats.
int server_test(const Env& env, const std::string& name, const std::vector<std::string>& again) {
    std::vector<server_ops::ServerInfo> all;
    const auto s = server_named(env, name, &all);
    if (!s) return exit_not_found;
    if (!s->error.empty()) {
        error(s->error);
        return exit_config;
    }
    // Its route as the test takes it; a jump-only server's test only logs in (decision 5).
    const std::string route = server_ops::test_route_text(all, *s);
    const std::string said = local::shown(name);
    std::println(stderr, "Testing {} ({}@{}){}{} ...", said, local::shown(s->user), proxy::address(s->host, s->port),
                 route.empty() ? std::string() : " " + route, s->jump_only ? ", used only as a jump host: the login" : "");
    bool trust = false;
    const int rc = print_test(env, name, trust);
    if (rc == proc::exit_stopped) {
        std::println(stderr, "\nThe test was stopped.");
        return rc;
    }
    // A connection limit grab learned, only while it applies (LIMITS.md 3.9).
    if (const auto learned = server_ops::learned_limit(env, *s)) {
        std::println(stderr, "  {}", learned::test_text(said, *learned, s->max_connections.has_value()));
    }
    for (const auto& text : again) std::println(stderr, "  note: {}", local::log_visible(text));
    if (rc == exit_ok) std::println(stderr, "\n{} works.", said);
    else if (trust) std::println(stderr, "\n{} has a problem: see above.", said);
    else std::println(stderr, "\n{} has a problem: see above (grab server edit {} changes it).", said, said);
    return rc;
}

// ---- trust / remove --------------------------------------------------------------------------

int server_trust(const Env& env, const std::string& name) {
    const auto s = server_named(env, name);
    if (!s) return exit_not_found;
    if (!s->error.empty()) {
        error(s->error);
        return exit_config;
    }
    // A server grab doesn't connect to gains nothing from a pinned key, and its route can't be
    // followed (a jump line beside a proxy, to an address with a zone): nothing is fetched.
    if (!s->unusable.empty()) {
        error(s->unusable);
        return exit_config;
    }
    auto reach = server_ops::reach_for(env, name);
    if (!reach) {
        error(reach.error());
        return exit_config;
    }
    auto keys = fetch_host_key(env, s->host, s->port, *reach,
                               {.nothing = "nothing was changed", .again = ssh::trust_command(name), .trusts = name});
    if (!keys) return keys.error();
    if (auto trusted = server_ops::trust_server(env, name, *keys); !trusted) {
        error(trusted.error());
        return exit_config;
    }
    if (keys->as == key_check::Case::same) return exit_ok; // said already; written only where a login couldn't use it
    std::println(stderr, "Pinned the host key of {} in place of any it had; grab now refuses a server that presents "
                         "another.",
                 local::shown(name));
    return exit_ok;
}

// `grab server forget-limit NAME` (LIMITS.md 3.2): the next run starts from the server's ceiling.
int server_forget_limit(const Env& env, const std::string& name) {
    const auto s = server_named(env, name);
    if (!s) return exit_not_found;
    auto forgot = server_ops::forget_limit(env, name);
    if (!forgot) {
        error(forgot.error());
        return exit_config;
    }
    std::println(stderr, "{}", learned::forgot_text(local::shown(name), budget::ceiling(s->max_connections, s->default_connections),
                                                    *forgot));
    return exit_ok;
}

int server_remove(const Env& env, const std::string& name) {
    if (server_ops::find_server(env.cfg, name) == nullptr) {
        error(std::format("no server called {} in grab.conf", local::shown(name)));
        return exit_not_found;
    }
    // The servers that go through it, and what becomes of them, before the question (JUMPHOSTS.md
    // 3.11): they keep their jump line and are refused until Edit, never connected to directly.
    if (const auto warning = server_ops::remove_warning(env, name); !warning.empty()) std::println(stderr, "{}", local::log_visible(warning));
    // Confirmation comes from the console or piped stdin (`echo y | grab server remove NAME`);
    // no answer at all means no.
    if (!confirm(std::format("Remove {} from grab.conf, with its saved password, host keys and file list?", local::shown(name)))) {
        std::println(stderr, "Nothing removed.");
        return exit_ok;
    }
    auto removed = server_ops::remove_server(env, name);
    if (!removed) {
        error(removed.error());
        return exit_config;
    }
    if (!removed->empty()) std::println(stderr, "note: {}", local::log_visible(*removed));
    std::println(stderr, "Removed {}.", local::shown(name));
    return exit_ok;
}

} // namespace

int run_server_command(const Options& opts) {
    auto env = server_ops::load_env(opts.config.value_or(default_grab_config_path()));
    if (!env) {
        error(env.error());
        return exit_config;
    }
    if (!env->imported.empty()) {
        std::println(stderr, "grab: moved the connection details of {} from rclone.conf into {} (one time)",
                     util::join(env->imported, ", "), util::path_to_utf8(env->grab_conf));
    }
    for (const auto& text : env->import_notes) note(text);
    // Recorded, the note on grab's own old files comes with the notices below.
    if (!env->old_files.empty() && !env->old_files_recorded) note(env->old_files);
    const std::string& sub = opts.server_args.at(0);
    const std::string arg = opts.server_args.size() > 1 ? opts.server_args[1] : std::string{};
    // The settings' notices this configuration hasn't shown yet; a test repeats its server's, but
    // not the guard's, which the test says itself ("not usable: ...").
    std::vector<std::string> again;
    if (auto all = notices::for_config(env->grab_conf)) {
        auto fresh = notices::take_new(notices::path_in(state_dir(env->grab_conf)), *all);
        const auto& shown = fresh ? *fresh : *all; // unsaved: said every time rather than never
        for (const auto& n : notices::before_server_command(sub, shown)) note(n.text);
        for (const auto& n : *all) {
            if (n.server == arg && n.key != "guard" && !std::ranges::contains(shown, n)) again.push_back(n.text);
        }
    }
    if (sub == "list") return server_list(*env);
    if (sub == "add") return server_add(*env, arg);
    if (sub == "edit") return server_edit(*env, arg);
    if (sub == "test") return server_test(*env, arg, again);
    if (sub == "trust") return server_trust(*env, arg);
    if (sub == "remove") return server_remove(*env, arg);
    if (sub == "forget-limit") return server_forget_limit(*env, arg);
    error(std::format("unknown `grab server` command '{}'", sub));
    return exit_usage;
}

} // namespace grab
