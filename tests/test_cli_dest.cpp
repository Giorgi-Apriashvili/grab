// Where the grab command's downloads go (cli_dest.hpp; SAVETO.md 3.9, chunk 1c): DEST, which
// always wins; without it the save-to rules (the window's file, made here as the window makes a
// rule), the question for the picks under none, and with no terminal the error before the search
// (a server without rules) or after it (a pick under no rule). Every folder is below a scratch
// folder of the case's own (the runner's TEMP), and every server path is made up.

#include "cli_dest.hpp"
#include "saveto.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <istream>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace grab;
namespace fs = std::filesystem;

namespace {

// A folder of its own for each case, removed afterwards; the configuration's rules file in it.
struct Dir {
    fs::path dir;
    explicit Dir(const std::string& name) : dir(fs::temp_directory_path() / name) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
    }
    ~Dir() {
        try {
            std::error_code ec;
            fs::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
    [[nodiscard]] fs::path rules() const { return dir / "saveto"; }
};

// A rule made as the window makes one (saveto::update with saveto::add), `home` the login folder
// Browse learned (kept with the server's rules).
void add_rule(const fs::path& file, const std::string& server, const std::string& folder, const fs::path& to,
              const std::string& home = {}) {
    const auto done = saveto::update(file, [&](saveto::Rules& r) {
        return saveto::add(r, server, folder, util::path_to_utf8(to), home).transform([] { return true; });
    });
    REQUIRE_MESSAGE(done.error.empty(), done.error);
    REQUIRE(done.changed);
}

// A run's two steps with the search left out: before it, and after the pick of `paths`.
std::expected<std::vector<PickDest>, DestStop> run(const DestSetup& setup, const std::vector<std::string>& paths, bool folders,
                                                   const fs::path& cwd, std::istream& in, std::ostream& err) {
    const auto start = dest_start(setup, err);
    if (!start) return std::unexpected(start.error());
    return dest_of_picks(*start, setup, Picked{.paths = paths, .folders = folders, .mapping = {}, .cwd = cwd}, in, err);
}

// The stop a step ended the run with; nullopt when it went on.
template <class T> std::optional<DestStop> stopped(const std::expected<T, DestStop>& r) {
    return r ? std::nullopt : std::optional(r.error());
}

DestSetup setup_of(const Dir& d, bool interactive, bool dry_run = false) {
    return DestSetup{.dest = std::nullopt, .rules_file = d.rules(), .server = "Main", .interactive = interactive, .dry_run = dry_run};
}

PickDest by_rule(const fs::path& folder, const std::string& rule, bool dir_is_dest = false) {
    return PickDest{.folder = folder, .dir_is_dest = dir_is_dest, .rule = rule, .no_rule = false};
}

PickDest asked(const fs::path& folder, bool no_rule) { return PickDest{.folder = folder, .dir_is_dest = false, .rule = {}, .no_rule = no_rule}; }

std::string saving(const fs::path& folder, std::string_view rule) {
    return std::format("Saving to {} (save-to rule for {})\n", util::path_to_utf8(folder), rule);
}

} // namespace

TEST_CASE("grab without DEST: a pick under a save-to rule goes to its folder, the server's subfolders followed, and nothing is asked") {
    const Dir d("grab-test-cli-dest-rules");
    const fs::path series = d.dir / "Series";
    add_rule(d.rules(), "Main", "downloads/tv", series);
    add_rule(d.rules(), "Main", "downloads/tv/anime", d.dir / "Anime");
    add_rule(d.rules(), "Box", "downloads", d.dir / "Box"); // another server's
    for (const bool terminal : {true, false}) {
        CAPTURE(terminal);
        std::error_code ec;
        fs::remove_all(series, ec);
        fs::remove_all(d.dir / "Anime", ec);
        std::istringstream in; // nothing typed: a question would end the run
        std::ostringstream err;
        const auto got = run(setup_of(d, terminal),
                             {"downloads/tv/Lioness S03/ep08.mkv", "downloads/tv/Lioness S03/ep09.mkv", "downloads/tv/x.mkv",
                              "downloads/tv/anime/a/b.mkv"},
                             false, d.dir, in, err);
        REQUIRE(got.has_value());
        CHECK(*got == std::vector{by_rule(series / "Lioness S03", "downloads/tv"), by_rule(series / "Lioness S03", "downloads/tv"),
                                  by_rule(series, "downloads/tv"), by_rule(d.dir / "Anime" / "a", "downloads/tv/anime")});
        // Said once per folder, and nothing asked.
        CHECK(err.str() == saving(series / "Lioness S03", "downloads/tv") + saving(series, "downloads/tv") +
                               saving(d.dir / "Anime" / "a", "downloads/tv/anime"));
        // Made as DEST is.
        CHECK(fs::is_directory(series / "Lioness S03"));
        CHECK(fs::is_directory(d.dir / "Anime" / "a"));
        CHECK(why_text(got->front()) == "save-to rule for downloads/tv");
    }

    // Folders (-f): one inside the rule's folder lands in its target, the rule's own folder into it.
    std::istringstream in;
    std::ostringstream err;
    const auto folders = run(setup_of(d, false), {"downloads/tv/Show A", "downloads/tv", "downloads/tv/anime/Season 1"}, true, d.dir, in, err);
    REQUIRE(folders.has_value());
    CHECK(*folders == std::vector{by_rule(series, "downloads/tv"), by_rule(series, "downloads/tv", true), by_rule(d.dir / "Anime", "downloads/tv/anime")});
    CHECK(err.str() == saving(series, "downloads/tv") + saving(d.dir / "Anime", "downloads/tv/anime"));
}

TEST_CASE("grab without DEST: only the picks under no save-to rule are asked about; with no terminal, the error after the search") {
    const Dir d("grab-test-cli-dest-rest");
    const fs::path series = d.dir / "Series";
    const fs::path work = d.dir / "Work";
    add_rule(d.rules(), "Main", "downloads/tv", series);
    const std::vector<std::string> mixed{"downloads/tv/x.mkv", "downloads/film/y.mkv", "z.mkv"};

    SUBCASE("a terminal: one question for the other picks") {
        std::istringstream in(util::path_to_utf8(work) + "\n");
        std::ostringstream err;
        const auto got = run(setup_of(d, true), mixed, false, d.dir, in, err);
        REQUIRE(got.has_value());
        CHECK(*got == std::vector{by_rule(series, "downloads/tv"), asked(work, true), asked(work, true)});
        CHECK(err.str() == saving(series, "downloads/tv") + std::format("Save the other 2 to folder (Enter = {}): ", util::path_to_utf8(d.dir)));
        CHECK(fs::is_directory(work));
        CHECK(why_text((*got)[1]) == "no save-to rule");
        // One other pick.
        std::istringstream enter("\n");
        std::ostringstream one;
        const auto two = run(setup_of(d, true), {"downloads/tv/x.mkv", "z.mkv"}, false, d.dir, enter, one);
        REQUIRE(two.has_value());
        CHECK(*two == std::vector{by_rule(series, "downloads/tv"), asked(d.dir, true)});
        CHECK(one.str().ends_with(std::format("Save the other one to folder (Enter = {}): ", util::path_to_utf8(d.dir))));
    }
    SUBCASE("a terminal, and no pick under a rule: the question as before rules") {
        std::istringstream in("\n");
        std::ostringstream err;
        const auto got = run(setup_of(d, true), {"downloads/film/y.mkv", "z.mkv"}, false, d.dir, in, err);
        REQUIRE(got.has_value());
        CHECK(*got == std::vector{asked(d.dir, true), asked(d.dir, true)});
        CHECK(err.str() == std::format("Save to folder (Enter = {}): ", util::path_to_utf8(d.dir)));
    }
    SUBCASE("the question left unanswered: a usage error, nothing made") {
        std::istringstream in;
        std::ostringstream err;
        const auto got = run(setup_of(d, true), mixed, false, d.dir, in, err);
        CHECK(stopped(got) == DestStop::usage);
        CHECK(err.str().ends_with("grab: error: aborted (no destination given)\n"));
        CHECK_FALSE(fs::exists(series));
    }
    SUBCASE("no terminal: the error names the picks under no rule, after the search; nothing made") {
        std::istringstream in;
        std::ostringstream err;
        const auto got = run(setup_of(d, false), mixed, false, d.dir, in, err);
        CHECK(stopped(got) == DestStop::usage);
        CHECK(err.str() == "grab: error: no DEST given, 2 picks have no save-to rule, and there is no terminal to ask; pass DEST, "
                           "e.g. grab NAME E:\\Downloads\n");
        CHECK_FALSE(fs::exists(series));
        std::ostringstream one;
        CHECK_FALSE(run(setup_of(d, false), {"downloads/tv/x.mkv", "z.mkv"}, false, d.dir, in, one).has_value());
        CHECK(one.str().ends_with("grab: error: no DEST given, 1 pick has no save-to rule, and there is no terminal to ask; pass DEST, "
                                  "e.g. grab NAME E:\\Downloads\n"));
    }
}

TEST_CASE("grab without DEST on a server without save-to rules, or with DEST: as before rules") {
    const Dir d("grab-test-cli-dest-none");
    const fs::path series = d.dir / "Series";
    add_rule(d.rules(), "Box", "downloads/tv", series); // only another server has rules
    const std::vector<std::string> picks{"downloads/tv/x.mkv", "y.mkv"};

    // No terminal: the error before the search, as it always was.
    std::ostringstream early;
    CHECK(stopped(dest_start(setup_of(d, false), early)) == DestStop::usage);
    CHECK(early.str() == "grab: error: no DEST given and no terminal to ask for one; pass DEST, e.g. grab NAME E:\\Downloads\n");

    // A terminal: the question for every pick, Enter = the current folder.
    std::istringstream enter("\n");
    std::ostringstream err;
    const auto got = run(setup_of(d, true), picks, false, d.dir, enter, err);
    REQUIRE(got.has_value());
    CHECK(*got == std::vector{asked(d.dir, false), asked(d.dir, false)});
    CHECK(err.str() == std::format("Save to folder (Enter = {}): ", util::path_to_utf8(d.dir)));
    CHECK(why_text(got->front()).empty());

    // DEST wins over the rules, with or without a terminal: every pick there, nothing read or said.
    add_rule(d.rules(), "Main", "downloads/tv", series);
    for (const bool dry : {false, true}) {
        CAPTURE(dry);
        const fs::path given = d.dir / (dry ? "Dry" : "Given");
        DestSetup setup = setup_of(d, false, dry);
        setup.dest = given;
        std::istringstream none;
        std::ostringstream said;
        const auto into = run(setup, picks, false, d.dir, none, said);
        REQUIRE(into.has_value());
        CHECK(*into == std::vector{asked(given, false), asked(given, false)});
        CHECK(said.str().empty());
        CHECK(fs::is_directory(given) == !dry); // -n makes nothing
        CHECK_FALSE(fs::exists(series));
    }
}

TEST_CASE("grab without DEST: a save-to rules file that can't be read is a note, and the run goes on without rules, the file left as it is") {
    const Dir d("grab-test-cli-dest-unreadable");
    const std::string damaged = "grab-saveto-sealed 1\nnot sealed for anybody";
    {
        std::ofstream(d.rules(), std::ios::binary) << damaged;
    }
    const std::string note =
        "grab: note: the save-to rules couldn't be read (it can't be decrypted: another Windows account's, or damaged); going on without them\n";
    std::ostringstream early;
    CHECK(stopped(dest_start(setup_of(d, false), early)) == DestStop::usage);
    CHECK(early.str() == note + "grab: error: no DEST given and no terminal to ask for one; pass DEST, e.g. grab NAME E:\\Downloads\n");
    std::istringstream enter("\n");
    std::ostringstream err;
    const auto got = run(setup_of(d, true), {"downloads/tv/x.mkv"}, false, d.dir, enter, err);
    REQUIRE(got.has_value());
    CHECK(*got == std::vector{asked(d.dir, false)});
    CHECK(err.str() == note + std::format("Save to folder (Enter = {}): ", util::path_to_utf8(d.dir)));
    // Only the window moves a damaged file aside.
    CHECK(util::read_file(d.rules()) == damaged);
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(d.dir)) ++files;
    CHECK(files == 1);
}

TEST_CASE("grab without DEST: a path from / goes by a rule made relative, through the login folder kept with the rules") {
    const Dir d("grab-test-cli-dest-home");
    const fs::path series = d.dir / "Series";
    add_rule(d.rules(), "Main", "downloads/tv", series, "/home/u");
    std::istringstream in;
    std::ostringstream err;
    const auto got = run(setup_of(d, false), {"/home/u/downloads/tv/Lioness S03/ep08.mkv", "/home/u/downloads/tv/../tv/x.mkv"}, false,
                         d.dir, in, err);
    REQUIRE(got.has_value());
    CHECK(*got == std::vector{by_rule(series / "Lioness S03", "downloads/tv"), by_rule(series, "downloads/tv")});
    // Another account's folder of that name isn't the rule's.
    std::ostringstream other;
    CHECK_FALSE(run(setup_of(d, false), {"/home/v/downloads/tv/x.mkv"}, false, d.dir, in, other).has_value());
    CHECK(other.str().contains("1 pick has no save-to rule"));
}

TEST_CASE("grab without DEST: a rule's folder that is a file, or on a drive that isn't there, stops the run before anything is made") {
    const Dir d("grab-test-cli-dest-refused");
    const fs::path series = d.dir / "Series";
    add_rule(d.rules(), "Main", "downloads/tv", series);
    const auto refused = [&](const std::vector<std::string>& paths) {
        std::istringstream in;
        std::ostringstream err;
        const auto got = run(setup_of(d, true), paths, false, d.dir, in, err);
        CHECK(stopped(got) == DestStop::config);
        return err.str();
    };
    {
        std::ofstream(series) << "x";
    }
    CHECK(refused({"downloads/tv/x.mkv", "y.mkv"}) ==
          std::format("grab: error: {0} is a file, not a folder, so nothing was downloaded: the rule for downloads/tv saves to {0}.\n",
                      util::path_to_utf8(series)));
    fs::remove(series);
    fs::create_directories(series);
    {
        std::ofstream(series / "Lioness S03") << "x";
    }
    CHECK(refused({"downloads/tv/Lioness S03/ep08.mkv"}) ==
          std::format("grab: error: {} is a file, not a folder, so nothing was downloaded: the rule for downloads/tv saves to {}.\n",
                      util::path_to_utf8(series / "Lioness S03"), util::path_to_utf8(series)));

    // A drive letter with nothing behind it here.
    const auto missing = [] {
        for (char c = 'Z'; c >= 'D'; --c) {
            std::error_code ec;
            if (!fs::exists(util::path_from_utf8(std::format("{}:\\", c)), ec)) return std::string(1, c);
        }
        return std::string();
    }();
    REQUIRE_FALSE(missing.empty());
    add_rule(d.rules(), "Main", "downloads/film", util::path_from_utf8(missing + ":\\Films"));
    CHECK(refused({"downloads/film/F/f.mkv", "downloads/tv/x.mkv"}) ==
          std::format("grab: error: {0}: isn't there, so nothing was downloaded: the rule for downloads/film saves to {0}:\\Films. "
                      "Plug the drive in, or pass DEST to save elsewhere.\n",
                      missing));
}

TEST_CASE("grab -n without DEST: where each pick would go and why, and nothing made on disk") {
    const Dir d("grab-test-cli-dest-dry");
    const fs::path series = d.dir / "Series";
    const fs::path work = d.dir / "Work";
    add_rule(d.rules(), "Main", "downloads/tv", series);
    std::istringstream in(util::path_to_utf8(work) + "\n");
    std::ostringstream err;
    const auto got = run(setup_of(d, true, true), {"downloads/tv/Lioness S03/ep08.mkv", "film.mkv"}, false, d.dir, in, err);
    REQUIRE(got.has_value());
    CHECK(*got == std::vector{by_rule(series / "Lioness S03", "downloads/tv"), asked(work, true)});
    CHECK(err.str() == saving(series / "Lioness S03", "downloads/tv") +
                           std::format("Save the other one to folder (Enter = {}): ", util::path_to_utf8(d.dir)));
    CHECK(why_text((*got)[0]) == "save-to rule for downloads/tv");
    CHECK(why_text((*got)[1]) == "no save-to rule");
    CHECK_FALSE(fs::exists(series));
    CHECK_FALSE(fs::exists(work));
}

TEST_CASE("grab's log says a run went by save-to rules, and how many picks a rule chose; nothing when none did") {
    const std::vector going{by_rule("E:\\Series\\Lioness S03", "downloads/tv"), asked("E:\\Work", true),
                            by_rule("E:\\Films", "downloads/film", true)};
    CHECK(rules_log("Main", going) == std::vector<std::string>{"-> by rules", "Main", "2 of 3 picks"});
    CHECK(rules_log("Main", std::vector{asked("E:\\Work", true)}).empty());
    CHECK(rules_log("Main", std::vector{asked("E:\\Typed", false), asked("E:\\Typed", false)}).empty());
    CHECK(rules_log("Main", {}).empty());
}
