#include "engine.hpp"

#include "conn_budget.hpp"
#include "gui_state.hpp"
#include "jump.hpp"
#include "listing.hpp"
#include "local_name.hpp"
#include "match.hpp"
#include "passwords.hpp"
#include "proxy.hpp"
#include "rclone_encoding.hpp"
#include "rclone_import.hpp"
#include "remote.hpp"
#include "server_conf.hpp"
#include "ini.hpp"
#include "sftp.hpp"
#include "ssh_find.hpp"
#include "ssh_pool.hpp"
#include "ssh_target.hpp"
#include "ssh_walk.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace grab::engine {

namespace {

// grab's store for the context: as a save will leave it (Context::store), else as the file has it.
std::expected<passwords::Store, std::string> store_of(const Context& ctx) {
    if (ctx.store) return *ctx.store;
    return passwords::load(ctx.passwords);
}

} // namespace

Context make_context(GrabConfig config, RemoteSettings settings, server_conf::Connection connection,
                     const std::filesystem::path& grab_conf, const ini::Document* doc,
                     std::shared_ptr<const passwords::Store> unsaved) {
    Context ctx;
    ctx.store = std::move(unsaved);
    ctx.remote = server_conf::to_remote(settings.rclone_remote, connection, grab_known_hosts_path());
    ctx.grab_method = resolve_grab_method(settings, ctx.remote);
    ctx.config = std::move(config);
    ctx.settings = std::move(settings);
    ctx.connection = std::move(connection);
    ctx.passwords = passwords::path_in(state_dir(grab_conf));

    // The guard (phase 8 step 4): the store's rclone extras for this very login, as the import
    // kept them. A store that exists but can't be read may hold a proxy or an ssh command: the
    // guard then counts the server as routed rather than connect past one. A proxy it keeps that
    // grab won't use (saved for another login, two of them) refuses the server too (PROXIES.md
    // 3.3); one it uses is ssh_target's.
    std::vector<std::pair<std::string, std::string>> extras;
    const passwords::Binding login{.user = ctx.connection.user, .host = ctx.connection.host, .port = ctx.connection.port};
    const auto store = store_of(ctx);
    if (store) extras = guard::store_extras(*store, ctx.settings.name, login);
    // grab's copy of a jump host saved for this login (JUMPHOSTS.md 3.9): a jump host was chosen.
    const bool copy_saved = std::ranges::any_of(
        extras, [&](const auto& kv) { return kv.first == "ssh" && guard::own_jump_copy(kv.second, login); });
    auto sources = guard::sources(ctx.settings, ctx.connection, std::move(extras));
    ctx.guard = guard::evaluate(sources);
    bool kept_proxy = false;
    if (!store) {
        guard::add_unreadable_store(ctx.guard);
    } else if (auto route = guard::route(*store, ctx.settings.name, ctx.connection); !route) {
        guard::add_route_problem(ctx.guard, route.error());
    } else {
        kept_proxy = route->proxy.kind != proxy::Kind::none;
        std::ranges::fill(route->proxy.password, '\0');
    }
    for (auto& [key, value] : sources.extras) std::ranges::fill(value, '\0');

    // Its jump host (JUMPHOSTS.md 3.9): a line grab can't follow refuses the server, never ignored.
    if (const std::string& jump = ctx.connection.jump; !jump.empty()) {
        const std::string& name = ctx.settings.name;
        std::optional<ini::Document> read;
        if (doc == nullptr) {
            if (auto parsed = ini::parse_file(grab_conf)) {
                read = std::move(*parsed);
                doc = &*read;
            } else {
                ctx.jump_refused = std::format("[{}] jump = {}: grab.conf can't be read for it: {}", name, jump, parsed.error());
            }
        }
        if (doc != nullptr) {
            // The first hop leaves this PC from the jump host: a bind is its, and so is a proxy.
            if (ctx.settings.bind) {
                ctx.jump_refused = std::format("[{}] bind: {}'s connections leave this PC through {}: set bind on {} instead",
                                               name, name, jump, jump);
            } else if (kept_proxy) {
                ctx.jump_refused = server_conf::jump_and_proxy_text(name);
            } else if (auto via = jump_context(ctx.config, *doc, name, jump, grab_conf, copy_saved, ctx.store); !via) {
                ctx.jump_refused = std::move(via.error());
            } else {
                ctx.jump = std::move(*via);
            }
        }
    }
    return ctx;
}

std::expected<std::shared_ptr<const Context>, std::string>
jump_context(const GrabConfig& config, const ini::Document& doc, std::string_view server, std::string_view jump,
             const std::filesystem::path& grab_conf, bool saved, std::shared_ptr<const passwords::Store> store) {
    if (server_conf::same_ignoring_case(jump, server)) return util::fail(server_conf::jump_itself_text(server, jump));
    // Names match as section names do: written as the section is, else ignoring case (no two
    // sections may differ only in case, server_conf::check_new_name).
    const auto as_written = std::ranges::find(config.remotes, jump, &RemoteSettings::name);
    const auto ignoring_case = std::ranges::find_if(
        config.remotes, [&](const RemoteSettings& r) { return server_conf::same_ignoring_case(r.name, jump); });
    const auto found = as_written != config.remotes.end() ? as_written : ignoring_case;
    if (found == config.remotes.end()) {
        if (saved) {
            return util::failf("[{}] jump = {}: there's no server called {} any more: Edit {} and choose another way",
                               server, jump, jump, server);
        }
        return util::failf("[{}] jump = {}: there's no server called {}: Edit {} and choose its jump host, or Directly",
                           server, jump, jump, server);
    }
    const std::string& name = found->name;
    const auto refused = [&](std::string_view why) {
        return util::failf("[{}] goes through {}, which grab doesn't connect to: {}", server, name, why);
    };
    std::expected<std::optional<server_conf::Connection>, std::string> details = std::nullopt;
    if (const auto* section = doc.find(name)) details = server_conf::parse(*section);
    if (!details) return refused(details.error());
    if (!*details) {
        return refused(std::format("[{}] has no connection details (host, port, user, auth) in grab.conf: fill them in "
                                   "with Edit (grab server edit {})",
                                   name, name));
    }
    // One hop (decision 2): the jump host connects directly or through its proxy.
    if (const std::string& further = (*details)->jump; !further.empty()) {
        if (server_conf::same_ignoring_case(further, server)) {
            return util::failf("[{}] jump = {}: {} goes back through {}: connect {} directly", server, name, name, server,
                               name);
        }
        return util::failf("[{}] jump = {}: {} goes through {} itself, and grab takes one jump host: choose {} for {}, "
                           "or connect {} directly",
                           server, name, name, further, further, server, name);
    }
    auto via = std::make_shared<const Context>(
        make_context(config, *found, std::move(**details), grab_conf, &doc, std::move(store)));
    if (const auto blocked = grab_blockers(*via); !blocked.empty()) return refused(guard::text(name, blocked));
    if (auto reach = connect_settings(via->settings, {}, config.defaults); !reach) return refused(reach.error());
    return via;
}

std::expected<Context, std::string> load_context(const std::filesystem::path& config_path,
                                                 const std::optional<std::string>& remote_name, bool import, bool jump_only) {
    // grab 0.19's servers move from rclone.conf into grab.conf once.
    std::optional<std::expected<rclone_import::Result, std::string>> applied;
    if (import) applied = rclone_import::apply(rclone_import::files_for(config_path));

    auto doc = ini::parse_file(config_path);
    if (!doc) return util::fail(doc.error());
    auto cfg = parse_grab_config(*doc);
    if (!cfg) return util::failf("{}: {}", util::path_to_utf8(config_path), cfg.error());
    auto selected = cfg->select(remote_name, jump_only);
    if (!selected) return util::fail(selected.error());
    RemoteSettings settings = **selected;
    std::expected<std::optional<server_conf::Connection>, std::string> connection;
    if (const auto* section = doc->find(settings.name)) connection = server_conf::parse(*section);
    if (!connection) return util::failf("{}: {}", util::path_to_utf8(config_path), connection.error());
    if (!*connection) {
        // A section without details: what the import said about it, if it tried.
        std::string why;
        if (applied && !*applied) why = applied->error();
        if (applied && *applied) {
            for (const auto& note : (*applied)->notes) {
                if (note.server == settings.name && note.text.starts_with("not imported")) why = note.text;
            }
        }
        return util::failf("[{}] has no connection details (host, port, user, auth) in grab.conf{}. Add them with "
                           "`grab server edit {}` or Edit in grab's Settings",
                           local::shown(settings.name), why.empty() ? std::string() : " (" + why + ")", local::shown(settings.name));
    }

    Context ctx = make_context(std::move(*cfg), std::move(settings), std::move(**connection), config_path, &*doc);
    if (applied && !*applied) ctx.import_notes.push_back(applied->error());
    if (applied && *applied) {
        for (const auto& server : (*applied)->imported) ctx.imported.push_back(server.name);
        for (const auto& note : (*applied)->notes) ctx.import_notes.push_back(std::format("[{}] {}", note.server, note.text));
        // Recorded, the note on grab's own old files is a notice (notices::for_config), which
        // also reaches a later run when this one fails.
        if (!(*applied)->old_files.empty() && !(*applied)->old_files_recorded) {
            ctx.import_notes.push_back((*applied)->old_files);
        }
    }
    return ctx;
}

namespace {

// Whether grab's known_hosts pins the context's [host]:port, read now, or as a save will leave it.
std::expected<bool, std::string> pinned_now(const Context& ctx) {
    if (ctx.known_hosts) return server_conf::pinned(*ctx.known_hosts, ctx.remote.host, ctx.remote.port);
    const auto file = ctx.remote.known_hosts_file ? util::path_from_utf8(*ctx.remote.known_hosts_file)
                                                  : grab_known_hosts_path();
    auto text = util::read_file_if_exists(file);
    if (!text) return util::failf("grab's known_hosts can't be read: {}", text.error());
    return server_conf::pinned(text->value_or(""), ctx.remote.host, ctx.remote.port);
}

} // namespace

std::expected<void, std::string> check_pinned(const Context& ctx) {
    auto pinned = pinned_now(ctx);
    if (!pinned) return util::fail(pinned.error());
    if (*pinned) return {};
    return util::failf("{}: host key not trusted: use Trust (Settings → Trust in grab's window, or `grab server trust "
                       "{}`), which shows the key's fingerprints to compare",
                       local::shown(ctx.settings.name), local::shown(ctx.settings.name));
}

std::expected<void, std::string> check_jump_pinned(const Context& jump_host, std::string_view server) {
    auto pinned = pinned_now(jump_host);
    if (!pinned) return util::fail(pinned.error());
    if (*pinned) return {};
    return util::fail(jump::untrusted_text(jump_host.settings.name, server));
}

namespace {

// grab's store of the context's server, when it has one that can be read. One that can't is an
// error for a server that can't log in without it, with what to do about it: a change through Edit
// sets the unreadable file aside (passwords::load_for_change) and starts a new one; for any other
// server the guard's refusal. (The guard refuses every server of a store that can't be read before
// this: guard::add_unreadable_store.)
std::expected<passwords::Store, std::string> server_secrets(const Context& ctx) {
    if (ctx.passwords.empty() && !ctx.store) return passwords::Store{};
    auto store = store_of(ctx);
    if (store) return store;
    const std::string& server = ctx.settings.name;
    const std::string edit = std::format("with Edit (Settings → Edit in grab's window, or `grab server edit {}`)", server);
    switch (ctx.connection.auth) {
    case server_conf::Auth::password:
        return util::failf("{}. Enter the password of {} again {}, which sets the unreadable file aside", store.error(),
                           server, edit);
    case server_conf::Auth::stored_key:
        return util::failf("{}. {} logs in with a key kept there: choose a key file or ssh-agent for it {}, which sets "
                           "the unreadable file aside",
                           store.error(), server, edit);
    default: break;
    }
    // Never an empty store in its place: it may keep the server's proxy (PROXIES.md 3.3), and
    // without it the server would connect directly. make_context read it, so it failed since
    // (DPAPI for a moment, a write under way): refused as the guard refuses an unreadable store.
    guard::Settings unreadable;
    guard::add_unreadable_store(unreadable);
    return util::fail(guard::text(server, guard::reasons(unreadable)));
}

// "[Main] common_flags' --bind 10.0.0.2 isn't read any more: ...": `old` with no `bind` key.
std::string old_bind_text(std::string_view server, const OldBind& old) {
    // The value as written, when it is one grab.conf would take as `bind`.
    const bool plain = !old.value.empty() && !old.value.starts_with('-') && !server_conf::check_bind(old.value);
    const std::string flag = !plain                          ? old.flag
                             : old.flag == "-o BindAddress" ? std::format("{}={}", old.flag, old.value)
                                                             : std::format("{} {}", old.flag, old.value);
    return std::format("[{}] {}' {} isn't read any more: write {} in [{}] (grab config) and take it out of {}. Until then "
                       "grab doesn't connect to {} rather than connect from another address",
                       server, old.key, flag, plain ? "bind = " + old.value : std::string("a bind line"), server, old.key,
                       server);
}

} // namespace

std::vector<guard::Reason> grab_blockers(const Context& ctx) { return guard::reasons(ctx.guard); }

std::expected<ConnectSettings, std::string> connect_settings(const RemoteSettings& settings, const ConnectOptions& given,
                                                             const GrabDefaults& defaults) {
    ConnectSettings out;
    if (settings.bind) {
        out.bind = settings.bind;
        out.bind_from = std::format("bind in [{}]", settings.name);
    } else if (const auto old = old_bind(settings)) {
        // Never dropped quietly: Trust takes its bind from here too (phase 9 step 7).
        return util::fail(old_bind_text(settings.name, *old));
    }
    out.connect_timeout = settings.connect_timeout;
    out.io_timeout = settings.io_timeout ? settings.io_timeout : defaults.io_timeout;
    out.default_connect_timeout = defaults.connect_timeout;
    // The command's, which win (parse_args checked them).
    if (given.bind && given.bind->empty()) {
        out.bind.reset();
        out.bind_from.clear();
    } else if (given.bind) {
        out.bind = given.bind;
        out.bind_from = "--bind";
    }
    if (given.connect_timeout) out.connect_timeout = given.connect_timeout;
    if (given.io_timeout) out.io_timeout = given.io_timeout;
    return out;
}

std::optional<std::chrono::milliseconds> connect_time(const ConnectSettings& reach, bool proxied) {
    if (reach.connect_timeout) return reach.connect_timeout;
    if (const auto all = reach.default_connect_timeout) {
        // Off stays off; any other time is at least the proxy's (PROXIES.md 2, "Time").
        if (proxied && all->count() > 0) return std::max(*all, proxy_connect_timeout);
        return all;
    }
    if (proxied) return proxy_connect_timeout;
    return std::nullopt;
}

int retries(const Context& ctx) { return ctx.config.defaults.retries.value_or(default_retries); }

local::Mapping mapping(const Context& ctx) { return local::Mapping{.replace = ctx.config.defaults.name_replace}; }

std::expected<ssh::Target, std::string> ssh_target(const Context& ctx, const ConnectOptions& given) {
    // A route, another server, a certificate...: grab would connect anyway, past them. First, as
    // Trust is refused for such a server too (phase 9 step 6); then a bind it can't take.
    if (const auto blocked = grab_blockers(ctx); !blocked.empty()) {
        return util::fail(guard::text(ctx.settings.name, blocked));
    }
    // A `jump` line grab can't follow (JUMPHOSTS.md 3.9): never connected to some other way.
    if (!ctx.jump_refused.empty()) return util::fail(ctx.jump_refused);
    auto reach = connect_settings(ctx.settings, given, ctx.config.defaults);
    if (!reach) return util::fail(reach.error());
    // The jump host is trusted first (3.4): nothing is dialled for a server behind one that isn't.
    if (ctx.jump) {
        if (auto pinned = check_jump_pinned(*ctx.jump, ctx.settings.name); !pinned) return util::fail(pinned.error());
    }
    if (auto pinned = check_pinned(ctx); !pinned) return util::fail(pinned.error());
    auto store = server_secrets(ctx);
    if (!store) return util::fail(store.error());
    const auto known_hosts = ctx.remote.known_hosts_file ? util::path_from_utf8(*ctx.remote.known_hosts_file)
                                                         : grab_known_hosts_path();
    auto target = ssh::target_for(ctx.settings.name, ctx.connection, *store, known_hosts);
    if (!target) return target;
    if (ctx.jump) {
        // The jump host as it connects on its own; the command's --bind is the first hop's.
        auto via = ssh_target(*ctx.jump, given);
        if (!via) {
            return util::failf("[{}] goes through {}, which grab doesn't connect to: {}", local::shown(ctx.settings.name),
                               local::shown(ctx.jump->settings.name), via.error());
        }
        target->jump = ssh::JumpRef(
            ssh::Jump{.name = local::shown(ctx.jump->settings.name), .target = std::move(*via), .server = local::shown(ctx.settings.name)});
    } else if (reach->bind) {
        target->bind = *reach->bind;
        target->bind_from = reach->bind_from;
    }
    // A proxy's own time (2 min, Tor's first circuit); a jump host's onward hop keeps the 30 s of
    // one TCP connect from there (JUMPHOSTS.md 3.7), the jump host connecting by its own.
    if (const auto time = connect_time(*reach, target->proxy.kind != proxy::Kind::none)) target->connect_timeout = *time;
    // io_timeout and --timeout are 1 s to 24 h (grab.conf's load, parse_args): never off, so
    // a stalled READ can't wait for ever (sftp::Client::pump doesn't look at the stop token).
    if (reach->io_timeout) target->timeout = *reach->io_timeout;
    return target;
}

std::string route_text(const ssh::Target& target) {
    if (target.jump) return ", " + ssh::route_said(target);
    if (target.proxy.kind == proxy::Kind::none) return {};
    const auto limit = target.connect_timeout;
    const std::string time = limit.count() > 0 ? proxy::say_time(limit) + " to connect" : "no time limit to connect";
    return std::format(", through {} ({})", proxy::said(target.proxy), time);
}

std::string times_text(const ssh::Target& target, int retries) {
    const auto limit = target.connect_timeout;
    const std::string connect = limit.count() > 0 ? proxy::say_time(limit) + " to connect" : "no time limit to connect";
    return std::format("{}, {} for each answer, {} {} again", connect, proxy::say_time(target.timeout), retries,
                       retries == 1 ? "try" : "tries");
}

namespace {

std::int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// A path target: one STAT, which follows links as find -L and the walk do. nullopt when nothing
// is there (or a socket, a device: nothing to download).
struct Stated {
    RemoteEntry entry;
    bool dir = false;
};
std::expected<std::optional<Stated>, std::string> stat_target(ssh::Pool& pool, std::string_view target,
                                                              const std::stop_token& stop, const CommandHook& on_command) {
    // As a search names it: its parent joined with its name.
    const std::string path = join_remote(parent_of(target), remote_basename(target));
    if (!has_name(path)) return std::nullopt; // ".", "..": never a hit (review G15)
    if (on_command) on_command({"sftp", "stat", path});
    std::expected<sftp::Attrs, sftp::Status> attrs;
    // A STAT is safe to repeat: a reused connection the server closed while it sat idle is dropped
    // and the next one tried.
    for (bool done = false; !done;) {
        std::optional<ssh::Pool::Lease> lease;
        try {
            lease = pool.acquire(stop, ssh::interactive_retry);
        } catch (const ssh::Error& e) {
            return util::fail(e.what());
        }
        if (!lease) return util::fail("search cancelled");
        try {
            attrs = sftp::stat((*lease)->sftp(), rclone_enc::raw_path(path));
            done = true;
        } catch (const sftp::Broken& e) {
            lease->broken();
            if (!lease->reused()) return util::failf("cannot look at {}: {}", path, e.what());
        }
    }
    if (!attrs) {
        if (attrs.error().code == sftp::Code::no_such_file) return std::nullopt;
        return util::failf("cannot look at {}: {}", path, sftp::describe(attrs.error()));
    }
    if (!attrs->is_dir() && !attrs->is_file()) return std::nullopt;
    const bool dir = attrs->is_dir();
    return Stated{.entry = RemoteEntry{path, dir ? std::nullopt : attrs->size,
                                       attrs->mtime ? std::optional<std::int64_t>(*attrs->mtime) : std::nullopt},
                  .dir = dir};
}

// What a lookup found: the entries of each kind asked for, and the notes.
struct GrabFound {
    std::vector<std::vector<RemoteEntry>> kinds;
    std::vector<std::string> notes;
};

// The entries of each kind in `kinds` through grab's own SSH client: a path target with one STAT;
// a name search with one find (both kinds at once) or one walk, whatever their number.
std::expected<GrabFound, std::string> lookup_via_grab(const Context& ctx, const SearchRequest& req,
                                                      std::span<const Mode> kinds, const std::vector<std::string>& roots,
                                                      int max_depth, const std::stop_token& stop,
                                                      const CommandHook& on_command) {
    auto pool = grab_pool(ctx, req.grab);
    if (!pool) return util::fail(pool.error());
    GrabFound found;
    found.kinds.resize(kinds.size());
    auto kind_of = [&](bool dir) -> std::vector<RemoteEntry>* {
        for (std::size_t k = 0; k < kinds.size(); ++k) {
            if ((kinds[k] == Mode::folder) == dir) return &found.kinds[k];
        }
        return nullptr;
    };
    if (is_path_target(req.target)) {
        auto stated = stat_target(**pool, req.target, stop, on_command);
        if (!stated) return util::fail(stated.error());
        if (*stated) {
            if (auto* into = kind_of((*stated)->dir)) into->push_back(std::move((*stated)->entry));
        }
        return found;
    }

    auto way = grab_lookup(ctx, **pool, req.grab, stop);
    if (!way) return util::fail(way.error());
    const Query query = make_query(req.target, req.exact);
    const bool folders = std::ranges::find(kinds, Mode::folder) != kinds.end();
    const bool files = std::ranges::find(kinds, Mode::file) != kinds.end();
    if (way->find) {
        const ssh::FindSpec spec{.roots = roots,
                                 .max_depth = max_depth,
                                 .skip_hidden = ctx.settings.skip_hidden,
                                 .query = query,
                                 .folders = folders,
                                 .files = files};
        ssh::FindOptions options;
        options.stop = stop;
        options.progress = req.grab.progress;
        options.retry_refused = ssh::interactive_retry;
        auto got = grab_find(ctx, **pool, req.grab, *way, spec, options, on_command);
        if (!got) return util::fail(got.error());
        if (*got) {
            for (auto& e : (*got)->entries) {
                if (auto* into = kind_of(e.dir)) into->push_back(RemoteEntry{std::move(e.path), e.size, e.modified});
            }
            found.notes = std::move((*got)->notes);
            return found;
        }
        // Asked again, the check says walk.
    }

    const int seat = req.grab.walk_seat ? req.grab.walk_seat() : 4;
    if (stop.stop_requested()) return util::fail("search cancelled");
    ssh::WalkOptions options{.connections = std::max(1, seat),
                             .folders = folders,
                             .max_depth = max_depth,
                             .skip_hidden = ctx.settings.skip_hidden && !wants_hidden(query)};
    options.progress = req.grab.progress;
    options.retry_refused = ssh::interactive_retry;
    if (on_command) {
        std::vector<std::string> argv{"sftp", "walk"};
        for (const auto& r : roots) argv.push_back(r.empty() ? std::string(".") : r);
        argv.insert(argv.end(), {"--max-depth", std::to_string(max_depth)});
        on_command(argv);
    }
    auto walked = ssh::walk_roots(**pool, roots, options, stop);
    if (stop.stop_requested()) return util::fail("search cancelled");
    if (!walked) return util::fail(walked.error());
    // The walk left dot-names out already, as the filter would.
    std::vector<HitFilter> filters;
    filters.reserve(kinds.size());
    for (const Mode k : kinds) filters.emplace_back(k, req.target, req.exact, false);
    for (auto& e : walked->entries) {
        for (std::size_t k = 0; k < kinds.size(); ++k) {
            if (!filters[k].keeps(e.path, e.dir)) continue;
            found.kinds[k].push_back(RemoteEntry{std::move(e.path), e.dir ? std::nullopt : std::optional(e.size), e.modified});
            break;
        }
    }
    found.notes = std::move(walked->unreadable);
    return found;
}

} // namespace

std::expected<std::shared_ptr<ssh::Pool>, std::string> grab_pool(const Context& ctx, const GrabSide& side) {
    if (side.pool) return side.pool;
    auto target = ssh_target(ctx);
    if (!target) return util::fail(target.error());
    return std::make_shared<ssh::Pool>([t = std::move(*target), name = ctx.settings.name] { return ssh::open_session(t, name); },
                                       ssh::Pools::download_options(4));
}

std::expected<ssh::Lookup, std::string> grab_lookup(const Context& ctx, ssh::Pool& pool, const GrabSide& side,
                                                    std::stop_token stop) {
    auto way = ssh::choose_lookup(pool, ctx.grab_method, ctx.settings.name, stop, ssh::interactive_retry, side.memory);
    if (stop.stop_requested()) return util::fail("search cancelled");
    if (!way) return util::fail(way.error());
    if (side.on_lookup) side.on_lookup(*way);
    return way;
}

std::expected<std::optional<ssh::Found>, std::string> grab_find(const Context& ctx, ssh::Pool& pool,
                                                                const GrabSide& side, ssh::Lookup& way,
                                                                const ssh::FindSpec& spec,
                                                                const ssh::FindOptions& options,
                                                                const CommandHook& on_command) {
    for (bool again = false;; again = true) {
        if (on_command) on_command({"exec", ssh::find_command(spec)});
        auto found = ssh::run_find(pool, spec, options);
        if (options.stop.stop_requested()) return util::fail("search cancelled");
        if (found) return std::optional(std::move(*found));
        // The check's answer was asked just now (for this search, an earlier one in the program
        // or another caller's), or asked again already: asking once more would only repeat it.
        const bool fresh =
            way.checked > 0 && unix_now() - way.checked < std::chrono::seconds(ssh::find_check_fresh).count();
        if (!found.error().about_find || way.asked || fresh || again) {
            return util::fail(std::move(found.error().message));
        }
        // A saved answer (or one from earlier in the program) says find works, and find says it
        // doesn't (any more): asked again now, so this search goes the way that works.
        auto asked = ssh::recheck_lookup(pool, ctx.grab_method, ctx.settings.name, options.stop,
                                         ssh::interactive_retry, side.memory);
        if (options.stop.stop_requested()) return util::fail("search cancelled");
        if (!asked) return util::fail(asked.error());
        way = std::move(*asked);
        way.redone = std::move(found.error().message);
        if (side.on_lookup) side.on_lookup(way);
        if (!way.find) return std::nullopt;
    }
}

ssh::FindMemory find_memory(const std::filesystem::path& limits_file, const ssh::Target& target,
                            std::function<void(const std::expected<void, std::string>&)> report,
                            std::map<std::string, int> before) {
    const std::string login = std::format("{}@{}:{}", target.user, target.host, target.port);
    ssh::FindMemory memory;
    memory.load = [limits_file, login]() -> std::optional<ssh::FindCheck> {
        auto kept = load_find_check(limits_file, login);
        if (!kept) return std::nullopt;
        // Trusted for a week; one from the future (a clock set back) isn't.
        const auto age = std::chrono::seconds(unix_now() - kept->checked);
        if (age < std::chrono::seconds(0) || age >= ssh::find_check_trust) return std::nullopt;
        return ssh::FindCheck{.works = kept->works,
                              .answer = std::move(kept->answer),
                              .lasting = true,
                              .checked = kept->checked,
                              .saved = true};
    };
    memory.save = [limits_file, login, report = std::move(report),
                   before = std::move(before)](const std::optional<ssh::FindCheck>& check) {
        std::optional<SavedFindCheck> keep;
        if (check) keep = SavedFindCheck{.works = check->works, .answer = check->answer, .checked = check->checked};
        // Answers past their week go as well.
        const auto saved = save_find_check(limits_file, login, keep,
                                           unix_now() - std::chrono::seconds(ssh::find_check_trust).count(), before);
        if (report) report(saved);
    };
    return memory;
}

std::string lookup_text(const Context& ctx, const ssh::Lookup& way) {
    // An answer an earlier run saved, with its date.
    const std::string on = way.saved && way.checked > 0 ? " on " + util::local_date(way.checked) : std::string();
    std::string text;
    if (way.find) {
        text = std::format("with find ({}{})", way.answer, way.saved ? ", checked" + on : std::string());
    } else if (!way.answer.empty()) {
        text = std::format("by listing folders (its answer to grab's find check{}: {})", on, way.answer);
    } else if (ctx.settings.find == FindMethod::auto_detect && budget::is_storage_box(ctx.remote.host)) {
        // The check wasn't asked.
        text = "by listing folders (a Storage Box has no find, so grab doesn't ask)";
    } else {
        text = std::format("by listing folders, as [{}]'s find setting says", ctx.settings.name);
    }
    if (!way.redone.empty()) text += "; asked again after: " + way.redone;
    return text;
}

std::vector<std::string> search_roots(const Context& ctx) {
    auto roots = ctx.settings.search_roots;
    if (roots.empty()) roots.emplace_back(); // the login home
    return roots;
}

std::expected<SearchResult, std::string> search(const Context& ctx, const SearchRequest& req,
                                                const proc::RunOptions& run,
                                                const CommandHook& on_command) {
    const Mode kind = req.mode;
    auto found = lookup_via_grab(ctx, req, std::span(&kind, 1), search_roots(ctx), req.depth.value_or(ctx.settings.max_depth),
                                 run.stop, on_command);
    if (!found) return util::fail(found.error());
    auto result = make_result(ctx, req, std::move(found->kinds.front()));
    result.notes = std::move(found->notes);
    return result;
}

std::expected<std::pair<SearchResult, SearchResult>, std::string>
search_both(const Context& ctx, const SearchRequest& req, const proc::RunOptions& run, const CommandHook& on_command) {
    auto folders = req;
    folders.mode = Mode::folder;
    auto files = req;
    files.mode = Mode::file;
    constexpr std::array kinds{Mode::folder, Mode::file};
    auto found = lookup_via_grab(ctx, req, kinds, search_roots(ctx), req.depth.value_or(ctx.settings.max_depth), run.stop,
                                 on_command);
    if (!found) return util::fail(found.error());
    auto f = make_result(ctx, folders, std::move(found->kinds[0]));
    auto g = make_result(ctx, files, std::move(found->kinds[1]));
    f.notes = found->notes; // one lookup's, the same for both kinds
    g.notes = std::move(found->notes);
    return std::pair{std::move(f), std::move(g)};
}

SearchResult make_result(const Context& ctx, const SearchRequest& req, std::vector<RemoteEntry> entries) {
    SearchResult result;
    result.max_depth = req.depth.value_or(ctx.settings.max_depth);
    result.roots = search_roots(ctx);

    // Rank by path, then reattach sizes and dates.
    struct Known {
        std::optional<std::uint64_t> size;
        std::optional<std::int64_t> modified;
    };
    std::unordered_map<std::string, Known> known;
    std::vector<std::string> paths;
    paths.reserve(entries.size());
    for (auto& e : entries) {
        if (known.emplace(e.path, Known{e.size, e.modified}).second) paths.push_back(std::move(e.path));
    }
    rank_matches(paths, make_query(req.target, req.exact));
    result.hits.reserve(paths.size());
    for (auto& p : paths) {
        const auto k = known[p];
        std::string name = remote_basename(p);
        result.hits.push_back(Hit{std::move(p), std::move(name), k.size, false, k.modified});
    }
    return result;
}

} // namespace grab::engine
