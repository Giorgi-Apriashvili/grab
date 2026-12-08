#include "cli.hpp"

#include "queue_end.hpp"
#include "rate.hpp"
#include "server_conf.hpp"
#include "ssh_target.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string_view>

#ifndef GRAB_VERSION
#define GRAB_VERSION "dev"
#endif

namespace grab {

std::string usage() {
    return R"(grab )" GRAB_VERSION R"( - fetch a file or folder from a Linux server by name

Usage:
  grab [-s|--file | -f|--folder] TARGET [DEST] [options]
  grab upload LOCAL... [-r SERVER] REMOTE_DIR [options]
  grab config [-c PATH]
  grab server [list | add [NAME] | edit NAME | test NAME | trust NAME | remove NAME |
               forget-limit NAME]
  grab update [--check]
  grab --init | --help | --version

TARGET is searched for under the remote's search_roots. By default every word must appear
in the name, ignoring case, in any order: `grab "lioness s03e08" E:\TV`. A TARGET with
* ? or [ is a glob (case-insensitive); --exact matches the whole name exactly. A TARGET
containing '/' is a remote path (absolute, or relative to the login home), checked as-is.
Without -s or -f, grab looks for files. With several matches you pick from a numbered
list: 3, 1-5,8, a = all, Enter = 1.
DEST is the local parent directory: each item is written as DEST\<name>, created if needed.
Without DEST, a pick inside a server folder that has a save-to rule (made in grab's window)
goes to the rule's folder on this PC, below it in the server's subfolders: with the rule
downloads/tv -> E:\Series, downloads/tv/Show/ep.mkv lands as E:\Series\Show\ep.mkv. grab
asks where the other picks go after you have picked (Enter = the current directory); with
no console to ask on, it stops when one has no rule. A DEST always wins over the rules:
`grab NAME .` saves into the current directory.
`grab config`, `grab update`, `grab server` and `grab upload` are commands; to search for a
file or folder named that, use -s or -f (grab -f upload).

`grab upload` sends files and folders from this PC into REMOTE_DIR, a folder on the server
that must exist (absolute, or relative to the login home; . is the login home):
`grab upload E:\Photos\holiday -r Main /srv/photos`. A folder goes in as a folder of its name,
merged into one that is there already. * and ? in the last part of a LOCAL pick the names that
match (E:\Photos\*.jpg). A file already on the server is asked about (--existing), one that is
the same (size, time) is skipped unless --existing is replace. Each file takes its name only
when complete; Ctrl+C keeps what was sent, and the same command again continues (under
replace: with --existing different).

Commands:
  config               open grab.conf in your editor: [grab] editor, then $VISUAL, then
                       $EDITOR, else notepad. The file is created from the example if missing.
  server list          the configured servers: login, how it logs in, whether a password is
                       saved, lookup method, whether its host key is pinned, the proxy or
                       jump host it goes through, the servers that go through it, a
                       connection limit grab learned, its save-to rules, and why grab
                       doesn't connect to one it can't use
  server add [NAME]    set up a server step by step (host, login, proxy or jump host, host
                       key, search roots); writes grab.conf (passwords to grab's encrypted
                       store), then tests it. A proxy is SOCKS5 or HTTP, with or without a
                       user name; grab never goes around it, and the proxy looks up the
                       server's name. A jump host is another saved server, trusted first:
                       grab logs in to it and connects onward from there, never directly
  server edit NAME     the same questions, the current answers as defaults; Enter keeps the
                       saved password while user, host and port stay the same, and the
                       proxy's while the proxy and its user stay the same. A server others
                       go through can be made a jump host only (kept out of searches and
                       downloads)
  server test NAME     log in as downloads, searches and verification do (through its proxy
                       or jump host), and list its home; a jump host only: the login alone
  server trust NAME    fetch (through its proxy or jump host), confirm and pin a server's
                       host key
  server remove NAME   delete a server from grab.conf, its saved password and host keys; the
                       servers going through it are named first (refused until edited)
  server forget-limit NAME
                       forget the connection limit grab learned for a server from its
                       refusals, so the next run uses its max_connections (or automatic) again
  upload LOCAL... REMOTE_DIR
                       send files and folders to the server folder REMOTE_DIR (see above)
  update               install the latest GitHub release over this copy (Windows), after
                       verifying its SHA-256; --check only reports whether one is available.

Options:
  -s, --file           TARGET is a file (default)
  -f, --folder         TARGET is a folder
  -r, --remote NAME    grab.conf section to use (default: [grab] default_remote)
  -c, --config PATH    grab.conf path (default: %APPDATA%\grab\grab.conf or $GRAB_CONFIG)
      --depth N        override max_depth for this run
      --limit RATE     cap the download speed (grab upload: the upload speed): 5M, 800K, 2.5
                       (a bare number is MiB/s), or off. Without --limit, the speed schedule
                       set in grab's window applies
      --first          take the best match instead of asking
      --all            take every match instead of asking
      --exact          match TARGET as a whole name or glob, case-sensitive
      --type KINDS     only files of these kinds, comma-separated: video, audio, image, text,
                       document, archive, program, disc, other (e.g. --type video,audio)
      --min-size SIZE  only files at least this big: 700M, 1.5G, 20GiB (a bare number is MiB)
      --max-size SIZE  only files at most this big
      --fresh          fetch the server's file list now instead of using a saved one
      --verify         check each download (or upload) against the server's checksum (MD5)
      --no-verify      afterwards, or don't. Without either, the setting in grab's window
                       applies (off at first)
      --unpack         unpack the archives a download brings (rar, zip, 7z) once all their
      --no-unpack      parts are in, or don't. Without either, the setting in grab's window
                       applies (off at first), and so does what happens to the archives
                       afterwards (kept at first)
      --existing WHAT  a different file already where a download goes (another size, or
                       older than the server's), or where an unpacked file goes: replace
                       it, both (keep yours and save the new one as "name (2).ext") or skip
                       it. Without it grab asks first, or stops when there is no console to
                       ask on (an unpack skips those files then). grab upload: a file
                       already on the server: ask, replace, different (replace it if it
                       differs), newer (if yours is newer), skip or both; without it the
                       window's setting (Ask at first)
      --bind ADDRESS   connect from this local address, over the server's bind; a blank one
                       (--bind=) connects from any address this time
      --contimeout TIME
                       the time to reach the server (30s, 1m30s, or off), over its
                       connect_timeout
      --timeout TIME   the longest wait for the server once connected (1s to 24h), over its
                       io_timeout
      --then WHAT      sleep, hibernate or shutdown: what the PC does once the downloads (or
                       uploads) and their unpacking are over, after a 60 s countdown that
                       Ctrl+C cancels. It waits while grab's window is busy, and goes ahead
                       after a failure too; never after -n, Ctrl+C or a quit at a question
  -n, --dry-run        resolve the target and show what would be fetched, transfer nothing
                       (grab upload: what would go where, and what is there already; nothing
                       is written on the server or here)
  -v, --verbose        say how grab connects and searches, and the settings' notes again
      --init           write grab.conf to the config path if absent, with the sftp remotes of
                       the standard rclone.conf as servers (rclone.conf is only read)
  -h, --help           show this help
      --version        show version
  --                   end of the options: what follows is TARGET and DEST, even when it
                       starts with - (grab -- -notes.txt E:\Docs)

Searches use a saved list of the server's files when it is under 15 minutes old (instant);
otherwise grab fetches a new list first. Path targets and searches for dot-names go live.
Downloads run over several connections at once and survive interruptions: Ctrl+C keeps
what is on disk, and the same command later continues from there. A file or folder file
already on disk (same size, not older than the server's) is not fetched again.

With --unpack (or the window's setting), the archive sets the downloads bring are unpacked
once all their parts are in, each set after the pick that completed it, and only what this
run downloaded: archives that were already there are left alone. The files go beside the
archive, or for a lone archive of several things into a folder of its name. When an
archive's files would land on different files already there, --existing says what to do;
otherwise grab asks once per set (with no console to ask on, they are skipped). An archive
that needs a password is left as it is. An unpack cut short by Ctrl+C, or one that failed,
is not redone by the same command (its archives are then already there): use Unpack in
grab's window.

Exit codes: 0 ok (an upload: also nothing to send), 1 usage, 2 config, 3 target not found /
pick aborted / quit at a question (upload: a LOCAL or REMOTE_DIR not found), 4 remote
lookup (search or file list) failed, 5 update failed, 6 download or upload failed (also a
server that refuses writing), 7 the downloads went well but an unpack failed, 130 stopped
by Ctrl+C.
)";
}

namespace {

[[nodiscard]] std::expected<int, std::string> parse_positive_int(std::string_view text,
                                                                  std::string_view what) {
    int value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size() || value < 0) {
        return util::failf("{} must be a non-negative integer, got '{}'", what, text);
    }
    return value;
}

// The long options that take no value.
constexpr auto switches = std::to_array<std::string_view>({"--file", "--folder", "--verify", "--no-verify", "--unpack",
                                                           "--no-unpack", "--first", "--all", "--exact", "--fresh",
                                                           "--dry-run", "--verbose", "--check", "--init", "--help",
                                                           "--version"});

// The search's options, which `grab upload` doesn't take.
constexpr auto search_options = std::to_array<std::string_view>({"-s", "--file", "-f", "--folder", "--depth", "--first",
                                                                 "--all", "--exact", "--type", "--min-size", "--max-size",
                                                                 "--fresh"});

// Whether a REMOTE_DIR as typed is a folder on this PC instead ("E:\photos", "\\nas\share").
bool looks_local(std::string_view dir) {
    const bool drive = dir.size() >= 2 && dir[1] == ':' && ((dir[0] >= 'A' && dir[0] <= 'Z') || (dir[0] >= 'a' && dir[0] <= 'z'));
    return drive || dir.starts_with("\\\\");
}

// rclone's flags that grab 0.20 passed on after `--` (and its help named), which a script may
// still put there: never taken for TARGET or DEST in this grab (RCLONE-REPLACEMENT.md, phase 9
// step 8). --bind, --contimeout and --timeout are grab's own options now.
constexpr auto connect_options = std::to_array<std::string_view>({"--bind", "--contimeout", "--timeout"});
constexpr auto old_rclone_flags = std::to_array<std::string_view>(
    {"--bwlimit", "--tpslimit", "--tpslimit-burst", "--transfers", "--checkers", "--low-level-retries", "--retries",
     "--buffer-size", "--multi-thread-streams", "--multi-thread-cutoff", "--multi-thread-chunk-size",
     "--multi-thread-write-buffer-size", "--dscp", "--user-agent", "--ca-cert", "--client-cert", "--client-key",
     "--no-check-certificate", "--password-command", "--progress", "--stats"});

// Why the word at `at` of `words` (each after `--`) can't be TARGET or DEST: the flag grab 0.20
// passed on to rclone that it is, with what to write instead; nullopt for any other word.
std::optional<std::string> old_flag(std::span<const std::string> words, std::size_t at) {
    const std::string& word = words[at];
    const std::string_view name = std::string_view(word).substr(0, word.find('='));
    if (std::ranges::contains(connect_options, name)) {
        // Its value as it came, or what it takes.
        std::string value = name.size() < word.size() ? word.substr(name.size() + 1)
                            : at + 1 < words.size()  ? words[at + 1]
                                                     : std::string(name == "--bind" ? "ADDRESS" : "TIME");
        if (value.empty() || value.find_first_of(" \t\"") != std::string::npos) value = "\"" + value + "\"";
        return std::format("{} after -- is an option of grab's now: write {} {} before --", name, name, value);
    }
    if (name == "--dry-run") return "--dry-run after -- is an option of grab's: write it (or -n) before --";
    if (name.starts_with("--sftp-") || std::ranges::contains(old_rclone_flags, name)) {
        return std::format("{} after -- was a flag for rclone, which this grab doesn't have; leave it out (after --, "
                           "grab takes only TARGET and DEST)",
                           name);
    }
    return std::nullopt;
}

// The command as its refusals name it: "--init", "config", "update", "server", "upload".
std::string_view command_word(CliAction action) {
    switch (action) {
    case CliAction::init: return "--init";
    case CliAction::config: return "config";
    case CliAction::update: return "update";
    case CliAction::server: return "server";
    case CliAction::upload: return "upload";
    case CliAction::run:
    case CliAction::help:
    case CliAction::version: break;
    }
    return "grab";
}

// A --bind, --contimeout or --timeout value into `into`, or why it can't be one.
std::expected<void, std::string> take_connect(std::string_view name, std::string_view value, ConnectOptions& into) {
    value = util::trim(value);
    if (name == "--bind") {
        // A blank one: no bind for this run, whatever the server's.
        if (value.starts_with('-')) return util::failf("--bind {}: the address can't start with -", value);
        if (!value.empty()) {
            if (auto bad = server_conf::check_host(value)) return util::failf("--bind {}: {}", value, *bad);
        }
        into.bind = std::string(value);
        return {};
    }
    const auto time = ssh::parse_duration(value);
    if (name == "--contimeout") {
        if (!time) return util::failf("--contimeout {}: not a time grab can read (such as 30s, 1m30s or off)", value);
        into.connect_timeout = *time;
        return {};
    }
    // No limit would leave a stalled read waiting for ever: Cancel and Ctrl+C couldn't end it.
    if (!time || *time < min_io_timeout || *time > max_io_timeout) {
        return util::failf("--timeout {}: grab takes a time from 1s to 24h (such as 30s or 1m30s; with none, a stalled "
                           "download couldn't be cancelled)",
                           value);
    }
    into.io_timeout = *time;
    return {};
}

} // namespace

std::expected<CliResult, std::string> parse_args(std::span<const std::string> args) {
    CliResult result;
    std::optional<Mode> mode;
    std::vector<std::string> positionals;
    std::optional<std::size_t> ended; // `--` came before positionals[*ended]
    bool rclone_copy = false;         // --rclone, which is gone
    bool connect_given = false;       // --bind, --contimeout or --timeout
    std::optional<std::string_view> unpack_given; // --unpack or --no-unpack, as given

    // `grab config`, `grab update`, `grab server` and `grab upload` are subcommands only as the
    // first argument, so a file or folder literally named so is still found with a mode flag
    // first (`grab -f upload`).
    std::size_t start = 0;
    if (!args.empty() && args[0] == "config") {
        result.action = CliAction::config;
        start = 1;
    } else if (!args.empty() && args[0] == "update") {
        result.action = CliAction::update;
        start = 1;
    } else if (!args.empty() && args[0] == "server") {
        result.action = CliAction::server;
        start = 1;
    } else if (!args.empty() && args[0] == "upload") {
        result.action = CliAction::upload;
        start = 1;
    }
    const bool uploading = result.action == CliAction::upload;
    // What `grab upload` doesn't take, as given (refused below, never ignored).
    std::vector<std::string_view> search_only;

    for (std::size_t i = start; i < args.size(); ++i) {
        const std::string& a = args[i];

        // The end of the options (G117): the rest is TARGET and DEST, checked below.
        if (ended) {
            positionals.push_back(a);
            continue;
        }
        if (a == "--") {
            ended = positionals.size();
            continue;
        }

        // Support --opt=value as well as --opt value.
        std::string_view name = a;
        std::optional<std::string> inline_value;
        if (a.starts_with("--")) {
            if (const auto eq = a.find('='); eq != std::string::npos) {
                name = std::string_view(a).substr(0, eq);
                inline_value = a.substr(eq + 1);
            }
        }

        auto take_value = [&]() -> std::expected<std::string, std::string> {
            if (inline_value) return *inline_value;
            if (i + 1 >= args.size()) return util::failf("option {} requires a value", name);
            return args[++i];
        };
        // A switch takes no value: `--verify=false` turned verification on, `--all=no` took every
        // match (review G108).
        if (inline_value && std::ranges::contains(switches, name)) {
            return util::failf("option {} takes no value{}", name,
                               name == "--verify" ? " (--no-verify turns verification off)" : "");
        }
        if (uploading && std::ranges::contains(search_options, name)) search_only.push_back(name);

        if (name == "-s" || name == "--file" || name == "-f" || name == "--folder") {
            const Mode m = (name == "-s" || name == "--file") ? Mode::file : Mode::folder;
            if (mode && *mode != m) return util::fail("-s/--file and -f/--folder are mutually exclusive");
            mode = m;
        } else if (name == "-r" || name == "--remote") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            result.opts.remote = *v;
        } else if (name == "-c" || name == "--config") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            result.opts.config = util::path_from_utf8(*v);
        } else if (name == "--depth") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            auto n = parse_positive_int(*v, "--depth");
            if (!n) return util::fail(n.error());
            result.opts.depth = *n;
        } else if (name == "--limit") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            auto bytes = *v == "off" || *v == "0" ? std::optional<std::uint64_t>(0) : rate::parse_rate(*v);
            if (!bytes) return util::failf("--limit takes a rate like 5M, 800K or 2.5 (MiB/s), or off; got '{}'", *v);
            result.opts.limit = *bytes;
        } else if (name == "--verify" || name == "--no-verify") {
            result.opts.verify = name == "--verify";
        } else if (name == "--unpack" || name == "--no-unpack") {
            result.opts.unpack = name == "--unpack";
            unpack_given = name;
        } else if (name == "--then") {
            // What the PC does once the run is over (AFTER-DOWNLOAD.md 3.17): no Close grab, which the
            // command does by itself, and no Do nothing, which is leaving --then out.
            auto v = take_value();
            if (!v) return util::fail(v.error());
            const auto action = queue_end::parse(util::to_lower(util::trim(*v)));
            if (!action || *action == queue_end::Action::none || *action == queue_end::Action::close) {
                return util::failf("--then takes sleep, hibernate or shutdown; got '{}'", *v);
            }
            result.opts.then = *action;
        } else if (name == "--type") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            std::string_view list = *v;
            while (!list.empty()) {
                const auto comma = list.find(',');
                const auto part = util::trim(list.substr(0, comma));
                list.remove_prefix(comma == std::string_view::npos ? list.size() : comma + 1);
                if (part.empty()) continue;
                const auto kind = file_type::parse(part);
                if (!kind) return util::failf("--type takes {}; got '{}'", file_type::names(), part);
                auto& kinds = result.opts.filter.kinds;
                if (std::ranges::find(kinds, *kind) == kinds.end()) kinds.push_back(*kind);
            }
            if (result.opts.filter.kinds.empty()) return util::failf("--type takes {}", file_type::names());
        } else if (name == "--min-size" || name == "--max-size") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            const auto bytes = file_type::parse_size(*v);
            if (!bytes) {
                return util::failf("{} takes a size like 700M, 1.5G or 20GiB (a bare number is MiB); got '{}'", name, *v);
            }
            (name == "--min-size" ? result.opts.filter.min_size : result.opts.filter.max_size) = *bytes;
        } else if (name == "--existing" && uploading) {
            // A file already on the server: the upload dialog's choices, and Ask.
            auto v = take_value();
            if (!v) return util::fail(v.error());
            const auto choice = upload::parse_existing(util::to_lower(util::trim(*v)));
            if (!choice) return util::failf("--existing takes ask, replace, different, newer, skip or both; got '{}'", *v);
            result.opts.upload_existing = *choice;
        } else if (name == "--existing") {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            const auto choice = existing::parse(*v);
            if (!choice || *choice == existing::Choice::ask) {
                return util::failf("--existing takes replace, both or skip; got '{}'", *v);
            }
            result.opts.existing = *choice;
        } else if (std::ranges::contains(connect_options, name)) {
            auto v = take_value();
            if (!v) return util::fail(v.error());
            if (auto taken = take_connect(name, *v, result.opts.connect); !taken) return util::fail(taken.error());
            connect_given = true;
        } else if (name == "--first") {
            result.opts.first = true;
        } else if (name == "--all") {
            result.opts.all = true;
        } else if (name == "--exact") {
            result.opts.exact = true;
        } else if (name == "--rclone") {
            rclone_copy = true;
        } else if (name == "--fresh") {
            result.opts.fresh = true;
        } else if (name == "-n" || name == "--dry-run") {
            result.opts.dry_run = true;
        } else if (name == "-v" || name == "--verbose") {
            result.opts.verbose = true;
        } else if (name == "--check") {
            result.opts.check = true;
        } else if (name == "--init") {
            if (uploading) return util::fail("`grab upload` takes no --init");
            result.action = CliAction::init;
        } else if (name == "-h" || name == "--help") {
            result.action = CliAction::help;
            return result;
        } else if (name == "--version") {
            result.action = CliAction::version;
            return result;
        } else if (a.size() > 1 && a.front() == '-') {
            return util::failf("unknown option '{}'", a);
        } else {
            positionals.push_back(a);
        }
    }

    // The plain rclone copy went with the switch to grab's own client (RCLONE-REPLACEMENT.md, phase 8
    // step 7), and rclone itself in phase 9.
    if (rclone_copy) return util::fail("--rclone is gone: this grab has no rclone; it downloads with its own SSH client");
    if (result.opts.check && result.action != CliAction::update) {
        return util::fail("--check only applies to `grab update`");
    }
    // What grab 0.20 passed on to rclone after `--` is refused there, never searched for or made
    // a folder of (`grab movie -- --dry-run` would download into a folder called --dry-run).
    // Only a download connects with --bind, --contimeout and --timeout; the rest would ignore them
    // (refused, never ignored).
    const auto no_connect = [&]() -> std::optional<std::string> {
        const bool server = result.action == CliAction::server;
        if (!server && result.action != CliAction::init && result.action != CliAction::config &&
            result.action != CliAction::update) {
            return std::nullopt;
        }
        const char* cmd = server                               ? "server"
                          : result.action == CliAction::init   ? "--init"
                          : result.action == CliAction::config ? "config"
                                                               : "update";
        return std::format("`grab {}` takes no --bind, --contimeout or --timeout{}", cmd,
                           server ? "; a server's bind, connect_timeout and io_timeout are set in its section (grab config)"
                                  : "");
    };
    if (ended) {
        const std::span<const std::string> after = std::span(positionals).subspan(*ended);
        for (std::size_t k = 0; k < after.size(); ++k) {
            // Not "write it before --" where that is refused too.
            const std::string_view word = after[k];
            if (std::ranges::contains(connect_options, word.substr(0, word.find('=')))) {
                if (auto refused = no_connect()) return util::fail(*refused);
            }
            if (auto old = old_flag(after, k)) return util::fail(*old);
        }
    }
    if (connect_given) {
        if (auto refused = no_connect()) return util::fail(*refused);
    }
    // Only a download unpacks, and only a download or an upload goes on to --then (refused, never
    // ignored).
    if (unpack_given && result.action != CliAction::run) {
        return util::failf("`grab {}` takes no {}{}", command_word(result.action), *unpack_given,
                           uploading ? ": only downloads are unpacked" : "");
    }
    if (result.opts.then && result.action != CliAction::run && !uploading) {
        return util::failf("`grab {}` takes no --then", command_word(result.action));
    }
    if (result.action == CliAction::server) {
        if (mode) return util::fail("`grab server` takes no -s/-f");
        const std::string sub = positionals.empty() ? "list" : positionals[0];
        const bool needs_name =
            sub == "edit" || sub == "test" || sub == "trust" || sub == "remove" || sub == "forget-limit";
        if (sub != "list" && sub != "add" && !needs_name) {
            return util::failf("unknown `grab server` command '{}' (list, add, edit, test, trust, remove, forget-limit)",
                               sub);
        }
        if (needs_name && positionals.size() != 2) return util::failf("usage: grab server {} NAME", sub);
        if (positionals.size() > 2 || (sub == "list" && positionals.size() > 1)) {
            return util::fail("too many arguments for `grab server`");
        }
        result.opts.server_args = positionals.empty() ? std::vector<std::string>{"list"} : positionals;
        return result;
    }
    if (uploading) {
        if (!search_only.empty()) {
            return util::failf("`grab upload` takes no {}: it sends what LOCAL names, as it is", search_only.front());
        }
        if (positionals.size() < 2) {
            return util::fail(positionals.empty() ? "expected LOCAL... REMOTE_DIR: the files or folders to upload, then the "
                                                    "server folder they go into"
                                                  : "expected REMOTE_DIR after LOCAL: the server folder to upload into (such "
                                                    "as /srv/photos, or . for the login folder)");
        }
        const std::string& dir = positionals.back();
        if (util::trim(dir).empty()) return util::fail("REMOTE_DIR must not be empty (. is the login folder)");
        if (looks_local(dir)) {
            return util::failf("REMOTE_DIR comes last, a folder on the server (such as /srv/photos); '{}' is one on this PC",
                               dir);
        }
        for (std::size_t k = 0; k + 1 < positionals.size(); ++k) {
            if (util::trim(positionals[k]).empty()) return util::fail("LOCAL must not be empty");
            result.opts.locals.push_back(positionals[k]);
        }
        result.opts.remote_dir = remote_dir_of(dir);
        return result;
    }
    if (result.action == CliAction::init || result.action == CliAction::config ||
        result.action == CliAction::update) {
        if (!positionals.empty() || mode) {
            const char* cmd = result.action == CliAction::init     ? "--init"
                              : result.action == CliAction::config ? "config"
                                                                   : "update";
            return util::failf("`grab {}` takes no TARGET/DEST arguments", cmd);
        }
        return result;
    }

    if (positionals.empty()) return util::fail("expected TARGET: what to search for");
    if (positionals.size() > 2) {
        // `grab -r Main upload E:\Photos /srv`: the server first, as the README's examples have it.
        if (positionals[0] == "upload" && !mode) {
            return util::failf("expected TARGET [DEST], got {} arguments; `upload` is a command only as the first word: "
                               "grab upload LOCAL... -r SERVER REMOTE_DIR (to search for upload, use -s or -f)",
                               positionals.size());
        }
        return util::failf("expected TARGET [DEST], got {} arguments; quote a TARGET that has "
                           "spaces, e.g. \"lioness s03e08\"",
                           positionals.size());
    }
    if (util::trim(positionals[0]).empty()) return util::fail("TARGET must not be empty");
    // A TARGET after `--` may start with '-'; a DEST there that does was most likely an option
    // meant for grab 0.20's rclone (`grab movie -- -P`), so it takes a folder name that says so.
    if (ended && *ended <= 1 && positionals.size() == 2 && positionals[1].starts_with('-')) {
        return util::failf("{} after -- would be DEST, the folder to save into: write .\\{} for a folder of that name",
                           positionals[1], positionals[1]);
    }
    if (result.opts.first && result.opts.all) {
        return util::fail("--first and --all don't go together: --first takes the best match, --all every match");
    }

    result.opts.mode = mode.value_or(Mode::file); // a bare `grab NAME` looks for files
    result.opts.target = positionals[0];
    const auto& filter = result.opts.filter;
    if (filter.active() && result.opts.mode == Mode::folder) {
        return util::fail("--type, --min-size and --max-size pick files; they don't apply with -f");
    }
    if (filter.min_size && filter.max_size && *filter.min_size > *filter.max_size) {
        return util::fail("--min-size is bigger than --max-size");
    }
    if (positionals.size() == 2) {
        if (util::trim(positionals[1]).empty()) return util::fail("DEST must not be empty");
        result.opts.dest = util::path_from_utf8(positionals[1]);
    }
    return result;
}

std::string remote_dir_of(std::string_view typed) {
    std::string out;
    out.reserve(typed.size());
    for (const char c : typed) {
        if (c == '/' && out.ends_with('/')) continue; // "a//b" is "a/b"
        out += c;
    }
    while (out.size() > 1 && out.ends_with('/')) out.pop_back();
    while (out.starts_with("./") || out.starts_with("~/")) out.erase(0, 2);
    if (out == "." || out == "~") out.clear();
    return out;
}

} // namespace grab
