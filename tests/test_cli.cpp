#include "cli.hpp"
#include "queue_end.hpp"
#include "upload_existing.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace grab;

namespace {
std::vector<std::string> args(std::initializer_list<const char*> list) {
    return std::vector<std::string>(list.begin(), list.end());
}
} // namespace

TEST_CASE("folder mode with positional target and dest") {
    auto r = parse_args(args({"-f", "releases", "E:\\Backup\\releases"}));
    REQUIRE(r.has_value());
    CHECK(r->action == CliAction::run);
    CHECK(r->opts.mode == Mode::folder);
    CHECK(r->opts.target == "releases");
    REQUIRE(r->opts.dest.has_value());
    CHECK(util::path_to_utf8(*r->opts.dest) == "E:\\Backup\\releases");
    CHECK_FALSE(r->opts.first);
    CHECK_FALSE(r->opts.dry_run);
    CHECK_FALSE(r->opts.connect.bind.has_value());
}

TEST_CASE("file mode, long flags and options in any order") {
    auto r = parse_args(args({"movie.mkv", "--file", "--first", "-n", "-v", "E:\\Backup", "-r",
                              "hetzner", "--depth", "2", "--config=C:\\g.conf"}));
    REQUIRE(r.has_value());
    CHECK(r->opts.mode == Mode::file);
    CHECK(r->opts.target == "movie.mkv");
    REQUIRE(r->opts.dest.has_value());
    CHECK(util::path_to_utf8(*r->opts.dest) == "E:\\Backup");
    CHECK(r->opts.first);
    CHECK(r->opts.dry_run);
    CHECK(r->opts.verbose);
    CHECK(r->opts.remote == "hetzner");
    CHECK(r->opts.depth == 2);
    REQUIRE(r->opts.config.has_value());
    CHECK(util::path_to_utf8(*r->opts.config) == "C:\\g.conf");
}

TEST_CASE("-- ends the options: what follows is TARGET and DEST, even when it starts with - (G117, phase 9)") {
    auto dash = parse_args(args({"-s", "--", "-notes.txt", "E:\\Docs"}));
    REQUIRE_MESSAGE(dash.has_value(), dash.error_or(""));
    CHECK(dash->opts.target == "-notes.txt");
    CHECK(util::path_to_utf8(dash->opts.dest.value_or("")) == "E:\\Docs");
    auto alone = parse_args(args({"-n", "--", "-grab-p9-none"}));
    REQUIRE_MESSAGE(alone.has_value(), alone.error_or(""));
    CHECK(alone->opts.target == "-grab-p9-none");
    CHECK(alone->opts.dry_run);
    // Options before it still count; after it, words are words.
    auto words = parse_args(args({"-f", "--", "-v"}));
    REQUIRE(words.has_value());
    CHECK(words->opts.mode == Mode::folder);
    CHECK(words->opts.target == "-v");
    CHECK_FALSE(words->opts.verbose);
    CHECK(parse_args(args({"--", "movie", "E:\\x"}))->opts.target == "movie");
    // A dash word that would become DEST was most likely meant for grab 0.20's rclone: never a
    // folder of that name (`grab movie -- --dry-run` would download for real).
    for (const auto& list : {args({"movie", "--", "-x"}), args({"--", "movie", "-P"}), args({"--", "-a", "-b"})}) {
        const auto refused = parse_args(list);
        REQUIRE_FALSE(refused.has_value());
        CHECK_MESSAGE(refused.error().find("after -- would be DEST, the folder to save into: write .\\") != std::string::npos,
                      refused.error());
    }
    CHECK(parse_args(args({"movie", "--", "--dry-run"})).error_or("").starts_with("--dry-run after -- is an option of grab's"));
    CHECK(parse_args(args({"movie", "--", "-P"})).error_or("") ==
          "-P after -- would be DEST, the folder to save into: write .\\-P for a folder of that name");
    // A DEST given before it, or one that doesn't start with '-', is a DEST.
    CHECK(parse_args(args({"movie", "--", "E:\\x"})).has_value());
    CHECK(parse_args(args({"movie", "E:\\x", "--"})).has_value());
    CHECK(parse_args(args({"movie", "--", ".\\-P"})).has_value());
}

TEST_CASE("the flags grab 0.20 passed on to rclone after -- are refused with what to write instead (phase 9)") {
    const auto error = [](std::initializer_list<const char*> list) { return parse_args(args(list)).error_or(""); };
    CHECK(error({"movie", "--", "--bind", "10.0.0.2"}) ==
          "--bind after -- is an option of grab's now: write --bind 10.0.0.2 before --");
    CHECK(error({"--", "--bind=10.0.0.2", "movie"}) == "--bind after -- is an option of grab's now: write --bind 10.0.0.2 before --");
    CHECK(error({"movie", "d", "--", "--timeout", "2m"}) == "--timeout after -- is an option of grab's now: write --timeout 2m before --");
    CHECK(error({"movie", "--", "--contimeout"}) ==
          "--contimeout after -- is an option of grab's now: write --contimeout TIME before --");
    CHECK(error({"movie", "--", "--bind="}) == "--bind after -- is an option of grab's now: write --bind \"\" before --");
    for (const char* flag : {"--sftp-chunk-size", "--sftp-socks-proxy", "--bwlimit", "--transfers", "--multi-thread-streams"}) {
        CAPTURE(flag);
        const auto refused = error({"movie", "d", "--", flag, "4"});
        CHECK(refused == std::string(flag) + " after -- was a flag for rclone, which this grab doesn't have; leave it "
                                             "out (after --, grab takes only TARGET and DEST)");
    }
    // Never quoted beyond its name: a proxy's password stays off the screen.
    CHECK(error({"x", "--", "--sftp-socks-proxy=fake-user:fake-secret@127.0.0.1:9"}).find("fake-") == std::string::npos);
    // Before `--`, rclone's flags are unknown options, as they always were.
    CHECK(error({"movie", "--sftp-chunk-size", "1M"}) == "unknown option '--sftp-chunk-size'");
    // `grab server`, config, update and --init too, which take none of them either way: their own
    // refusal, never "write it before --".
    CHECK(error({"server", "test", "Main", "--", "--bind", "10.0.0.2"}) ==
          error({"server", "test", "Main", "--bind", "10.0.0.2"}));
    CHECK(error({"server", "test", "Main", "--", "--bind", "10.0.0.2"}).starts_with("`grab server` takes no --bind"));
    CHECK(error({"update", "--", "--timeout=2m"}) == "`grab update` takes no --bind, --contimeout or --timeout");
    CHECK(error({"--init", "--", "--contimeout", "5s"}) == "`grab --init` takes no --bind, --contimeout or --timeout");
}

TEST_CASE("--bind, --contimeout and --timeout: this run's connection settings, checked before anything connects") {
    using std::chrono::milliseconds;
    auto r = parse_args(args({"movie", "d", "--bind", "10.8.0.2", "--contimeout=5s", "--timeout", "2m"}));
    REQUIRE_MESSAGE(r.has_value(), r.error_or(""));
    CHECK(r->opts.connect.bind == "10.8.0.2");
    CHECK(r->opts.connect.connect_timeout == milliseconds(5'000));
    CHECK(r->opts.connect.io_timeout == milliseconds(120'000));
    const auto none = parse_args(args({"movie"}));
    REQUIRE(none.has_value());
    CHECK_FALSE(none->opts.connect.bind);
    CHECK_FALSE(none->opts.connect.connect_timeout);
    CHECK_FALSE(none->opts.connect.io_timeout);
    // A blank --bind: no bind for this run, whatever the server's; --contimeout off: as long as TCP tries.
    CHECK(parse_args(args({"movie", "--bind="}))->opts.connect.bind == "");
    CHECK(parse_args(args({"movie", "--bind", ""}))->opts.connect.bind == "");
    CHECK(parse_args(args({"movie", "--contimeout", "off"}))->opts.connect.connect_timeout == milliseconds(0));
    CHECK(parse_args(args({"movie", "--timeout", "24h"}))->opts.connect.io_timeout == milliseconds(86'400'000));
    const auto error = [](std::initializer_list<const char*> list) { return parse_args(args(list)).error_or(""); };
    CHECK(error({"movie", "--bind", "-oProxyCommand=x"}) == "--bind -oProxyCommand=x: the address can't start with -");
    CHECK(error({"movie", "--bind=10.0.0.2;x"}).starts_with("--bind 10.0.0.2;x: "));
    CHECK(error({"movie", "--bind"}) == "option --bind requires a value");
    CHECK(error({"movie", "--contimeout", "soon"}) == "--contimeout soon: not a time grab can read (such as 30s, 1m30s or off)");
    // No limit would leave a stalled read that Cancel and Ctrl+C can't end.
    for (const char* time : {"off", "0", "500ms", "25h", "abc"}) {
        CHECK_MESSAGE(error({"movie", "--timeout", time}) ==
                          std::format("--timeout {}: grab takes a time from 1s to 24h (such as 30s or 1m30s; with none, a "
                                      "stalled download couldn't be cancelled)",
                                      time),
                      time);
    }
    // Only a download connects with them: elsewhere they are refused, not ignored.
    CHECK(error({"server", "test", "Main", "--bind", "10.0.0.2"}) ==
          "`grab server` takes no --bind, --contimeout or --timeout; a server's bind, connect_timeout and io_timeout are "
          "set in its section (grab config)");
    CHECK(error({"config", "--timeout", "1m"}) == "`grab config` takes no --bind, --contimeout or --timeout");
    CHECK(error({"update", "--contimeout", "1m"}) == "`grab update` takes no --bind, --contimeout or --timeout");
    CHECK(error({"--init", "--bind", "10.0.0.2"}) == "`grab --init` takes no --bind, --contimeout or --timeout");
    CHECK(error({"config", "--", "x"}) == "`grab config` takes no TARGET/DEST arguments");
    CHECK(error({"update", "--", "-x"}) == "`grab update` takes no TARGET/DEST arguments");
}

TEST_CASE("--first and --all don't go together (G117)") {
    CHECK(parse_args(args({"movie", "--first", "--all"})).error_or("") ==
          "--first and --all don't go together: --first takes the best match, --all every match");
    CHECK(parse_args(args({"movie", "--first"})).has_value());
    CHECK(parse_args(args({"movie", "--all"})).has_value());
}

TEST_CASE("--rclone is gone, and so is rclone") {
    auto bare = parse_args(args({"movie.mkv", "d", "--rclone"}));
    REQUIRE_FALSE(bare.has_value());
    CHECK(bare.error() == "--rclone is gone: this grab has no rclone; it downloads with its own SSH client");
    CHECK(parse_args(args({"--rclone", "-f", "x", "d", "-r", "Box.Guest"})).error_or("") == bare.error());
    CHECK_FALSE(parse_args(args({"movie.mkv", "--rclone=1"})).has_value());
    CHECK(usage().find("--rclone") == std::string::npos);
    CHECK(usage().find("rclone (") == std::string::npos);
    CHECK(usage().find("engine") == std::string::npos);
    CHECK(usage().find("GRAB_ENGINE") == std::string::npos);
    CHECK(usage().find("FLAGS") == std::string::npos);
}

TEST_CASE("a switch refuses a value: --verify=false no longer turns verification on (G108)") {
    auto verify = parse_args(args({"movie.mkv", "--verify=false"}));
    REQUIRE_FALSE(verify.has_value());
    CHECK(verify.error() == "option --verify takes no value (--no-verify turns verification off)");
    for (const char* bad : {"--all=no", "--first=0", "--no-verify=1", "--exact=", "--fresh=yes", "--dry-run=false",
                            "--verbose=0", "--file=x", "--folder=x"}) {
        CAPTURE(bad);
        auto r = parse_args(args({"movie.mkv", bad}));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().ends_with(" takes no value"));
    }
    CHECK(parse_args(args({"update", "--check=1"})).error_or("") == "option --check takes no value");
    CHECK(parse_args(args({"--init=1"})).error_or("") == "option --init takes no value");
    // Options that take a value still take it either way.
    CHECK(parse_args(args({"movie.mkv", "--depth=2"}))->opts.depth == 2);
    CHECK(parse_args(args({"movie.mkv", "--all"}))->opts.all);
}

TEST_CASE("grab server: list, add [NAME], and edit, test, trust, remove and forget-limit with a NAME (phase 7)") {
    auto bare = parse_args(args({"server"}));
    REQUIRE(bare.has_value());
    CHECK(bare->action == CliAction::server);
    CHECK(bare->opts.server_args == std::vector<std::string>{"list"});
    for (const char* sub : {"edit", "test", "trust", "remove", "forget-limit"}) {
        CAPTURE(sub);
        auto named = parse_args(args({"server", sub, "Box.Guest"}));
        REQUIRE(named.has_value());
        CHECK(named->opts.server_args == std::vector<std::string>{sub, "Box.Guest"});
        auto unnamed = parse_args(args({"server", sub}));
        REQUIRE_FALSE(unnamed.has_value());
        CHECK(unnamed.error() == std::string("usage: grab server ") + sub + " NAME");
    }
    auto add = parse_args(args({"server", "add"}));
    REQUIRE(add.has_value());
    CHECK(add->opts.server_args == std::vector<std::string>{"add"});
    auto unknown = parse_args(args({"server", "rename", "a"}));
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().find("(list, add, edit, test, trust, remove, forget-limit)") != std::string::npos);
    CHECK(usage().find("grab server [list | add [NAME] | edit NAME | test NAME | trust NAME | remove NAME |\n"
                       "               forget-limit NAME]") !=
          std::string::npos);
    // server list names a learned connection limit (LIMITS.md 3.9).
    CHECK(usage().find("the servers that go through it, a\n                       connection limit grab learned") !=
          std::string::npos);
    CHECK(usage().find("rclone.conf with") == std::string::npos);
    // After `--`, a server's NAME too.
    CHECK(parse_args(args({"server", "test", "--", "-odd"}))->opts.server_args == std::vector<std::string>{"test", "-odd"});
}

TEST_CASE("the help says grab server asks for a server's proxy or jump host and goes through it; no flag gives one") {
    const auto help = usage();
    CHECK(help.find("server add [NAME]    set up a server step by step (host, login, proxy or jump host, host") !=
          std::string::npos);
    CHECK(help.find("A proxy is SOCKS5 or HTTP, with or without a\n"
                    "                       user name; grab never goes around it, and the proxy looks up the\n"
                    "                       server's name") != std::string::npos);
    CHECK(help.find("proxy's while the proxy and its user stay the same") != std::string::npos);
    CHECK(help.find("the proxy or\n                       jump host it goes through, the servers that go through it") !=
          std::string::npos);
    CHECK(help.find("(through its proxy\n                       or jump host), and list its home") != std::string::npos);
    CHECK(help.find("server trust NAME    fetch (through its proxy or jump host), confirm and pin") != std::string::npos);
    // Jump hosts (JUMPHOSTS.md 3.12): another saved server, never gone around; jump-only; Remove's warning.
    CHECK(help.find("A jump host is another saved server, trusted first:\n"
                    "                       grab logs in to it and connects onward from there, never directly") !=
          std::string::npos);
    CHECK(help.find("A server others\n                       go through can be made a jump host only") != std::string::npos);
    CHECK(help.find("a jump host only: the login alone") != std::string::npos);
    CHECK(help.find("the\n                       servers going through it are named first") != std::string::npos);
    // A route is a server's setting (PROXIES.md decision 5, JUMPHOSTS.md section 2): no per-run flag
    // goes around it.
    CHECK(help.find("--proxy") == std::string::npos);
    CHECK_FALSE(parse_args(args({"x", "--proxy", "none"})).has_value());
    CHECK(help.find("--jump") == std::string::npos);
    CHECK(help.find("-J ") == std::string::npos);
    for (const auto& refused : {args({"x", "--jump", "Main"}), args({"x", "--jump=Main"}), args({"x", "-J", "Main"}),
                                args({"server", "add", "--jump", "Main"}), args({"server", "test", "Box", "--jump=Main"})}) {
        const auto r = parse_args(refused);
        REQUIRE_FALSE(r.has_value());
        const bool named = r.error().contains("--jump") || r.error().contains("-J");
        CHECK_MESSAGE(named, r.error());
    }
}

TEST_CASE("mode defaults to file and the two mode flags are exclusive") {
    auto bare = parse_args(args({"lioness"}));
    REQUIRE(bare.has_value());
    CHECK(bare->action == CliAction::run);
    CHECK(bare->opts.mode == Mode::file);
    CHECK(bare->opts.target == "lioness");
    CHECK_FALSE(bare->opts.dest.has_value()); // asked for later

    auto with_dest = parse_args(args({"lioness s03e08", "E:\\TV"}));
    REQUIRE(with_dest.has_value());
    CHECK(with_dest->opts.mode == Mode::file);
    REQUIRE(with_dest->opts.dest.has_value());

    auto folder = parse_args(args({"-f", "releases"}));
    REQUIRE(folder.has_value());
    CHECK(folder->opts.mode == Mode::folder);
    CHECK_FALSE(folder->opts.dest.has_value());

    CHECK_FALSE(parse_args(args({"-s", "-f", "releases", "E:\\x"})).has_value());
    // Repeating the same mode flag is harmless.
    CHECK(parse_args(args({"-f", "--folder", "releases", "E:\\x"})).has_value());
}

TEST_CASE("positional count and option values are validated") {
    CHECK_FALSE(parse_args(args({})).has_value());
    CHECK_FALSE(parse_args(args({"-f"})).has_value());
    CHECK_FALSE(parse_args(args({"  "})).has_value());
    CHECK_FALSE(parse_args(args({"a", " "})).has_value());
    CHECK_FALSE(parse_args(args({"-f", "a", "b", "c"})).has_value());
    CHECK_FALSE(parse_args(args({"lioness", "s03e08", "E:\\TV"})).has_value()); // unquoted words
    CHECK_FALSE(parse_args(args({"-f", "a", "b", "--depth"})).has_value());
    CHECK_FALSE(parse_args(args({"-f", "a", "b", "--depth", "x"})).has_value());
    CHECK_FALSE(parse_args(args({"-f", "a", "b", "--bogus"})).has_value());
    CHECK_FALSE(parse_args(args({"-f", "a", "b", "-r"})).has_value());
}

TEST_CASE("--limit takes a speed like rclone's --bwlimit") {
    auto r = parse_args(args({"movie.mkv", "--limit", "5M"}));
    REQUIRE(r.has_value());
    CHECK(r->opts.limit == 5u * 1024 * 1024);
    auto bare = parse_args(args({"movie.mkv", "--limit=2.5"}));
    REQUIRE(bare.has_value());
    CHECK(bare->opts.limit == 5u * 1024 * 1024 / 2); // a bare number is MiB/s
    CHECK_FALSE(parse_args(args({"movie.mkv", "--limit"})).has_value());
    CHECK_FALSE(parse_args(args({"movie.mkv", "--limit", "fast"})).has_value());
    auto off = parse_args(args({"movie.mkv", "--limit", "off"})); // no limit, not even the speed schedule
    REQUIRE(off.has_value());
    CHECK(off->opts.limit == 0u);
    auto zero = parse_args(args({"movie.mkv", "--limit", "0"}));
    REQUIRE(zero.has_value());
    CHECK(zero->opts.limit == 0u);
    CHECK_FALSE(parse_args(args({"movie.mkv"}))->opts.limit.has_value()); // the speed schedule decides
}

TEST_CASE("--type, --min-size and --max-size narrow the file hits") {
    using file_type::Kind;
    const auto none = parse_args(args({"lioness"}));
    REQUIRE(none.has_value());
    CHECK_FALSE(none->opts.filter.active());
    const auto r = parse_args(args({"lioness", "--type", "video, audio,video", "--min-size", "1G", "--max-size", "20GiB"}));
    REQUIRE(r.has_value());
    CHECK(r->opts.filter.kinds == std::vector<Kind>{Kind::video, Kind::audio});
    CHECK(r->opts.filter.min_size == std::uint64_t{1} << 30);
    CHECK(r->opts.filter.max_size == std::uint64_t{20} << 30);
    CHECK_FALSE(parse_args(args({"lioness", "--type", "movies"})).has_value());
    CHECK_FALSE(parse_args(args({"lioness", "--type", ","})).has_value());
    CHECK_FALSE(parse_args(args({"lioness", "--min-size", "huge"})).has_value());
    CHECK_FALSE(parse_args(args({"lioness", "--min-size", "2G", "--max-size", "1G"})).has_value());
    CHECK_FALSE(parse_args(args({"-f", "Limits", "--type", "video"})).has_value()); // files only
    CHECK_FALSE(parse_args(args({"lioness", "--type"})).has_value());
}

TEST_CASE("--existing answers the question before it is asked") {
    CHECK_FALSE(parse_args(args({"movie.mkv"}))->opts.existing.has_value());
    CHECK(parse_args(args({"movie.mkv", "--existing", "replace"}))->opts.existing == existing::Choice::replace);
    CHECK(parse_args(args({"movie.mkv", "--existing", "both"}))->opts.existing == existing::Choice::keep_both);
    CHECK(parse_args(args({"movie.mkv", "--existing", "skip"}))->opts.existing == existing::Choice::skip);
    CHECK_FALSE(parse_args(args({"movie.mkv", "--existing", "ask"})).has_value());
    CHECK_FALSE(parse_args(args({"movie.mkv", "--existing", "keep"})).has_value());
    CHECK_FALSE(parse_args(args({"movie.mkv", "--existing"})).has_value());
}

TEST_CASE("--verify and --no-verify override the window's setting for one run") {
    CHECK_FALSE(parse_args(args({"movie.mkv"}))->opts.verify.has_value());
    CHECK(parse_args(args({"movie.mkv", "--verify"}))->opts.verify == true);
    CHECK(parse_args(args({"movie.mkv", "--no-verify"}))->opts.verify == false);
    CHECK(parse_args(args({"movie.mkv", "--no-verify", "--verify"}))->opts.verify == true); // the last one wins
}

TEST_CASE("--unpack and --no-unpack override the window's setting for one download run; nothing else takes them (AFTER-DOWNLOAD.md 3.11)") {
    CHECK_FALSE(parse_args(args({"movie.mkv"}))->opts.unpack.has_value());
    CHECK(parse_args(args({"movie.mkv", "--unpack"}))->opts.unpack == true);
    CHECK(parse_args(args({"-f", "Season 1", "E:\\TV", "--no-unpack"}))->opts.unpack == false);
    CHECK(parse_args(args({"movie.mkv", "--no-unpack", "--unpack"}))->opts.unpack == true); // the last one wins
    CHECK(parse_args(args({"movie.mkv", "--unpack", "-n"}))->opts.dry_run);
    CHECK(parse_args(args({"movie.mkv", "--unpack=yes"})).error_or("") == "option --unpack takes no value");
    CHECK(parse_args(args({"movie.mkv", "--no-unpack=1"})).error_or("") == "option --no-unpack takes no value");
    // Refused, never ignored.
    CHECK(parse_args(args({"upload", "a.rar", "/up", "--unpack"})).error_or("") ==
          "`grab upload` takes no --unpack: only downloads are unpacked");
    CHECK(parse_args(args({"upload", "a.rar", "/up", "--no-unpack"})).error_or("") ==
          "`grab upload` takes no --no-unpack: only downloads are unpacked");
    CHECK(parse_args(args({"server", "list", "--unpack"})).error_or("") == "`grab server` takes no --unpack");
    CHECK(parse_args(args({"update", "--no-unpack"})).error_or("") == "`grab update` takes no --no-unpack");
    CHECK(parse_args(args({"config", "--unpack"})).error_or("") == "`grab config` takes no --unpack");
    CHECK(parse_args(args({"--init", "--unpack"})).error_or("") == "`grab --init` takes no --unpack");
}

TEST_CASE("--then sleep, hibernate or shutdown: a download run's and grab upload's; nothing else takes it (AFTER-DOWNLOAD.md 3.17)") {
    using queue_end::Action;
    CHECK_FALSE(parse_args(args({"movie.mkv"}))->opts.then.has_value());
    for (const auto& [typed, want] : {std::pair{"sleep", Action::sleep}, std::pair{"hibernate", Action::hibernate},
                                      std::pair{"shutdown", Action::shutdown}, std::pair{"Sleep", Action::sleep},
                                      std::pair{" SHUTDOWN ", Action::shutdown}}) {
        CAPTURE(typed);
        const auto r = parse_args(args({"movie.mkv", "E:\\TV", "--then", typed}));
        REQUIRE_MESSAGE(r.has_value(), r.error_or(""));
        CHECK(r->opts.then == std::optional(want));
        CHECK(r->opts.target == "movie.mkv");
    }
    const auto inline_value = parse_args(args({"-f", "Season 1", "--then=hibernate", "-n"}));
    REQUIRE(inline_value.has_value());
    CHECK(inline_value->opts.then == std::optional(Action::hibernate));
    CHECK(inline_value->opts.dry_run);
    const auto up = parse_args(args({"upload", "E:\\Photos", "/srv/photos", "--then", "sleep"}));
    REQUIRE_MESSAGE(up.has_value(), up.error_or(""));
    CHECK(up->action == CliAction::upload);
    CHECK(up->opts.then == std::optional(Action::sleep));
    // No Close grab (the command ends by itself), no Do nothing (that is leaving it out), nothing else.
    for (const char* bad : {"close", "none", "restart", "logoff", ""}) {
        CAPTURE(bad);
        CHECK(parse_args(args({"movie.mkv", "--then", bad})).error_or("") ==
              std::format("--then takes sleep, hibernate or shutdown; got '{}'", bad));
    }
    CHECK(parse_args(args({"movie.mkv", "--then"})).error_or("") == "option --then requires a value");
    CHECK(parse_args(args({"server", "list", "--then", "sleep"})).error_or("") == "`grab server` takes no --then");
    CHECK(parse_args(args({"update", "--then", "sleep"})).error_or("") == "`grab update` takes no --then");
    CHECK(parse_args(args({"config", "--then", "shutdown"})).error_or("") == "`grab config` takes no --then");
    CHECK(parse_args(args({"--init", "--then", "sleep"})).error_or("") == "`grab --init` takes no --then");
}

TEST_CASE("the help names --unpack, --no-unpack and --then, says what is unpacked and gives exit code 7") {
    const auto help = usage();
    CHECK(help.contains("      --unpack         unpack the archives a download brings (rar, zip, 7z) once all their\n"
                        "      --no-unpack      parts are in, or don't. Without either, the setting in grab's window\n"
                        "                       applies (off at first), and so does what happens to the archives\n"
                        "                       afterwards (kept at first)\n"));
    CHECK(help.contains("      --then WHAT      sleep, hibernate or shutdown: what the PC does once the downloads (or\n"
                        "                       uploads) and their unpacking are over, after a 60 s countdown that\n"
                        "                       Ctrl+C cancels. It waits while grab's window is busy, and goes ahead\n"
                        "                       after a failure too; never after -n, Ctrl+C or a quit at a question\n"));
    CHECK(help.contains("or where an unpacked file goes"));
    CHECK(help.contains("(an unpack skips those files then)"));
    CHECK(help.contains("each set after the pick that completed it, and only what this\nrun downloaded"));
    CHECK(help.contains("An archive\nthat needs a password is left as it is."));
    CHECK(help.contains("When an\narchive's files would land on different files already there, --existing says what to do;\n"
                        "otherwise grab asks once per set (with no console to ask on, they are skipped)."));
    // Not redone by the same command: its archives are already there then.
    CHECK(help.contains("An unpack cut short by Ctrl+C, or one that failed,\nis not redone by the same command (its archives are "
                        "then already there): use Unpack in\ngrab's window."));
    CHECK(help.contains("3 target not found /\npick aborted / quit at a question (upload: a LOCAL or REMOTE_DIR not found)"));
    CHECK(help.contains("6 download or upload failed (also a\nserver that refuses writing), 7 the downloads went well but an unpack failed, 130 stopped\nby Ctrl+C."));
    // Each line fits the 94 columns the help has always kept to.
    std::size_t widest = 0;
    for (const auto& line : util::split(help, '\n')) widest = std::max(widest, line.size());
    CHECK(widest <= 94);
}

TEST_CASE("help, version and init short-circuit") {
    auto h = parse_args(args({"--help"}));
    REQUIRE(h.has_value());
    CHECK(h->action == CliAction::help);

    auto v = parse_args(args({"--version"}));
    REQUIRE(v.has_value());
    CHECK(v->action == CliAction::version);

    auto i = parse_args(args({"--init", "-c", "C:\\g.conf"}));
    REQUIRE(i.has_value());
    CHECK(i->action == CliAction::init);
    REQUIRE(i->opts.config.has_value());

    CHECK_FALSE(parse_args(args({"--init", "stray"})).has_value());
}

TEST_CASE("config subcommand") {
    auto c = parse_args(args({"config"}));
    REQUIRE(c.has_value());
    CHECK(c->action == CliAction::config);
    CHECK_FALSE(c->opts.config.has_value());

    auto with_path = parse_args(args({"config", "-c", "C:\\g.conf"}));
    REQUIRE(with_path.has_value());
    CHECK(with_path->action == CliAction::config);
    REQUIRE(with_path->opts.config.has_value());
    CHECK(util::path_to_utf8(*with_path->opts.config) == "C:\\g.conf");

    CHECK_FALSE(parse_args(args({"config", "stray"})).has_value());
    CHECK_FALSE(parse_args(args({"config", "-f"})).has_value());

    // A folder literally named "config" is still grabbable when a mode flag comes first.
    auto r = parse_args(args({"-f", "config", "E:\\x"}));
    REQUIRE(r.has_value());
    CHECK(r->action == CliAction::run);
    CHECK(r->opts.target == "config");
}

TEST_CASE("absolute remote targets are accepted as names") {
    auto r = parse_args(args({"-f", "/home/alice/releases", "E:\\Backup\\releases"}));
    REQUIRE(r.has_value());
    CHECK(r->opts.target == "/home/alice/releases");
}

TEST_CASE("the help says how DEST and the save-to rules go together, and that grab server list shows the rules (SAVETO.md 3.9)") {
    const auto help = usage();
    CHECK(help.contains("Without DEST, a pick inside a server folder that has a save-to rule (made in grab's window)\n"
                        "goes to the rule's folder on this PC, below it in the server's subfolders"));
    CHECK(help.contains(R"(downloads/tv/Show/ep.mkv lands as E:\Series\Show\ep.mkv)"));
    CHECK(help.contains("grab\nasks where the other picks go after you have picked (Enter = the current directory); with\n"
                        "no console to ask on, it stops when one has no rule."));
    CHECK(help.contains("A DEST always wins over the rules:\n`grab NAME .` saves into the current directory."));
    CHECK(help.contains("connection limit grab learned, its save-to rules, and why grab"));
    CHECK_FALSE(help.contains("Without DEST, grab asks for one after you have picked"));
}

TEST_CASE("usage mentions both modes") {
    const auto u = usage();
    CHECK(u.find("--folder") != std::string::npos);
    CHECK(u.find("--file") != std::string::npos);
}

TEST_CASE("grab upload: LOCAL... REMOTE_DIR with -r, -n, --limit and --existing's six answers (UPLOADS.md 5.11)") {
    auto r = parse_args(args({"upload", "E:\\Photos\\holiday", "E:\\notes.txt", "-r", "Main", "/srv/photos/", "-n",
                              "--limit", "2", "--existing", "newer", "-v", "--verify", "--timeout", "45s", "-c", "C:\\g.conf"}));
    REQUIRE_MESSAGE(r.has_value(), r.error_or(""));
    CHECK(r->action == CliAction::upload);
    CHECK(r->opts.locals == std::vector<std::string>{"E:\\Photos\\holiday", "E:\\notes.txt"});
    CHECK(r->opts.remote_dir == "/srv/photos");
    CHECK(r->opts.remote == "Main");
    CHECK(r->opts.dry_run);
    CHECK(r->opts.limit == std::optional<std::uint64_t>(2u << 20));
    CHECK(r->opts.upload_existing == std::optional(upload::Existing::newer));
    CHECK_FALSE(r->opts.existing.has_value()); // the download's answer stays unset
    CHECK(r->opts.verbose);
    CHECK(r->opts.verify == std::optional<bool>(true));
    CHECK(r->opts.connect.io_timeout == std::optional(std::chrono::milliseconds(45'000)));
    CHECK(util::path_to_utf8(r->opts.config.value_or("")) == "C:\\g.conf");
    // Every answer the window has, by its name.
    for (const auto& [typed, want] : {std::pair{"ask", upload::Existing::ask}, std::pair{"replace", upload::Existing::replace},
                                      std::pair{"different", upload::Existing::different},
                                      std::pair{"newer", upload::Existing::newer}, std::pair{"skip", upload::Existing::skip},
                                      std::pair{"both", upload::Existing::keep_both}, std::pair{"Skip", upload::Existing::skip}}) {
        CAPTURE(typed);
        const auto a = parse_args(args({"upload", "a.txt", ".", "--existing", typed}));
        REQUIRE_MESSAGE(a.has_value(), a.error_or(""));
        CHECK(a->opts.upload_existing == std::optional(want));
        CHECK(a->opts.remote_dir.empty()); // "." is the login folder
    }
    CHECK(parse_args(args({"upload", "a.txt", ".", "--existing", "keep"})).error_or("") ==
          "--existing takes ask, replace, different, newer, skip or both; got 'keep'");
    // A download's --existing is as it was.
    CHECK(parse_args(args({"movie", "--existing", "different"})).error_or("") == "--existing takes replace, both or skip; got 'different'");
    // LOCAL after `--` may start with '-'.
    auto dash = parse_args(args({"upload", "--", "-notes.txt", "srv"}));
    REQUIRE_MESSAGE(dash.has_value(), dash.error_or(""));
    CHECK(dash->opts.locals == std::vector<std::string>{"-notes.txt"});
    CHECK(dash->opts.remote_dir == "srv");
}

TEST_CASE("grab upload: a command only as the first word, so grab -f upload still searches for upload") {
    auto search = parse_args(args({"-f", "upload"}));
    REQUIRE(search.has_value());
    CHECK(search->action == CliAction::run);
    CHECK(search->opts.mode == Mode::folder);
    CHECK(search->opts.target == "upload");
    auto file = parse_args(args({"-s", "upload", "E:\\x"}));
    REQUIRE(file.has_value());
    CHECK(file->action == CliAction::run);
    CHECK(file->opts.target == "upload");
    CHECK(parse_args(args({"upload", "--help"}))->action == CliAction::help);
    const auto help = usage();
    CHECK(help.find("grab upload LOCAL... [-r SERVER] REMOTE_DIR") != std::string::npos);
    CHECK(help.find("grab -f upload") != std::string::npos);
    // The server first, as the README's examples have it: said why, not the search's quoting hint.
    CHECK(parse_args(args({"-r", "Main", "upload", "E:\\Photos", "/srv"})).error_or("") ==
          "expected TARGET [DEST], got 3 arguments; `upload` is a command only as the first word: grab upload LOCAL... "
          "-r SERVER REMOTE_DIR (to search for upload, use -s or -f)");
    CHECK(parse_args(args({"-r", "Main", "-f", "upload", "a", "b"})).error_or("").ends_with("quote a TARGET that has spaces, e.g. \"lioness s03e08\""));
}

TEST_CASE("grab upload: the search's options, a missing REMOTE_DIR or one on this PC are refused, never ignored") {
    for (const auto& [list, why] :
         {std::pair{args({"upload", "-f", "a", "/srv"}), "`grab upload` takes no -f: it sends what LOCAL names, as it is"},
          std::pair{args({"upload", "a", "/srv", "--first"}), "`grab upload` takes no --first: it sends what LOCAL names, as it is"},
          std::pair{args({"upload", "a", "/srv", "--type", "video"}), "`grab upload` takes no --type: it sends what LOCAL names, as it is"},
          std::pair{args({"upload", "a", "/srv", "--depth", "2"}), "`grab upload` takes no --depth: it sends what LOCAL names, as it is"},
          std::pair{args({"upload", "a", "/srv", "--fresh"}), "`grab upload` takes no --fresh: it sends what LOCAL names, as it is"},
          std::pair{args({"upload", "a", "/srv", "--init"}), "`grab upload` takes no --init"},
          std::pair{args({"upload", "a", "/srv", "--check"}), "--check only applies to `grab update`"},
          std::pair{args({"upload"}), "expected LOCAL... REMOTE_DIR: the files or folders to upload, then the server folder they go into"},
          std::pair{args({"upload", "E:\\Photos"}),
                    "expected REMOTE_DIR after LOCAL: the server folder to upload into (such as /srv/photos, or . for the login folder)"},
          std::pair{args({"upload", "/srv/photos", "E:\\Photos"}),
                    "REMOTE_DIR comes last, a folder on the server (such as /srv/photos); 'E:\\Photos' is one on this PC"},
          std::pair{args({"upload", "a", R"(\\nas\share)"}),
                    R"(REMOTE_DIR comes last, a folder on the server (such as /srv/photos); '\\nas\share' is one on this PC)"},
          std::pair{args({"upload", "a", " "}), "REMOTE_DIR must not be empty (. is the login folder)"},
          std::pair{args({"upload", "", "/srv"}), "LOCAL must not be empty"}}) {
        CAPTURE(why);
        const auto r = parse_args(list);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error() == why);
    }
}

TEST_CASE("grab upload: REMOTE_DIR in grab's form: the login folder, ~ and ./, the slashes") {
    CHECK(remote_dir_of(".") == "");
    CHECK(remote_dir_of("./") == "");
    CHECK(remote_dir_of("~") == "");
    CHECK(remote_dir_of("~/") == "");
    CHECK(remote_dir_of("~/up/x/") == "up/x");
    CHECK(remote_dir_of("./up") == "up");
    CHECK(remote_dir_of("/") == "/");
    CHECK(remote_dir_of("//srv//photos//") == "/srv/photos");
    CHECK(remote_dir_of("/srv/~x") == "/srv/~x");
    CHECK(remote_dir_of("Season 1") == "Season 1");
}

namespace {
// The options an options list names, one a line ("  -r, --remote NAME   ...", "  -- FLAGS ..."):
// the long name, or "--" for the flags after it, and with `short_names` the short one too ("-r").
// Continuation lines are indented further (one may start with a flag: "--timeout TIME (1s to 24h
// ...").
std::set<std::string> option_names(std::string_view block, bool short_names = false) {
    std::set<std::string> out;
    while (!block.empty()) {
        const auto eol = std::min(block.find('\n'), block.size());
        const std::string_view line = block.substr(0, eol);
        block.remove_prefix(std::min(eol + 1, block.size()));
        const auto indent = line.find_first_not_of(' ');
        if (indent == std::string_view::npos || indent < 2 || indent > 6 || line[indent] != '-') continue;
        std::string_view l = util::trim(line);
        if (l.size() > 4 && l[1] != '-' && l.substr(2, 2) == ", ") { // "-r, "
            if (short_names) out.emplace(l.substr(0, 2));
            l.remove_prefix(4);
        }
        out.emplace(l.substr(0, l.find(' ')));
    }
    return out;
}

// Every option a text mentions, in an options list, prose or examples: "-n", "--first", "--type"
// in "--type video", "--" before the connection flags. One starts after a space, a line break, a
// backtick or one of ( [ |, so "1-5,8" and "case-sensitive" aren't options.
std::set<std::string> mentioned_options(std::string_view text) {
    constexpr std::string_view before = " \n`([|";
    const auto name_char = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; };
    std::set<std::string> out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '-' || (i > 0 && before.find(text[i - 1]) == std::string_view::npos)) continue;
        const std::size_t name = i + (i + 1 < text.size() && text[i + 1] == '-' ? 2 : 1);
        std::size_t j = name;
        while (j < text.size() && name_char(text[j])) ++j;
        if (j > name) {
            out.emplace(text.substr(i, j - i));
        } else if (name == i + 2 && (j == text.size() || text[j] == ' ')) {
            out.emplace("--");
        }
        i = j - 1;
    }
    return out;
}

// A text file of the source tree, without the CRs a checkout may have added.
std::string source_file(std::string_view relative) {
    auto text = util::read_file(util::path_from_utf8(GRAB_SOURCE_DIR) / util::path_from_utf8(relative));
    REQUIRE_MESSAGE(text, text.error_or(""));
    std::erase(*text, '\r');
    return std::move(*text);
}

// The help's options list: from "Options:" to the blank line after it.
std::string_view help_options(const std::string& help) {
    const auto options = help.find("Options:\n");
    REQUIRE(options != std::string::npos);
    return std::string_view(help).substr(options, help.find("\n\n", options) - options);
}
} // namespace

TEST_CASE("docs/doc.md's Usage block names the options the help names, `--` and the connection options (phase 9)") {
    const std::string doc = source_file("docs/doc.md");
    const auto start = doc.find("\n## Usage\n\n```\n");
    REQUIRE(start != std::string::npos);
    const auto body = start + std::string_view("\n## Usage\n\n```\n").size();
    const auto end = doc.find("```", body);
    REQUIRE(end != std::string::npos);
    const auto documented = option_names(std::string_view(doc).substr(body, end - body));

    const std::string help = usage();
    const auto helped = option_names(help_options(help));
    CHECK(helped.contains("--"));
    CHECK(helped.contains("--bind"));
    CHECK(helped.contains("--contimeout"));
    CHECK(helped.contains("--timeout"));
    CHECK_FALSE(helped.contains("--rclone"));
    // The doc's block leaves out what its first line and the commands show.
    for (const auto& name : helped) {
        if (name == "--file" || name == "--folder" || name == "--help" || name == "--version") continue;
        CHECK_MESSAGE(documented.contains(name), name);
    }
    for (const auto& name : documented) CHECK_MESSAGE(helped.contains(name), name);
}

TEST_CASE("every option the README's Basic usage mentions is one the help names") {
    const std::string readme = source_file("README.md");
    const auto start = readme.find("\n## Basic usage\n");
    REQUIRE(start != std::string::npos);
    const auto end = readme.find("\n## ", start + 1);
    REQUIRE(end != std::string::npos);
    const std::string_view section = std::string_view(readme).substr(start, end - start);
    const auto block = section.find("```\n");
    REQUIRE(block != std::string_view::npos);
    const auto block_end = section.find("```", block + 4);
    REQUIRE(block_end != std::string_view::npos);
    const auto listed = option_names(section.substr(block + 4, block_end - block - 4));

    const std::string help = usage();
    const auto helped = option_names(help_options(help));
    const auto spellings = option_names(help_options(help), true);
    CHECK(spellings.contains("-n"));
    CHECK(spellings.contains("--dry-run"));
    // Its options list, then every option its prose and examples use.
    CHECK(listed.size() >= 5);
    for (const auto& name : listed) CHECK_MESSAGE(helped.contains(name), name);
    const auto mentioned = mentioned_options(section);
    CHECK(mentioned.contains("--first"));
    CHECK(mentioned.contains("-f"));
    for (const auto& name : mentioned) CHECK_MESSAGE(spellings.contains(name), name);
}

TEST_CASE("mentioned_options finds options, not ranges or hyphenated words") {
    const auto found =
        mentioned_options("grab [-s|--file] x (`-n`) --type video,audio 1-5,8 case-sensitive\n- a\n[-- FLAGS]");
    CHECK(found == std::set<std::string>{"-s", "--file", "-n", "--type", "--"});
}
