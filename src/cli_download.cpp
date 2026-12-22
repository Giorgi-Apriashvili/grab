#include "cli_download.hpp"

#include "cli.hpp"
#include "cli_console.hpp"
#include "cli_dest.hpp"
#include "cli_then.hpp"
#include "conn_budget.hpp"
#include "engine.hpp"
#include "existing.hpp"
#include "fetch.hpp"
#include "folder_job.hpp"
#include "gui_state.hpp"
#include "learned_limit.hpp"
#include "limit_mark.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "process.hpp"
#include "progress_line.hpp"
#include "quote.hpp"
#include "rate.hpp"
#include "refusal.hpp"
#include "remote.hpp"
#include "saveto.hpp"
#include "schedule.hpp"
#include "space.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"
#include "verify.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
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
#include <system_error>
#include <string>
#include <utility>
#include <vector>

namespace grab {

namespace {

using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

struct Session {
    const engine::Context& ctx;
    const Options& opts;
    LiveLine& line;
    fetch::Connections& connections;
    rate::RateLimiter& limiter;
    engine::CommandHook trace; // -v
    std::stop_token stop;
    bool verify = false; // check downloads against the server's checksum
    int files_at_once = 4;                // a folder's files at once: the window's "At once"
    // "A different file is already there" (review G105): the answers given in the question before
    // fetching, for the files listed in it (remote path -> answer); one for all the rest
    // (--existing, or a capital letter); anything else is asked when it comes up.
    const std::map<std::string, existing::Choice>* answered = nullptr;
    std::optional<existing::Choice>* for_rest = nullptr;
    bool several = false; // more than one pick: the question offers "the same for the rest"
    // Files and folders through grab's own SSH client, which verifies them too.
    std::shared_ptr<ssh::Pool> pool = nullptr;
    // How its downloads name their files on this PC ([grab] name_replace, read as it starts).
    local::Mapping mapping = {};
    // What the pick's end line in grab's log says beside how it ended (log.hpp): the failure's
    // words as stderr had them, or what verifying found.
    std::string* said = nullptr;
    // Local\grab-busy and keep-awake while the picks transfer (AFTER-DOWNLOAD.md 3.12, 3.16), let go
    // while a question waits.
    cli_then::Busy* busy = nullptr;
    // The picks after this one, and whether this one's failure ends the run without them: the server
    // refused the login (ADD-SERVER.md 5.9), so each would only cost a failed login or say the same.
    std::size_t left = 0;
    bool* ends_run = nullptr;
};

// What the error of a pick that failed says besides, when the server refused its login (`r`) and the
// run ends with it: "; the other 7 files were not tried".
std::string not_tried(const Session& s, const std::optional<ssh::Refused>& r) {
    if (!refusal::ends_run(r, *s.pool)) return {};
    if (s.ends_run != nullptr) *s.ends_run = true;
    return refusal::others_not_tried(s.left, mode_noun(s.opts.mode));
}

// Under the error of a pick whose server can't be reached: what to check, once a run (Pool::take_hint).
void print_hint(const Session& s, std::string_view error) {
    if (const auto hint = s.pool->take_hint(error); !hint.empty()) std::println(stderr, "hint: {}", local::log_visible(hint));
}

// Keeps `text` for the log's end line of the pick being fetched.
void say(const Session& s, std::string text) {
    if (s.said != nullptr) *s.said = std::move(text);
}

// The existing-file question during the transfers: Local\grab-busy let go while it waits for an answer
// (decision 5: a row waiting for an answer doesn't hold the window's queue end), held again after.
std::expected<Answer, int> ask_existing(const Session& s, const std::vector<ExistingFile>& files, std::size_t count) {
    const bool held = s.busy != nullptr && s.busy->held();
    if (held) s.busy->hold(false);
    auto answer = choose_existing(s.opts, files, count, s.several);
    if (held) s.busy->hold(true);
    return answer;
}

// What a verification of download `id` needs from the session.
verify::Request verify_request(const Session& s, int id) {
    verify::Request r;
    r.ctx = &s.ctx;
    r.pool = s.pool;
    r.connections = &s.connections;
    r.server = s.ctx.settings.name;
    r.id = id;
    r.on_command = s.trace;
    return r;
}

// "name  (yours: 1.2 GiB, 2024-01-02; the server's: 1.4 GiB, 2025-03-04)"
std::string existing_line(const ExistingFile& f) {
    auto when = [](std::optional<std::int64_t> t) { return t ? ", " + util::local_date(*t) : std::string(); };
    const auto mine = existing::local_file(f.local).value_or(existing::Local{});
    if (!f.uncompared.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(f.local, ec)) {
            return std::format("{}/  (your folder; couldn't compare with the server's: {})", f.name, f.uncompared);
        }
        return std::format("{}  (yours: {}{}; couldn't compare with the server's: {})", f.name,
                           util::format_size(mine.size), when(mine.modified), f.uncompared);
    }
    return std::format("{}  (yours: {}{}; the server's: {}{})", f.name, util::format_size(mine.size), when(mine.modified),
                       util::format_size(f.size), when(f.modified));
}

// `target`: where it lands (DEST\<name>, or a numbered name when another pick has the same).
int fetch_file(const Session& s, const std::string& path, int id, std::filesystem::path target) {
    const std::string& rclone_remote = s.ctx.settings.rclone_remote;
    std::uint64_t before = 0; // fetched by an earlier run
    if (auto p = fetch::saved_progress(target, path, {}, rclone_remote)) before = p->first;

    fetch::Download d;
    d.source = fetch::Source{.rclone_remote = s.ctx.settings.rclone_remote, .path = path};
    d.server = s.ctx.settings.name;
    d.id = id;
    d.limiter = &s.limiter;
    d.on_command = s.trace;
    d.pool = s.pool;
    d.retries = engine::retries(s.ctx);
    const auto start = Clock::now();
    auto choice = [&] {
        if (const auto it = s.answered->find(path); it != s.answered->end()) return it->second;
        return s.for_rest->value_or(existing::Choice::ask);
    }();
    auto fetch_once = [&] {
        d.target = target;
        d.replace = choice == existing::Choice::replace;
        return fetch::run(d, s.connections, [&](const fetch::Progress& p) {
            s.line.show(progress::line({p.bytes, p.total, p.speed, p.eta, p.connections, {}, {}}));
        }, s.stop);
    };
    auto result = fetch_once();
    // A different file already there that the check before fetching didn't see, or one asked
    // about: the answer decides.
    while (result.outcome == fetch::Outcome::exists) {
        if (choice == existing::Choice::ask) {
            s.line.clear();
            const ExistingFile f{util::path_to_utf8(target.filename()), target, result.size,
                                 util::parse_rfc3339_seconds(result.modtime)};
            const auto answer = ask_existing(s, {f}, 1);
            if (!answer) return answer.error();
            choice = answer->choice;
            if (answer->for_all) *s.for_rest = choice;
        }
        if (choice == existing::Choice::skip) {
            fetch::discard(target, path, {}, rclone_remote); // what was fetched for it won't be used (G74)
            s.line.finish("skipped: your file is kept");
            say(s, "skipped: your file is kept");
            return 0;
        }
        if (choice == existing::Choice::keep_both) {
            // A copy an earlier run kept that already is the server's file (review G112).
            if (const auto kept = existing::kept_copy(target, result.size, util::parse_rfc3339(result.modtime))) {
                s.line.finish(std::format("already there as {}, nothing fetched", util::path_to_utf8(kept->filename())));
                say(s, "already there, nothing fetched");
                return 0;
            }
            const auto second = existing::second_copy(target);
            if (!second) {
                s.line.clear();
                std::println(stderr, "grab: error: no free name for a second copy next to {}", util::path_to_utf8(target));
                say(s, "no free name for a second copy");
                return exit_download_failed;
            }
            // What was fetched goes on under the new name, done already if it was complete (G74).
            fetch::move_partial(target, *second, path, rclone_remote);
            target = *second;
            s.line.message("grab: saving it as " + util::path_to_utf8(target.filename()));
            before = 0;
            if (auto p = fetch::saved_progress(target, path, {}, rclone_remote)) before = p->first;
        }
        result = fetch_once();
    }
    const double secs = seconds_since(start);
    if (!result.note.empty()) {
        s.line.message("grab: note: " + result.note);
        before = 0; // it started over
    }

    switch (result.outcome) {
    case fetch::Outcome::done: {
        if (result.present) {
            s.line.finish("already there, nothing fetched");
            say(s, "already there, nothing fetched");
            return 0;
        }
        std::error_code ec;
        const auto size = std::filesystem::file_size(target, ec);
        s.line.finish(progress::done(size, size - std::min(before, size), secs));
        if (!s.verify) return 0;
        const auto check_start = Clock::now();
        verify::Report checked;
        {
            const VerifyLine shown(s.line, "verifying against the server's checksum...");
            // Against the server's file as this download fetched it: its size and time.
            checked = verify::file(verify_request(s, id),
                                   verify::File{.path = path, .local = target, .size = result.size, .modtime = result.modtime},
                                   s.stop);
        }
        if (s.stop.stop_requested()) {
            s.line.finish("stopped while verifying: the file is complete, but not verified");
            say(s, "stopped while verifying: the file is complete, but not verified");
            return proc::exit_stopped;
        }
        say(s, verify::summary(checked));
        switch (checked.files.front().verdict) {
        case verify::Verdict::differs:
        case verify::Verdict::missing:
            if (checked.files.front().verdict == verify::Verdict::differs) {
                std::filesystem::remove(target, ec); // not the server's file
                s.line.clear();
                std::println(stderr, "grab: error: the download {}; it was deleted", verify::summary(checked));
            } else {
                s.line.clear();
                std::println(stderr, "grab: error: {}", verify::summary(checked));
            }
            std::println(stderr, "grab: run the same command again to download it again");
            return exit_download_failed;
        case verify::Verdict::unchecked: s.line.finish(verify::summary(checked)); return 0;
        case verify::Verdict::same: break;
        }
        s.line.finish(std::format("{} in {}", verify::summary(checked), progress::duration(seconds_since(check_start))));
        return 0;
    }
    case fetch::Outcome::stopped: {
        const auto p = fetch::saved_progress(target, path, {}, rclone_remote);
        s.line.finish(p && p->second > 0
                          ? std::format("stopped at {}%; run the same command again to continue", p->first * 100 / p->second)
                          : "stopped");
        return proc::exit_stopped;
    }
    case fetch::Outcome::failed:
    case fetch::Outcome::exists:
        break;
    }
    s.line.clear();
    std::println(stderr, "grab: error: {}{}", local::log_visible(result.error), not_tried(s, result.login_refused));
    print_hint(s, result.error);
    say(s, result.error);
    if (fetch::saved_progress(target, path, {}, rclone_remote)) {
        std::println(stderr, "grab: what was fetched is kept; run the same command again to continue");
    }
    return exit_download_failed;
}

// `into`: the folder it goes into, or with dir_is_dest its own directory (a save-to rule's own
// folder); `local_name`: the folder's name there when another pick has the server's (else empty).
int fetch_folder(const Session& s, const std::string& path, int id, const PickDest& into,
                 const std::filesystem::path& local_name) {
    folder::Tree tree;
    std::mutex m;
    folder::Job job;
    job.ctx = &s.ctx;
    job.connections = &s.connections;
    job.limiter = &s.limiter;
    job.server = s.ctx.settings.name;
    job.id = id;
    job.remote_path = path;
    job.dest = into.folder;
    job.local_name = local_name;
    job.dir_is_dest = into.dir_is_dest;
    job.files_at_once = [&s] { return s.files_at_once; }; // the window's "At once"
    job.on_command = s.trace;
    job.pool = s.pool;
    job.retries = engine::retries(s.ctx);
    job.mapping = s.mapping;
    // Its speed and time left count the bytes as they come (FolderLine).
    std::atomic<std::uint64_t> received{0};
    job.on_received = [&received](std::uint64_t n) { received += n; };

    // The folder's files and bytes between the listing and the fetching (the local checks can take
    // seconds on a big folder); the speed and time left come with FolderLine.
    const auto show_totals = [&] {
        folder::Totals t;
        int conns = 0;
        {
            std::lock_guard lock(m);
            t = folder::totals(tree);
            conns = tree.connections;
        }
        s.line.show(progress::line({.bytes = t.bytes,
                                    .total = t.total,
                                    .speed = 0,
                                    .eta = std::nullopt,
                                    .connections = conns,
                                    .files_done = t.files_done,
                                    .files = t.files}),
                    true);
    };

    const auto start = Clock::now();
    s.line.show("listing the folder...", true);
    if (auto listed = folder::list(job, tree, m, s.stop); !listed) {
        s.line.clear();
        std::println(stderr, "grab: error: {}{}", local::log_visible(listed.error()), not_tried(s, tree.login_refused));
        print_hint(s, listed.error());
        say(s, listed.error());
        return exit_download_failed;
    }
    if (s.stop.stop_requested()) {
        s.line.finish("stopped");
        return proc::exit_stopped;
    }
    {
        // Folders inside it the server wouldn't list: the rest is fetched (review G55).
        std::lock_guard lock(m);
        for (const auto& u : tree.unreadable) s.line.message("grab: couldn't read the folder " + u);
        // Files that have another file's name on Windows ("README" and "readme"), numbered (G25).
        for (const auto& f : tree.files) {
            if (f.local.empty()) continue;
            s.line.message(std::format("grab: {} is saved as \"{}\": another file of the folder has its name on Windows",
                                       f.path, util::path_to_utf8(f.local)));
        }
    }
    show_totals(); // after the notes: message() erases the line
    folder::mark_existing(job, tree, m);
    show_totals(); // the files already here, while the conflicts and the free space are checked
    // Different files already where some of the folder's go: the answer first, for this folder's
    // files as listed here, not one given for another pick (review G105).
    job.existing = s.for_rest->value_or(existing::Choice::ask);
    if (const auto found = folder::conflicts(job, tree, m); !found.empty()) {
        if (job.existing == existing::Choice::ask) {
            s.line.clear();
            const std::string folder_name = folder::shown_name(job);
            std::vector<ExistingFile> files;
            for (const auto& c : found) {
                if (files.size() == 10) break;
                files.push_back({folder_name + "/" + c.path, c.local, c.size, util::parse_rfc3339_seconds(c.modtime)});
            }
            const auto answer = ask_existing(s, files, found.size());
            if (!answer) return answer.error();
            job.existing = answer->choice;
            if (answer->for_all) *s.for_rest = answer->choice;
        }
        std::lock_guard lock(m);
        folder::apply(job.existing, found, folder::job_dir(job), tree, job.mapping);
    }
    std::uint64_t before = 0;    // on disk already: finished files, partial big ones
    std::size_t already = 0;     // files that were complete
    std::uint64_t needed = 0;    // what is left to fetch
    {
        std::lock_guard lock(m);
        const auto t = folder::totals(tree);
        before = t.bytes;
        already = t.files_done;
        needed = t.total > t.bytes ? t.total - t.bytes : 0;
    }
    // Free space, now that the folder's size is known: before fetching anything.
    if (const auto free = space::free_bytes(into.folder); free && needed > *free) {
        s.line.clear();
        std::println(stderr, "grab: error: {}", space::shortage(space::drive_of(into.folder), needed, *free));
        say(s, space::shortage(space::drive_of(into.folder), needed, *free));
        return exit_download_failed;
    }
    {
        const FolderLine shown(s.line, tree, m, s.limiter, received);
        folder::run(job, tree, m, s.stop);
    }
    // --verify: what this run fetched, against the server's checksums. Copies that differ are
    // deleted and count as failed below.
    std::string checked_text;
    if (s.verify && !s.stop.stop_requested()) {
        const auto check_start = Clock::now();
        folder::Checked checked;
        {
            VerifyLine shown(s.line, "verifying against the server's checksums...");
            auto base = verify_request(s, id);
            base.on_progress = [&shown](std::size_t done, std::size_t total) { shown.files(done, total); };
            checked = folder::verify_files(job, tree, m, std::move(base), s.stop);
        }
        if (checked.files > 0 && !s.stop.stop_requested()) {
            checked_text = std::format("{} in {}", checked.summary(), progress::duration(seconds_since(check_start)));
        }
    }

    folder::Totals t;
    folder::Outcome o;
    {
        std::lock_guard lock(m);
        t = folder::totals(tree);
        o = folder::outcome(tree);
    }
    if (s.stop.stop_requested()) {
        s.line.finish(std::format("stopped with {} of {} files done; run the same command again to continue",
                                  t.files_done, t.files));
        return proc::exit_stopped;
    }
    if (o.failed > 0) {
        // What verification found of the files that came, then the failure.
        s.line.clear();
        std::print(stderr, "{}", progress::folder_failed(folder::failed_text(o) + not_tried(s, tree.login_refused), checked_text));
        std::fflush(stderr);
        say(s, folder::failed_text(o) + (checked_text.empty() ? "" : "; " + checked_text));
        return exit_download_failed;
    }
    if (already == t.files && t.files > 0) {
        s.line.finish(std::format("already there, nothing fetched ({} file{}, {})", t.files, t.files == 1 ? "" : "s",
                                  util::format_size(t.total)));
        say(s, "already there, nothing fetched");
        return 0;
    }
    std::string text = progress::done(t.total, t.bytes - std::min(before, t.bytes), seconds_since(start), t.files);
    if (already > 0) text += std::format("; {} {} already there", already, already == 1 ? "was" : "were");
    s.line.finish(text);
    if (!checked_text.empty()) s.line.finish(checked_text);
    say(s, checked_text);
    return 0;
}

// --dry-run: what would be fetched, without writing anything. `target`: where it would land (in
// `into`, under a numbered name when `numbered`), and why there.
void describe(const Session& s, const std::string& path, std::optional<std::uint64_t> size, int id,
              const std::string& position, int budget, const std::filesystem::path& target, const PickDest& into, bool numbered) {
    const auto local = util::path_to_utf8(target);
    std::string what;
    // A folder's files saved under other names than the server's: the characters Windows can't use
    // replaced ([grab] name_replace, or the look-alikes), or numbered (another file has the name).
    std::vector<std::string> renamed;
    if (s.opts.mode == Mode::file) {
        if (size) {
            what = std::format(" ({}{})", util::format_size(*size),
                               existing::differs(target, *size, std::nullopt) ? "; a different file is there: asked first" : "");
        }
    } else {
        folder::Tree tree;
        std::mutex m;
        folder::Job job;
        job.ctx = &s.ctx;
        job.connections = &s.connections; // its walk takes them from the pool, as a download's
        job.server = s.ctx.settings.name;
        job.remote_path = path;
        job.dest = into.folder;
        job.dir_is_dest = into.dir_is_dest;
        job.mapping = s.mapping;
        if (numbered) job.local_name = target.filename();
        job.on_command = s.trace;
        job.id = id;
        job.pool = s.pool;
        if (auto listed = folder::list(job, tree, m, s.stop); !listed) {
            what = std::format(" (cannot list it: {})", listed.error());
        } else {
            folder::mark_existing(job, tree, m);
            const auto t = folder::totals(tree);
            what = std::format(" ({} file{}, {}", t.files, t.files == 1 ? "" : "s", util::format_size(t.total));
            if (t.files_done > 0) what += std::format("; {} already there", t.files_done);
            if (const auto n = std::ranges::count_if(tree.files, [](const folder::File& f) { return !f.local.empty(); }); n > 0) {
                what += std::format("; {} numbered: another file has its name on Windows", n);
            }
            if (const auto n = folder::conflicts(job, tree, m).size(); n > 0) {
                what += std::format("; {} differ{} from yours: asked first", n, n == 1 ? "s" : "");
            }
            what += ")";
            for (const auto& r : folder::renamed(tree.files, job.mapping)) {
                renamed.push_back(std::format("grab:   {} is saved as \"{}\"{}", r.path, util::path_to_utf8(r.saved),
                                              r.numbered ? ": another file of the folder has its name on Windows" : ""));
            }
        }
    }
    const std::string why = why_text(into); // a save-to rule's, or none in a run by rules
    std::println(stderr, "grab: would fetch {}{} {}{}  ->  {}  ({}up to {} connections)", mode_noun(s.opts.mode), position,
                 remote_spec(local::shown(s.ctx.settings.rclone_remote), path), what, local, why.empty() ? std::string() : why + "; ", budget);
    for (const auto& line : renamed) std::println(stderr, "{}", line);
}

} // namespace

std::expected<Answer, int> choose_existing(const Options& opts, const std::vector<ExistingFile>& files,
                                         std::size_t count, bool offer_all) {
    if (opts.existing) return Answer{.choice = *opts.existing, .for_all = true};
    const bool unsure = std::ranges::any_of(files, [](const ExistingFile& f) { return !f.uncompared.empty(); });
    std::println(stderr, "grab: {} already there {} from the server's:",
                 count == 1 ? std::string("1 file") : std::format("{} files", count),
                 unsure ? "may differ" : count == 1 ? "differs" : "differ");
    for (const auto& f : files) {
        std::println(stderr, "  {}", existing_line(f));
        if (!f.folder.empty()) std::println(stderr, "    in {}", f.folder); // the picks go to several folders
    }
    if (count > files.size()) std::println(stderr, "  ... and {} more", count - files.size());
    if (!util::stdin_is_tty()) {
        std::println(stderr, "grab: error: nothing was replaced; to say what to do without being asked, add --existing "
                             "replace, both or skip");
        return std::unexpected(exit_download_failed);
    }
    for (;;) {
        std::print(stderr, "[r]eplace, [k]eep both, [s]kip, [q]uit{}",
                   offer_all ? " (R, K, S: the same for the rest): " : ": ");
        std::string line;
        if (!std::getline(std::cin, line)) return std::unexpected(exit_aborted);
        const std::string typed(util::trim(line));
        // A capital letter answers every later question of this run too.
        if (offer_all && typed == "R") return Answer{.choice = existing::Choice::replace, .for_all = true};
        if (offer_all && typed == "K") return Answer{.choice = existing::Choice::keep_both, .for_all = true};
        if (offer_all && typed == "S") return Answer{.choice = existing::Choice::skip, .for_all = true};
        const auto answer = util::to_lower(typed);
        if (answer == "r" || answer == "replace") return Answer{.choice = existing::Choice::replace};
        if (answer == "k" || answer == "keep both" || answer == "both") {
            return Answer{.choice = existing::Choice::keep_both};
        }
        if (answer == "s" || answer == "skip") return Answer{.choice = existing::Choice::skip};
        if (answer == "q" || answer == "quit") return std::unexpected(exit_aborted);
    }
}

DownloadTally download_with_grab(const engine::Context& ctx, const Options& opts, const std::vector<std::string>& paths,
                                 const std::unordered_map<std::string, std::uint64_t>& sizes,
                                 const std::unordered_map<std::string, std::int64_t>& modified,
                                 const std::vector<PickDest>& into, ssh::Pools& pools, const std::wstring& busy_name) {
    LiveLine line;
    const std::string& server = ctx.settings.name;
    const auto config = opts.config.value_or(default_grab_config_path());
    const auto gui = window_settings(state_dir(config) / "gui.json");
    DownloadTally tally;
    // The command's --bind, --contimeout and --timeout apply to grab's connections.
    auto target = engine::ssh_target(ctx, opts.connect);
    if (!target) {
        std::println(stderr, "grab: {}", local::log_visible(target.error()));
        tally.code = exit_download_failed;
        tally.failed = paths;
        return tally;
    }
    // The connection limit learned from refusals, by the window or an earlier command, and a try
    // at one more when one is due (LIMITS.md 3.4); what this run learns is saved there too (review
    // G195), merged with what the file holds then. No try on a pool the search before was turned
    // away on: it may still pause its logins, or log in one at a time. Neither saved nor tried while
    // another grab is connected there (decision 5: the two programs' mark).
    const auto marks = pools.marks();
    const auto place = std::make_shared<const limit_mark::Place>(
        limit_mark::Place{.address = limit_mark::address(ctx.remote.host, ctx.remote.port), .server = server});
    learned::Run run({.file = learned_limits_path(config),
                      .server = server,
                      .under = learned::under(ctx),
                      .written = ctx.settings.max_connections.has_value(),
                      .now = learned::now(),
                      .may_try = pools.usage(server).refusals == 0,
                      .dry_run = opts.dry_run,
                      .shared = [marks, place] { return marks && marks->others(*place); }},
                     gui.server_limits);
    fetch::Connections connections;
    // What the server's pool is turned away (LIMITS.md 3.3): the connections count it and follow a
    // limit learned, which the run saves; said once when a limit is learned, and each time with -v
    // (a try turned away too); once after 5 minutes of refusals beside working connections. Not
    // saved while another grab is connected there: said with -v. The hook before (the search's) is
    // back when the run ends.
    const ssh::Pools::Hooked hooked(pools, [&](const std::string& name, const ssh::Report& report) {
        connections.refused(name, report.verdict);
        if (name == server && !run.refused(report.verdict, learned::now())) {
            if (opts.verbose) line.message("grab: " + learned::unsaved_text(local::shown(name), report.verdict));
        } else if ((report.verdict.lowered && report.verdict.lesson == budget::Lesson::confirmed) || opts.verbose) {
            line.message("grab: " + budget::told(local::shown(name), report.refusal, report.verdict));
        }
        if (report.verdict.lasting) line.message("grab: " + budget::still_text(local::shown(name), report.refusal.open));
        for (const auto& why : run.take_errors()) line.message("grab: " + why);
    });
    for (const auto& why : run.take_errors()) std::println(stderr, "grab: {}", local::log_visible(why));
    int budget = run.budget();
    // A limit the search before learned but didn't save (another grab connected there) holds for
    // this run too: its pool went by it already.
    if (const auto searched = pools.current(server); searched && pools.usage(server).refusals > 0) {
        budget = std::min(budget, searched->limit());
    }
    connections.configure(server, budget);
    rate::RateLimiter limiter;
    if (opts.limit) limiter.set_rate(*opts.limit);
    // Without --limit, the speed schedule set in grab's window decides, also mid-download: its
    // download speeds (↓).
    const auto rules = opts.limit ? std::vector<schedule::Rule>{} : gui.speed_schedule;
    if (auto note = schedule_note(rules, schedule::local_now(), schedule::Dir::down)) {
        std::println(stderr, "grab: {}", *note);
    }
    std::optional<ScheduleFollower> follower;
    if (!opts.dry_run && schedule::limits(rules, schedule::Dir::down)) {
        follower.emplace(rules, schedule::Dir::down, limiter, line);
    }
    const bool verify = opts.verify.value_or(gui.verify_downloads);
    if (verify) {
        std::println(stderr, "grab: downloads are checked against the server's checksum afterwards{}",
                     opts.verify ? "" : " (the window's setting; --no-verify skips it)");
    }

    StopOnCtrlC ctrl_c;
    std::map<std::string, existing::Choice> answered;
    std::optional<existing::Choice> for_rest = opts.existing;
    std::string logged; // of the pick being fetched, for the log's end line
    // Local\grab-busy while the picks download (AFTER-DOWNLOAD.md 3.12), held from the loop below: the
    // window's queue end waits for this run, as this run's --then waits for the window's. With the
    // window's Keep awake, the PC doesn't sleep for being idle meanwhile (3.16).
    cli_then::Busy busy(gui.keep_awake, busy_name);
    Session s{.ctx = ctx,
              .opts = opts,
              .line = line,
              .connections = connections,
              .limiter = limiter,
              .trace = {},
              .stop = ctrl_c.token(),
              .verify = verify,
              .files_at_once = std::clamp(gui.parallel, min_parallel, max_parallel),
              .answered = &answered,
              .for_rest = &for_rest,
              .several = paths.size() > 1,
              .pool = nullptr,
              .mapping = engine::mapping(ctx),
              .said = &logged,
              .busy = &busy,
              .left = 0,
              .ends_run = nullptr};
    bool ends_run = false; // a pick met a refused login: those after it aren't tried
    s.ends_run = &ends_run;
    if (opts.verbose) {
        s.trace = [&line](const std::vector<std::string>& argv) { line.message("+ " + quote::display_cmdline(argv)); };
        std::println(stderr, "grab: {}", local::log_visible(run.start_text()));
    }

    // The route and the times once per command: a search or file list before this said them on
    // the pool it made (main.cpp's grab_side).
    const bool said = pools.has(server, *target);
    s.pool = pools.get(server, *target, budget);
    if (run.trying()) s.pool->probe(*run.trying());
    const auto pool_before = s.pool->usage();
    if (opts.verbose && !said) {
        std::println(stderr, "grab: {} through grab's own SSH client{}: {}", local::shown(server),
                     local::log_visible(engine::route_text(*target)), engine::times_text(*target, engine::retries(ctx)));
    }
    // The run's end, however it ends: a try's verdict, or its claim given back; and full use (every
    // connection in use with more wanted, the pool with its whole limit logged in, nothing turned
    // away) for the next run's try (LIMITS.md 3.4).
    auto end_run = [&] {
        const bool full = tally.done > 0 && connections.full_uses(server) > 0 && connections.refusals(server) == 0 &&
                          s.pool->usage().full_since(pool_before);
        for (const auto& text : run.finish(s.pool->probing(), full, learned::now())) {
            if (opts.verbose) std::println(stderr, "grab: {}", local::log_visible(text));
        }
        for (const auto& why : run.take_errors()) std::println(stderr, "grab: {}", local::log_visible(why));
    };
    const std::size_t total = std::min(paths.size(), into.size()); // one folder per pick
    // Where each lands in its folder, numbered when another pick lands there too.
    std::vector<existing::Into> places;
    std::vector<std::filesystem::path> folders;
    for (std::size_t i = 0; i < total; ++i) {
        places.push_back(existing::Into{.folder = into[i].folder, .dir_is_dest = into[i].dir_is_dest});
        folders.push_back(into[i].folder);
    }
    const auto targets = existing::pick_targets(places, paths, opts.mode == Mode::folder, s.mapping);
    // The picks go to more than one folder (save-to rules): the question says each file's.
    const bool several_folders = saveto::several_folders(folders);
    // A picked file's size and time (nanoseconds), when the pick list had them.
    auto known = [&](const std::string& path) -> std::optional<std::pair<std::uint64_t, std::optional<std::int64_t>>> {
        const auto size = sizes.find(path);
        if (size == sizes.end()) return std::nullopt;
        const auto when = modified.find(path);
        return std::pair{size->second, when == modified.end() ? std::nullopt : std::optional(when->second * 1'000'000'000)};
    };
    // Different files already where picked files go: one question for all of them, before
    // fetching any (a folder asks once it is listed). The answer goes for the files listed.
    if (!opts.dry_run && opts.mode == Mode::file && !for_rest) {
        std::vector<ExistingFile> found;
        std::vector<std::string> listed;
        for (std::size_t i = 0; i < total; ++i) {
            const auto k = known(paths[i]);
            if (!k || !existing::differs(targets[i], k->first, k->second)) continue;
            listed.push_back(paths[i]);
            if (listed.size() <= 10) {
                const auto seconds = k->second ? std::optional(*k->second / 1'000'000'000) : std::nullopt;
                found.push_back({.name = util::path_to_utf8(targets[i].filename()),
                                 .local = targets[i],
                                 .size = k->first,
                                 .modified = seconds,
                                 .uncompared = {},
                                 .folder = several_folders ? util::path_to_utf8(targets[i].parent_path()) : std::string()});
            }
        }
        if (!listed.empty()) {
            const auto answer = choose_existing(opts, found, listed.size(), total > listed.size());
            if (!answer) {
                tally.code = answer.error();
                tally.failed = paths;
                end_run();
                return tally;
            }
            for (const auto& path : listed) answered[path] = answer->choice;
            if (answer->for_all) for_rest = answer->choice;
        }
    }
    // Free space for the files picked, all together on each drive they go to, before fetching any
    // (a folder checks once it is listed). Files to be skipped don't count (review G113).
    if (!opts.dry_run && opts.mode == Mode::file) {
        std::vector<space::Need> needs;
        for (std::size_t i = 0; i < total; ++i) {
            const auto k = known(paths[i]);
            if (!k) continue;
            const auto it = answered.find(paths[i]);
            const auto choice = it != answered.end() ? it->second : for_rest.value_or(existing::Choice::ask);
            if (choice == existing::Choice::skip && existing::differs(targets[i], k->first, k->second)) continue;
            needs.push_back(space::Need{.folder = into[i].folder, .bytes = space::still_needed(targets[i], paths[i], k->first), .partial = false});
        }
        if (const auto shorts = space::short_drives(space::Needs{.picks = needs, .queued = {}}, space::real_disk()); !shorts.empty()) {
            for (const auto& drive : shorts) std::println(stderr, "grab: error: {}", space::shortage(drive.drive, drive.need, drive.free));
            tally.code = exit_download_failed;
            tally.failed = paths;
            end_run();
            return tally;
        }
    }
    tally.reached = true;
    if (!opts.dry_run) busy.hold(true);
    for (std::size_t i = 0; i < total; ++i) {
        const std::string& path = paths[i];
        const int id = static_cast<int>(i) + 1;
        const std::string position = total > 1 ? std::format(" {}/{}", i + 1, total) : "";
        // Another pick has its name: a numbered one instead (pick_targets). A save-to rule's own
        // folder goes into the rule's folder itself.
        const PickDest& d = into[i];
        const bool own = opts.mode == Mode::folder && d.dir_is_dest;
        const bool renamed = !own && targets[i] != d.folder.lexically_normal() / local::relative(remote_basename(path), s.mapping);
        if (opts.dry_run) {
            const auto it = sizes.find(path);
            describe(s, path, it == sizes.end() ? std::nullopt : std::optional(it->second), id, position, budget,
                     targets[i], d, renamed);
            continue;
        }
        std::println(stderr, "grab: {}{} {}  ->  {}{}", mode_noun(opts.mode), position,
                     remote_spec(local::shown(ctx.settings.rclone_remote), path), util::path_to_utf8(targets[i]),
                     renamed ? "  (another pick has that name)" : "");
        // The log (log.hpp): the transfer's start and its end, by the server, the path and where it
        // went; then its time and, when there is something to say, the words of a failure as
        // stderr had them or what verifying found. [q]uit at a question is "quit", not a failure.
        // The save-to rule that chose its folder, as the window's line names it.
        if (d.rule.empty()) log::write("download", {"start", local::shown(server), path, util::path_to_utf8(targets[i])});
        else log::write("download", {"start", local::shown(server), path, util::path_to_utf8(targets[i]), "rule=" + d.rule});
        logged.clear();
        s.left = total - i - 1;
        const auto started = std::chrono::steady_clock::now();
        const int code = opts.mode == Mode::file
                             ? fetch_file(s, path, id, targets[i])
                             : fetch_folder(s, path, id, d, renamed ? targets[i].filename() : std::filesystem::path());
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        std::vector<std::string> ended{code == 0                    ? "done"
                                       : code == proc::exit_stopped ? "stopped"
                                       : code == exit_aborted       ? "quit"
                                                                    : "failed",
                                       server, path, std::format("{:.1f} s", static_cast<double>(took.count()) / 1000)};
        if (!logged.empty()) ended.push_back(logged);
        log::write("download", ended);
        if (code == 0) {
            ++tally.done;
            continue;
        }
        if (tally.code == 0) tally.code = code;
        tally.failed.push_back(path);
        // Ctrl+C, or [q]uit at a question: the picks after it don't start (review G106). Nor after a
        // refused login (said with the error).
        if (code == proc::exit_stopped || code == exit_aborted || ends_run) {
            tally.stopped = code == proc::exit_stopped;
            tally.quit = code == exit_aborted;
            tally.not_started = total - i - 1;
            break;
        }
    }
    tally.code = cli_then::exit_code(tally.code, tally.stopped);
    end_run();
    tally.pressed = ctrl_c.token().stop_requested();
    return tally;
}

} // namespace grab
