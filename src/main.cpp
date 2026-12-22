// grab: locate a file or folder on a Linux server by name (ssh + find), then download it with
// grab's resumable engine (cli_download.hpp); `grab upload` sends files the other way
// (cli_upload.hpp). See README.md.

#include "cli.hpp"
#include "cli_console.hpp"
#include "cli_dest.hpp"
#include "cli_download.hpp"
#include "cli_then.hpp"
#include "cli_upload.hpp"
#include "config.hpp"
#include "conn_budget.hpp"
#include "engine.hpp"
#include "file_list.hpp"
#include "gui_state.hpp"
#include "ini.hpp"
#include "jump.hpp"
#include "learned_limit.hpp"
#include "limit_mark.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "match.hpp"
#include "notices.hpp"
#include "power.hpp"
#include "power_act.hpp"
#include "process.hpp"
#include "queue_end.hpp"
#include "quote.hpp"
#include "rclone_import.hpp"
#include "remote.hpp"
#include "saveto.hpp"
#include "server_cli.hpp"
#include "server_ops.hpp"
#include "ssh_pool.hpp"
#include "update.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <shellapi.h>
#endif

namespace {

using namespace grab;

constexpr int exit_ok = 0;
constexpr int exit_usage = 1;
constexpr int exit_config = 2;
constexpr int exit_not_found = 3;
constexpr int exit_lookup = 4; // the search or the file list failed

// A server's name in them can't hold a character that doesn't show (local::log_visible).
void error(std::string_view msg) { std::println(stderr, "grab: error: {}", local::log_visible(msg)); }
void note(std::string_view text) { std::println(stderr, "grab: note: {}", local::log_visible(text)); }

std::vector<std::string> collect_args([[maybe_unused]] int argc, [[maybe_unused]] char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    // Take the arguments as UTF-16 and convert, so non-ASCII names survive regardless of
    // the console code page.
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv != nullptr) {
        for (int i = 1; i < wargc; ++i) args.push_back(util::to_utf8(wargv[i]));
        LocalFree(wargv);
    }
#else
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif
    return args;
}

// rclone.conf for --init, or nullopt with the reason printed.
std::optional<ini::Document> read_rclone_for_init(const std::filesystem::path& p) {
    const auto shown = util::path_to_utf8(p);
    auto text = util::read_file(p);
    if (!text) {
        std::println("no rclone.conf at {}", shown);
        return std::nullopt;
    }
    if (is_encrypted_rclone_config(*text)) {
        std::println("{} is encrypted; grab cannot read its remotes", shown);
        return std::nullopt;
    }
    auto doc = ini::parse(*text);
    if (!doc) {
        std::println("cannot parse {}: {}", shown, doc.error());
        return std::nullopt;
    }
    return std::move(*doc);
}

int do_init(const std::filesystem::path& path) {
    std::error_code ec;
    const auto shown = util::path_to_utf8(path);

    if (std::filesystem::exists(path, ec)) {
        std::println("config already exists: {}", shown);
        // Never rewrite it; only point out rclone remotes it does not cover yet.
        auto cfg = load_grab_config(path);
        if (!cfg) {
            error(cfg.error());
            return exit_config;
        }
        auto rclone = read_rclone_for_init(cfg->rclone_config.value_or(standard_rclone_config_path()));
        if (!rclone) return exit_ok;
        const auto missing = missing_remotes(*cfg, *rclone);
        if (missing.empty()) return exit_ok;
        std::println("\nrclone.conf has sftp remotes grab.conf does not use yet. To add them, paste");
        std::println("these sections into the file (`grab config` opens it):\n");
        for (const auto& r : missing) std::println("{}", remote_section(r));
        return exit_ok;
    }

    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        error(std::format("cannot create {}: {}", util::path_to_utf8(path.parent_path()),
                          ec.message()));
        return exit_config;
    }

    const auto rclone_path = standard_rclone_config_path();
    const auto rclone = read_rclone_for_init(rclone_path);
    const auto remotes = rclone ? usable_sftp_remotes(*rclone) : std::vector<RcloneRemote>{};
    const auto text =
        generate_grab_config(rclone ? &*rclone : nullptr, util::path_to_utf8(rclone_path));

    if (auto written = util::write_file_atomic(path, text); !written) {
        error(written.error());
        return exit_config;
    }

    if (remotes.empty()) {
        std::println("wrote {} (no servers yet)", shown);
        std::println("add one with:  grab server add");
        return exit_ok;
    }
    // Their connection details into the new sections, their passwords into grab's store: the
    // import (rclone.conf is never modified). What an earlier grab.conf at this path imported
    // doesn't count for this new one.
    const auto files = rclone_import::files_for(path);
    std::filesystem::remove(rclone_import::record_path(files.state_dir), ec);
    const auto applied = rclone_import::apply(files);
    if (!applied) error(applied.error());
    // The lookups as runs resolve them now that the details and the store are in: in the comments
    // and below.
    std::map<std::string, std::string, std::less<>> searches;
    if (applied) {
        if (auto env = server_ops::load_env(path)) {
            if (auto described = server_ops::describe_servers(*env); !described) error(described.error());
            for (auto& info : server_ops::list_servers(*env)) searches[info.name] = std::move(info.search);
        }
    }
    std::println("wrote {} with {} server(s) imported from rclone.conf:", shown, remotes.size());
    for (const auto& r : remotes) {
        const auto found = searches.find(section_name_for(r.name));
        std::println("  [{}]  {}", local::shown(r.name), describe_remote(r, found != searches.end() ? found->second : ""));
    }
    if (applied) {
        for (const auto& note : applied->notes) std::println("  note: [{}] {}", local::shown(note.server), local::log_visible(note.text));
        // grab's own old files deleted (or not): recorded, the note is a notice, said here with
        // the configuration's others so that it isn't said again.
        if (!applied->old_files.empty() && !applied->old_files_recorded) std::println("  note: {}", local::log_visible(applied->old_files));
        if (applied->old_files_recorded) {
            for (const auto& n : notices::take_fresh(path)) std::println("  note: {}", local::log_visible(n.text));
        }
    }
    std::println("ready: grab NAME [DEST]   (search_roots is blank = login home; narrow it with "
                 "`grab config`)");
    return exit_ok;
}

int do_config(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (const int rc = do_init(path); rc != exit_ok) return rc;
    }

    // Read only the [grab] editor key, without validating the rest: a broken config file
    // must still be openable so it can be fixed.
    std::vector<std::string> candidates;
    if (auto doc = ini::parse_file(path)) {
        if (const auto* g = doc->find("grab")) candidates.push_back(g->get("editor").value_or(""));
    }
    candidates.push_back(util::getenv_utf8("VISUAL").value_or(""));
    candidates.push_back(util::getenv_utf8("EDITOR").value_or(""));

    const auto argv = editor_command(candidates, path);
    std::println(stderr, "grab: opening {} with {}", util::path_to_utf8(path), argv.front());
    auto code = proc::run_inherit(argv);
    if (!code) {
        error(code.error());
        std::println(stderr, "hint: set `editor =` in the [grab] section, or $VISUAL / $EDITOR");
        return exit_config;
    }
    return *code;
}

// "45 s", "12 min", "3 h", "2 days".
std::string age_text(std::int64_t seconds) {
    if (seconds < 90) return std::format("{} s", seconds);
    if (seconds < 90 * 60) return std::format("{} min", (seconds + 30) / 60);
    if (seconds < 36 * 3600) return std::format("{} h", (seconds + 1800) / 3600);
    return std::format("{} days", (seconds + 43200) / 86400);
}

// The server's pool, which the download after the search uses too, so the command logs in once; a
// walk takes up to 8 of the server's connections. With -v, the way chosen is said as `said` + its
// lookup_text.
std::expected<engine::GrabSide, std::string> grab_side(const engine::Context& ctx, const Options& opts,
                                                       ssh::Pools& pools, std::string said) {
    // The command's --bind, --contimeout and --timeout too, as the download's target takes them:
    // one pool for both.
    auto target = engine::ssh_target(ctx, opts.connect);
    if (!target) return util::fail(target.error());
    // The download's budget, as download_with_grab counts it (limits.json: what refusals taught).
    const auto limits_file = learned_limits_path(opts.config.value_or(default_grab_config_path()));
    // gui.json's limits from grab 0.17 and older, while limits.json doesn't exist yet (review G195).
    // Read quietly: the download says so when gui.json can't be used.
    const auto gui = read_gui_state(limits_file.parent_path() / "gui.json");
    const auto old_limits = gui && *gui ? (*gui)->server_limits : std::map<std::string, int>{};
    // The learned limit while it applies: learned under the server's ceiling and route as they are
    // now (LIMITS.md 3.2); the download's run drops one that doesn't.
    const auto under = learned::under(ctx);
    const auto learned = budget::applies(load_limit_entry(limits_file, ctx.settings.name, old_limits), under);
    const int budget = learned ? learned->limit : under.ceiling;
    engine::GrabSide side;
    side.pool = pools.get(ctx.settings.name, *target, budget);
    side.walk_seat = [budget] { return std::min(budget, 8); };
    // The find check as the window or an earlier command left it (limits.json too).
    side.memory = engine::find_memory(limits_file, *target, [](const std::expected<void, std::string>& saved) {
        if (!saved) std::println(stderr, "grab: {}", saved.error());
    }, old_limits);
    if (opts.verbose) {
        // The route and the times once per command: a download after it shares the pool.
        std::println(stderr, "grab: {} through grab's own SSH client{}: {}", local::shown(ctx.settings.name), engine::route_text(*target),
                     engine::times_text(*target, engine::retries(ctx)));
        side.on_lookup = [&ctx, said = std::move(said)](const ssh::Lookup& way) {
            std::println(stderr, "grab: {} {}", said, engine::lookup_text(ctx, way));
        };
    }
    return side;
}

// The search, from the server's saved file list when it can answer it: the list is used while
// it is fresh, else fetched again first (and saved). Other searches go live.
std::expected<engine::SearchResult, std::string> search(const engine::Context& ctx, engine::SearchRequest req,
                                                        const Options& opts, const engine::CommandHook& trace,
                                                        ssh::Pools& pools) {
    if (!file_list::can_answer(ctx, req)) {
        auto side = grab_side(ctx, opts, pools, std::format("looking up '{}' on {}", opts.target, local::shown(ctx.settings.name)));
        if (!side) return util::fail(side.error());
        req.grab = std::move(*side);
        if (opts.verbose && is_path_target(req.target)) {
            std::println(stderr, "grab: looking up '{}' on {} with one SFTP stat", opts.target, local::shown(ctx.settings.name));
        }
        return engine::search(ctx, req, {}, trace);
    }
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch()).count();
    const auto file = file_list::path_for(file_list::dir_for(opts.config.value_or(default_grab_config_path())),
                                          ctx.settings.name);
    auto list = opts.fresh ? std::nullopt : file_list::load(file);
    if (list && list->fingerprint == file_list::fingerprint(ctx) && file_list::fresh(*list, now)) {
        if (opts.verbose) {
            std::println(stderr, "grab: searching the file list of {} ({} old, {} entries)", local::shown(ctx.settings.name),
                         age_text(now - list->fetched), list->entries.size());
        }
        return file_list::search(ctx, *list, req);
    }
    std::println(stderr, "grab: fetching the file list of {}...", local::shown(ctx.settings.name));
    auto side = grab_side(ctx, opts, pools, std::format("the file list of {} comes", local::shown(ctx.settings.name)));
    if (!side) return util::fail(side.error());
    auto fetched = file_list::fetch(ctx, now, {}, trace, *side);
    if (!fetched) return util::fail(fetched.error());
    if (!file_list::save(file, *fetched) && opts.verbose) {
        std::println(stderr, "grab: could not save the file list to {}", util::path_to_utf8(file));
    }
    return file_list::search(ctx, *fetched, req);
}

// The configuration a search or an upload runs with: grab.conf and the server's section, the
// settings' notes, and the run's own connection settings checked. The exit code when it can't
// (said).
std::expected<engine::Context, int> configure(const Options& opts) {
    const auto cfg_path = opts.config.value_or(default_grab_config_path());
    auto ctx = engine::load_context(cfg_path, opts.remote);
    if (!ctx) {
        error(ctx.error());
        std::error_code ec;
        if (!std::filesystem::exists(cfg_path, ec)) {
            std::println(stderr, "hint: run `grab --init` to create {}", util::path_to_utf8(cfg_path));
        }
        return std::unexpected(exit_config);
    }
    if (!ctx->imported.empty()) {
        std::println(stderr, "grab: moved the connection details of {} from rclone.conf into {} (one time)",
                     local::log_visible(util::join(ctx->imported, ", ")), util::path_to_utf8(cfg_path));
    }
    for (const auto& text : ctx->import_notes) note(text);
    // The settings' notices this configuration hasn't shown yet (notices.hpp); -v repeats the
    // server's. They name settings, never print a value (a proxy can hold a password).
    if (auto all = notices::for_config(cfg_path)) {
        auto fresh = notices::take_new(notices::path_in(state_dir(cfg_path)), *all);
        const auto& shown = fresh ? *fresh : *all; // unsaved: said every time rather than never
        for (const auto& n : shown) note(n.text);
        if (opts.verbose) {
            for (const auto& n : *all) {
                if (n.server == ctx->settings.name && !std::ranges::contains(shown, n)) {
                    note(n.text);
                }
            }
        }
    }
    // A bind left in an old key is refused before anything connects or any folder is made
    // (RCLONE-REPLACEMENT.md, phase 9 step 7).
    if (auto reach = engine::connect_settings(ctx->settings, opts.connect, ctx->config.defaults); !reach) {
        error(reach.error());
        return std::unexpected(exit_config);
    }
    return std::move(*ctx);
}

// `grab upload` (cli_upload.hpp); `ended`: how it ended, for --then.
int run_upload_command(const Options& opts, cli_then::RunEnd& ended) {
    auto ctx = configure(opts);
    if (!ctx) return ctx.error();
    return upload_with_grab(*ctx, opts, &ended);
}

// A download run; `ended`: how it ended, for --then.
int run(const Options& opts, cli_then::RunEnd& ended) {
    // 2. configuration -------------------------------------------------------------------
    auto ctx = configure(opts);
    if (!ctx) return ctx.error();

    // destination (cli_dest.hpp): a given DEST is checked before the search so a typo fails fast;
    // without one, picks under the server's save-to rules go to their folders, and the rest are
    // asked for after the pick, which needs a terminal.
    const bool interactive = util::stdin_is_tty();
    const DestSetup where{.dest = opts.dest,
                          .rules_file = saveto::path_for(opts.config.value_or(default_grab_config_path())),
                          .server = ctx->settings.name,
                          .interactive = interactive,
                          .dry_run = opts.dry_run};
    const auto start = dest_start(where, std::cerr);
    if (!start) return start.error() == DestStop::usage ? exit_usage : exit_config;

    // 3. resolve the remote path ---------------------------------------------------------
    engine::SearchRequest req;
    req.target = opts.target;
    req.mode = opts.mode;
    req.exact = opts.exact;
    req.depth = opts.depth;
    const engine::CommandHook trace = [&](const std::vector<std::string>& argv) {
        if (opts.verbose) std::println(stderr, "+ {}", quote::display_cmdline(argv));
    };
    // grab's own SSH connections, for the search and the download after it, so `grab -s x DEST`
    // logs in once; closed when the command ends.
    ssh::Pools pools;
    // What the search's walk is turned away teaches as a download's refusals do (LIMITS.md 3.3): a
    // limit learned is said and saved, so the download after it starts from it; with -v, every
    // refusal is said. Not saved while another grab is connected there (decision 5: the two
    // programs' mark, which the pools hold while connected); the download goes by it all the same.
    // The download's own hook takes over while it runs.
    const auto limits_file = learned_limits_path(opts.config.value_or(default_grab_config_path()));
    const auto marks = std::make_shared<limit_mark::Marks>(limit_mark::file_for(limits_file));
    pools.mark(marks);
    const auto under = learned::under(*ctx);
    const auto address = limit_mark::address(ctx->remote.host, ctx->remote.port);
    const ssh::Pools::Hooked hooked(pools, [&](const std::string& name, const ssh::Report& report) {
        const bool learned_now = report.verdict.lowered && report.verdict.lesson == budget::Lesson::confirmed;
        if (learned_now && marks->others(limit_mark::Place{.address = address, .server = name})) {
            log::write("connections", {local::shown(name), "not remembered", learned::unsaved_text(local::shown(name), report.verdict)});
            if (opts.verbose) std::println(stderr, "grab: {}", learned::unsaved_text(local::shown(name), report.verdict));
            return;
        }
        if (learned_now || opts.verbose) std::println(stderr, "grab: {}", budget::told(local::shown(name), report.refusal, report.verdict));
        if (report.verdict.lasting) std::println(stderr, "grab: {}", budget::still_text(local::shown(name), report.refusal.open));
        if (!learned_now) return;
        // gui.json's limits from grab 0.17 and older, while limits.json doesn't exist yet (grab_side).
        const auto gui = read_gui_state(limits_file.parent_path() / "gui.json");
        const auto old_limits = gui && *gui ? (*gui)->server_limits : std::map<std::string, int>{};
        // Merged with what the file holds then (LIMITS.md 3.5): never above a lower number saved meanwhile.
        const int limit = report.verdict.limit;
        const auto saved = change_limit_entry(
            limits_file, name,
            [&](const std::optional<budget::Learned>& e) { return budget::lowered(e, limit, under, learned::now()); },
            old_limits);
        if (!saved) std::println(stderr, "grab: {}", saved.error());
    });
    auto found = search(*ctx, req, opts, trace, pools);
    if (!found) {
        error(found.error());
        // A server that can't be reached: what to check (ssh::Problem).
        if (const auto pool = pools.current(ctx->settings.name)) {
            if (const auto hint = pool->take_hint(found.error()); !hint.empty()) std::println(stderr, "hint: {}", local::log_visible(hint));
        }
        return exit_lookup;
    }
    // What the lookup couldn't look at, in one line however many (review G55).
    if (const auto& notes = found->notes; !notes.empty()) {
        std::println(stderr, "grab: not searched: {}{}", local::log_visible(notes.front()),
                     notes.size() > 1 ? std::format(" (and {} more)", notes.size() - 1) : std::string());
    }

    const Query query = make_query(opts.target, opts.exact);
    // --type, --min-size, --max-size: the hits that are such files.
    const std::size_t unfiltered = found->hits.size();
    if (opts.filter.active()) {
        std::erase_if(found->hits, [&](const engine::Hit& h) { return !opts.filter.matches(h.name, h.size); });
        if (found->hits.empty() && unfiltered > 0) {
            error(unfiltered == 1 ? std::format("1 file found, but it isn't {}", opts.filter.describe())
                                  : std::format("{} files found, but none is {}", unfiltered, opts.filter.describe()));
            return exit_not_found;
        }
    }
    if (found->hits.empty()) {
        if (is_path_target(opts.target)) {
            error(std::format("no {} at '{}' on {}", mode_noun(opts.mode), opts.target,
                              ctx->remote.host));
        } else {
            error(std::format("no {} {} '{}' under {} (max depth {}) on {}", mode_noun(opts.mode),
                              query.kind == Query::Kind::words ? "matching" : "named", opts.target,
                              search_roots_value(found->roots), found->max_depth, ctx->remote.host));
        }
        return exit_not_found;
    }

    std::vector<std::string> paths;
    std::unordered_map<std::string, std::uint64_t> sizes;
    std::unordered_map<std::string, std::int64_t> modified;
    std::unordered_map<std::string, const engine::Hit*> hit_at;
    for (const auto& hit : found->hits) {
        paths.push_back(hit.path);
        if (hit.size) sizes.emplace(hit.path, *hit.size);
        if (hit.modified) modified.emplace(hit.path, *hit.modified);
        hit_at.emplace(hit.path, &hit);
    }
    PickOptions pick;
    pick.first = opts.first;
    pick.all = opts.all;
    pick.interactive = interactive;
    auto chosen = choose_matches(std::move(paths), query, pick, std::cin, std::cerr,
                                 [&](const std::string& path) {
                                     const auto it = hit_at.find(path);
                                     return it == hit_at.end() ? std::string{}
                                                               : pick_note(it->second->size, it->second->modified);
                                 });
    if (!chosen) {
        error(chosen.error());
        return exit_not_found;
    }

    // Each pick's folder: DEST, its save-to rule's, or the one asked for now (Enter = the current
    // folder).
    std::error_code cwd_ec;
    const auto going = dest_of_picks(*start, where,
                                     Picked{.paths = *chosen,
                                            .folders = opts.mode == Mode::folder,
                                            .mapping = engine::mapping(*ctx),
                                            .cwd = std::filesystem::current_path(cwd_ec)},
                                     std::cin, std::cerr);
    if (!going) return going.error() == DestStop::usage ? exit_usage : exit_config;
    if (const auto fields = rules_log(where.server, *going); !fields.empty()) log::write("download", fields);

    // 4 + 5. download each chosen item -------------------------------------------------
    const DownloadTally tally = download_with_grab(*ctx, opts, *chosen, sizes, modified, *going, pools);
    ended = cli_then::RunEnd{.reached = tally.reached,
                             .dry_run = opts.dry_run,
                             .stopped = tally.stopped || tally.pressed,
                             .quit = tally.quit,
                             .slept = false};
    if (opts.dry_run) return exit_ok;

    if (const std::size_t total = chosen->size(); total > 1) {
        std::string summary = std::format("grab: {} of {} done", tally.done, total);
        if (!tally.failed.empty()) summary += std::format("; failed: {}", util::join(tally.failed, ", "));
        if (tally.stopped) summary += "; stopped after Ctrl+C";
        if (tally.quit) summary += "; quit at the question";
        // After why the run stopped, or the failed names (a refused login ends it too).
        if (tally.not_started > 0) {
            summary += std::format("{} {} not started", tally.stopped || tally.quit ? "," : ";", tally.not_started);
        }
        std::println(stderr, "{}", summary);
    }
    return tally.code;
}

#ifndef NDEBUG
constexpr bool debug_build = true;
#else
constexpr bool debug_build = false;
#endif

// --then: the clock watched every second while the run goes on (cli_then::SleepWatch), so a PC that
// slept during it isn't put to sleep as it ends (3.15).
class RunWatch {
public:
    RunWatch()
        : thread_([this](const std::stop_token& stop) {
              std::mutex m;
              std::condition_variable_any woken;
              while (!stop.stop_requested()) {
                  watch_.step(queue_end::Clock::now());
                  std::unique_lock lock(m);
                  woken.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
              }
          }) {}
    // Stops watching: whether the PC slept during the run, the last step its end's.
    bool slept() {
        thread_.request_stop();
        if (thread_.joinable()) thread_.join();
        watch_.step(queue_end::Clock::now());
        return watch_.slept();
    }

private:
    cli_then::SleepWatch watch_;
    std::jthread thread_; // last: it starts once watch_ is made
};

// --then (AFTER-DOWNLOAD.md 3.17), after the run that ended with `code` as `ended` says (`dry_run`:
// -n itself): cli_then::after decides; -n says what would follow; a run that got to its transfers and
// wasn't stopped or quit, and the PC didn't sleep during it, waits for another grab, counts down on
// stderr (Ctrl+C cancels it) and acts. The countdown is as long as the window's Settings → Transfers
// says: `gui_json`, the configuration's gui.json (whose Keep the PC awake the run followed), read
// again as each countdown starts (after any wait for grab's window); with its Keep the PC awake, the
// PC is kept from sleeping for being idle while a countdown runs, and let go before the act.
// Only this calls the act (src/power_act.hpp), which a debug build or GRAB_NO_POWER never lets reach
// the PC. The run's exit code stays the command's.
int then_after(queue_end::Action a, int code, const cli_then::RunEnd& ended, bool dry_run, const std::filesystem::path& gui_json) {
    switch (cli_then::after(ended, dry_run)) {
    case cli_then::After::nothing: return code;
    case cli_then::After::dry_run_line: std::println(stderr, "grab: {}", cli_then::dry_run_words(a)); return code;
    case cli_then::After::slept:
        std::println(stderr, "{}", cli_then::slept_words(a));
        log::write("queue", {"run ended", std::format("exit code {}", code), "then " + std::string(queue_end::name(a))});
        log::write("queue", {"dropped", "the PC slept during the run, or its clock moved"});
        return code;
    case cli_then::After::count_down: break;
    }
    StopOnCtrlC ctrl_c; // a fresh one: the run's own is gone, and so are its presses
    const std::stop_token stop = ctrl_c.token();
    LiveLine line;
    std::mutex m;
    std::condition_variable_any woken;
    const power::BusyMark mark; // asks only: this run holds none any more
    power::KeepAwakeFor awake;  // while a countdown runs (count_down lets go before it returns)
    // Read as each countdown starts, after any wait for the window.
    const auto length = [&gui_json] {
        std::chrono::seconds setting = cli_then::countdown_setting(gui_json);
#ifndef NDEBUG
        // Live checks: a shorter countdown over the setting (AFTER-DOWNLOAD.md 3.18); release builds have none.
        setting = cli_then::countdown_length(setting, util::getenv_utf8("GRAB_TEST_COUNTDOWN"));
#endif
        return setting;
    };
    const cli_then::World world{
        .now = [] { return queue_end::Clock::now(); },
        .pause =
            [&](std::chrono::milliseconds wait) {
                std::unique_lock lock(m);
                woken.wait_for(lock, stop, wait, [] { return false; });
            },
        .stopped = [&] { return stop.stop_requested(); },
        .other_busy = [&] { return mark.other(); },
        .others_signed_in = [] { return power::others_signed_in(); },
        .line = [&](const std::string& text) { line.message(text); },
        .live = [&](const std::string& text) { line.show(text, true); },
        .finish = [&](const std::string& text) { line.finish(text); },
        .log = [](const std::vector<std::string>& fields) { log::write("queue", fields); },
        .length = length,
        .keep_awake = [&gui_json] { return cli_then::keep_awake_setting(gui_json); },
        .awake = [&awake](const std::wstring& reason) { awake.follow(reason); }};
    if (cli_then::count_down(a, code, world) != cli_then::Ended::act) return code;
    const power::Acted acted = power::act(a);
    if (const auto words = cli_then::acted_words(a, acted.seam, debug_build, acted.refused); !words.empty()) {
        std::println(stderr, "{}", words);
    }
    return code;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    update::clean_up_at_start();
#endif
    const auto args = collect_args(argc, argv);
    auto parsed = parse_args(args);
    if (!parsed) {
        error(parsed.error());
        std::print(stderr, "\n{}", usage());
        return exit_usage;
    }

    // A portable folder updated by v0.2.0's updater got grab.exe only; point at the fix.
    if (parsed->action != CliAction::help && parsed->action != CliAction::version &&
        parsed->action != CliAction::update) {
        if (auto note = update::incomplete_folder_note()) std::println(stderr, "grab: {}", *note);
    }

    if (parsed->action == CliAction::help) {
        std::print("{}", usage());
        return exit_ok;
    }
    if (parsed->action == CliAction::version) {
        std::println("grab {}", GRAB_VERSION);
        return exit_ok;
    }

    // grab's log (log.hpp): [grab]'s log keys as grab.conf holds them now, read quietly (a file
    // that can't be read is said where the command loads it for real). The run's start names the
    // command and what it was given, never the arguments as typed (nothing on the command line is
    // a secret today, and nothing here would make one so) and never TARGET, which is the search
    // words when it isn't a path (SETTINGS.md 3.9: never written): the download lines name what
    // was fetched.
    const auto& opts = parsed->opts;
    const auto cfg_path = opts.config.value_or(default_grab_config_path());
    log::set_program("cli");
    log::apply(cfg_path);
    log::on_failure([](const std::string& why) {
        if (why.empty()) return; // it works again: nothing to say here
        std::println(stderr, "grab: couldn't write its log ({}); it goes on without it", why);
    });
    const char* action = parsed->action == CliAction::init     ? "--init"
                         : parsed->action == CliAction::config ? "config"
                         : parsed->action == CliAction::update ? "update"
                         : parsed->action == CliAction::server ? "server"
                         : parsed->action == CliAction::upload ? "upload"
                                                                : "grab";
    std::vector<std::string> start{std::format("grab {}", GRAB_VERSION), action};
    if (parsed->action == CliAction::server) start.push_back(util::join(opts.server_args, " "));
    if (opts.remote) start.push_back("-r " + *opts.remote);
    for (const auto& l : opts.locals) start.push_back(l);
    if (parsed->action == CliAction::upload) start.push_back("-> " + opts.remote_dir);
    if (opts.dest) start.push_back("-> " + util::path_to_utf8(*opts.dest));
    if (opts.dry_run) start.emplace_back("-n");
    start.push_back(util::path_to_utf8(cfg_path));
    log::write("start", start);

    int code = exit_usage;
    cli_then::RunEnd ended;
    // --then a value this PC can't do: refused before any login (AFTER-DOWNLOAD.md 3.17).
    const auto refused = opts.then ? cli_then::refused(*opts.then, power::ask()) : std::nullopt;
    std::optional<RunWatch> watch;
    if (refused) {
        error(*refused);
    } else {
        if (opts.then && !opts.dry_run) watch.emplace();
        switch (parsed->action) {
        case CliAction::help:
        case CliAction::version: break; // answered above
        case CliAction::init: code = do_init(cfg_path); break;
        case CliAction::config: code = do_config(cfg_path); break;
        case CliAction::update: code = update::run(opts.check); break;
        case CliAction::server: code = run_server_command(opts); break;
        case CliAction::upload: code = run_upload_command(opts, ended); break;
        case CliAction::run: code = run(opts, ended); break;
        }
    }
    // The jump hosts' logins end now, never after their linger, and their threads are joined here,
    // not by a static destructor (JUMPHOSTS.md 3.3): before --then's countdown, which can be long.
    jump::stop_all();
    if (opts.then && !refused) {
        if (watch) ended.slept = watch->slept();
        // -n never acts, whatever the run said.
        code = then_after(*opts.then, code, ended, opts.dry_run, state_dir(cfg_path) / "gui.json");
    }
    log::write("stop", {std::format("exit code {}", code)});
    return code;
}
