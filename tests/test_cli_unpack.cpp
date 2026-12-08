#include "cli_console.hpp"
#include "cli_then.hpp"
#include "cli_unpack.hpp"
#include "existing.hpp"
#include "folder.hpp"
#include "folder_job.hpp"
#include "local_name.hpp"
#include "process.hpp"
#include "unpack_common.hpp"
#include "unpack_child.hpp"
#include "unpack_rows.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#ifdef _WIN32
#include <stdio.h> // NOLINT(modernize-deprecated-headers): the CRT's tmpfile_s, which <cstdio> doesn't name
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// The grab command's unpacking (cli_unpack.hpp; AFTER-DOWNLOAD.md 3.11): which sets a run completed,
// the exit code's precedence, clashes answered by --existing, the console or not at all, Ctrl+C, and
// the words, with a child of the test's own in place of `grab.exe unpack --for-window`, and what the
// run says read back from a file in place of the console.

using namespace grab;
namespace fs = std::filesystem;
using cli_unpack::FilePick;
using cli_unpack::Went;
using unpack_rows::Row;

namespace {

struct Dir {
    fs::path path;
    explicit Dir(std::string_view name) : path(fs::temp_directory_path() / "grab-tests-cli-unpack" / name) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Dir() {
        try {
            std::error_code ec;
            fs::remove_all(path, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
};

void put(const fs::path& p, std::string_view content = "x") {
    fs::create_directories(p.parent_path());
    REQUIRE(util::write_file_atomic(p, content));
}

using Event = std::function<void(const unpack::Event&)>;
using Result = std::function<unpack::Unpacked(const unpack::Request&, const Event&)>;

// The child's end with nothing more to tell.
Result ends(unpack::End end, std::string message) {
    return [end, message = std::move(message)](const unpack::Request&, const Event&) { return unpack::failure(end, message); };
}
Result unpacked(std::string message = "Unpacked show (3 parts): 1 file, 5 B, into the folder.") {
    return ends(unpack::End::done, std::move(message));
}
// Files of the archive already there that differ: the child lists them and ends.
Result clash(std::size_t more = 0) {
    return [more](const unpack::Request&, const Event& say) {
        say(unpack::Clashes{.files = {unpack::Clash{.entry = "a.txt",
                                                    .path = R"(E:\D\a.txt)",
                                                    .size = 7,
                                                    .modified = 1'700'000'000,
                                                    .folder = false,
                                                    .there_size = 5,
                                                    .there_modified = 1'600'000'000},
                                      unpack::Clash{.entry = "sub/b.txt",
                                                    .path = R"(E:\D\sub\b.txt)",
                                                    .size = 9,
                                                    .modified = std::nullopt,
                                                    .folder = true,
                                                    .there_size = 0,
                                                    .there_modified = std::nullopt}},
                            .more = more});
        return unpack::failure(unpack::End::clash, "2 files from the archive are already there, and they differ.");
    };
}

// A file in TEMP that is gone once closed: what a run says, in place of the console.
std::FILE* said_file() {
    std::FILE* f = nullptr;
#ifdef _WIN32
    if (tmpfile_s(&f) != 0) return nullptr;
#else
    f = std::tmpfile();
#endif
    return f;
}

// An unpacker with the test's child (`results`, one per run, the last again when they run out), its
// console (`answers`, the prompts kept), and what it says read back from a file.
struct Run {
    std::FILE* out = said_file(); // what it says, read back
    LiveLine line{out};
    std::stop_source stop;
    std::vector<Result> results{unpacked()};
    std::vector<unpack::Request> requests;
    std::vector<std::string> answers;
    std::vector<std::string> prompts;
    std::function<void()> on_ask; // inside each question, before its answer
    cli_unpack::Unpacker unpacker;

    explicit Run(bool console = false, std::optional<existing::Choice> existing = std::nullopt, unpack::Fate fate = unpack::Fate::keep,
                 cli_then::Busy* busy = nullptr)
        : unpacker(cli_unpack::Setup{.child =
                                         [this](const unpack::Request& r, const Event& say) {
                                             requests.push_back(r);
                                             const Result& result = results[std::min(requests.size(), results.size()) - 1];
                                             return result(r, say);
                                         },
                                     .existing = existing,
                                     .console = console,
                                     .ask = [this](const std::string& prompt) -> std::optional<std::string> {
                                         prompts.push_back(prompt);
                                         if (on_ask) on_ask();
                                         if (answers.empty()) return std::nullopt;
                                         std::string a = answers.front();
                                         answers.erase(answers.begin());
                                         return a;
                                     },
                                     .line = &line,
                                     .busy = busy,
                                     .stop = stop.get_token(),
                                     .fate = fate}) {
        REQUIRE(out != nullptr);
    }
    ~Run() {
        if (out != nullptr) std::fclose(out);
    }
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;

    // Everything it said so far.
    std::string said() {
        std::fflush(out);
        std::fseek(out, 0, SEEK_SET);
        std::string all;
        std::array<char, 4096> buf{};
        for (std::size_t n = 0; (n = std::fread(buf.data(), 1, buf.size(), out)) > 0;) all.append(buf.data(), n);
        std::fseek(out, 0, SEEK_END);
        return all;
    }
};

FilePick queued(const fs::path& target) {
    return FilePick{.target = target, .row = Row::queued, .fetched = false, .servers = false, .verified = false};
}

// Pick `k` ended done: fetched now (or "already there"), with the server's file at its name.
void done(std::vector<FilePick>& picks, std::size_t k, bool fetched = true) {
    put(picks[k].target);
    picks[k].row = Row::done;
    picks[k].fetched = fetched;
    picks[k].servers = true;
}

std::vector<std::string> part_names(const unpack::Request& r) {
    std::vector<std::string> out;
    for (const auto& p : r.parts) out.push_back(util::path_to_utf8(p.path.filename()));
    return out;
}

bool has(const std::string& all, std::string_view part) { return all.find(part) != std::string::npos; }

folder::File tree_file(std::string path, folder::State status = folder::State::done, bool fetched = true) {
    folder::File f = folder::make_file(std::move(path), 5, "2026-01-01T00:00:00Z");
    f.status = status;
    f.fetched = fetched;
    return f;
}

// A work folder as the child makes one (unpack::work_folder's name, grab's marker sealed for this user),
// which remove_work_folder takes.
fs::path work_folder(const fs::path& target, std::string_view base) {
    const fs::path work = unpack::work_folder(target, base, {});
    put(work / "files" / "half.mkv", "half of it");
    const auto sealed = util::protect_for_user(util::path_to_utf8(local::key(work.filename())), unpack::common::marker_purpose);
    REQUIRE(sealed);
    put(work / unpack::common::marker_file, std::format("{}\n{}\n", unpack::common::marker_head, util::base64_encode(*sealed)));
    REQUIRE(unpack::is_work_folder(work));
    return work;
}

// A Local\grab-busy name of the test's own: a test run must never hold another grab's queue end.
std::wstring own_mark() {
    static std::atomic<int> n{0};
    static const unsigned run = std::random_device{}();
    return std::format(L"Local\\grab-busy-test-unpack-{}-{}", run, ++n);
}

} // namespace

TEST_CASE("unpack, the command: the exit code's precedence is 130 > a download's failure > 7 > 0") {
    CHECK(cli_unpack::exit_code(0, false, false, false) == 0);
    CHECK(cli_unpack::exit_code(0, false, false, true) == cli_unpack::exit_unpack_failed);
    CHECK(cli_unpack::exit_unpack_failed == 7);
    CHECK(cli_unpack::exit_code(6, false, false, true) == 6);  // a download failed weighs more
    CHECK(cli_unpack::exit_code(6, false, false, false) == 6);
    CHECK(cli_unpack::exit_code(6, true, false, true) == proc::exit_stopped); // Ctrl+C weighs most
    CHECK(cli_unpack::exit_code(0, true, false, true) == proc::exit_stopped);
    CHECK(cli_unpack::exit_code(130, true, false, false) == proc::exit_stopped);
    CHECK(cli_unpack::exit_code(3, false, true, true) == 3);  // [q]uit at a download's question
    CHECK(cli_unpack::exit_code(0, false, true, true) == 3);  // [q]uit at an unpack's question
}

TEST_CASE("unpack, the command: a set split over file picks unpacks once, after the pick that completed it") {
    Dir d("split");
    const fs::path in = d.path / "dl";
    std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00"), queued(d.path / "other" / "x.txt"),
                                queued(in / "show.r01")};
    Run run(false, std::nullopt, unpack::Fate::recycle);
    done(picks, 0);
    CHECK(run.unpacker.after_file(picks, 0, {}) == Went::ok);
    CHECK(run.requests.empty()); // show.r00 and show.r01 still to come
    done(picks, 1);
    CHECK(run.unpacker.after_file(picks, 1, {}) == Went::ok);
    done(picks, 2);
    CHECK(run.unpacker.after_file(picks, 2, {}) == Went::ok); // another folder: nothing of the set's
    CHECK(run.requests.empty());
    done(picks, 3);
    CHECK(run.unpacker.after_file(picks, 3, {}) == Went::ok);
    REQUIRE(run.requests.size() == 1);
    const auto& r = run.requests.front();
    CHECK(part_names(r) == std::vector<std::string>{"show.rar", "show.r00", "show.r01"});
    CHECK(std::ranges::all_of(r.parts, [](const unpack::Source& p) { return p.own; }));
    CHECK(r.target == in.lexically_normal());
    CHECK(r.placement == unpack::Placement::lone);
    CHECK(r.existing == existing::Choice::ask);
    CHECK(r.fate == unpack::Fate::recycle); // gui.json's afterUnpack
    CHECK(has(run.said(), "  Unpacked show (3 parts): 1 file, 5 B, into the folder.\n"));
    // Each set once: the same pick's end again changes nothing.
    CHECK(run.unpacker.after_file(picks, 3, {}) == Went::ok);
    CHECK(run.requests.size() == 1);
    CHECK(run.unpacker.failures() == 0);
}

TEST_CASE("unpack, the command: only what this run downloaded; a part already there, a Skip or a failed pick keep it packed") {
    Dir d("own");
    const fs::path in = d.path / "dl";
    SUBCASE("every part already there: not unpacked, said why") {
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00")};
        Run run;
        done(picks, 0, false);
        done(picks, 1, false);
        CHECK(run.unpacker.after_file(picks, 1, {}) == Went::ok);
        CHECK(run.requests.empty());
        CHECK(has(run.said(), "grab: note: show not unpacked: its archives were already there\n"));
    }
    SUBCASE("a part on disk that no pick brought") {
        put(in / "show.r01");
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00")};
        Run run;
        done(picks, 0);
        done(picks, 1);
        CHECK(run.unpacker.after_file(picks, 1, {}) == Went::ok);
        CHECK(run.requests.empty());
        CHECK(has(run.said(), "grab: note: show not unpacked: show.r01 wasn't downloaded by this run\n"));
    }
    SUBCASE("a Skip that kept your file") {
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00")};
        Run run;
        done(picks, 0);
        put(picks[1].target);
        picks[1].row = Row::done; // skipped: your file is kept
        CHECK(run.unpacker.after_file(picks, 1, {}) == Went::ok);
        CHECK(run.requests.empty());
        CHECK(has(run.said(), "grab: note: show not unpacked: show.r00 wasn't downloaded by this run\n"));
    }
    SUBCASE("a part's pick failed: the set waits, nothing said") {
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00"), queued(in / "show.r01")};
        Run run;
        done(picks, 0);
        picks[1].row = Row::failed;
        done(picks, 2);
        CHECK(run.unpacker.after_file(picks, 2, {}) == Went::ok);
        CHECK(run.requests.empty());
        CHECK(run.said().empty());
    }
    SUBCASE("a pick's end as the sets see it: by where the file landed, not by the answer to the question") {
        // --existing both (or a Keep both for the rest) with nothing there: the server's file at its name.
        FilePick fresh = queued(in / "show.rar");
        cli_unpack::landed(fresh, fresh.target, false);
        CHECK(fresh.servers);
        CHECK(fresh.fetched);
        // Already there under the same answer: the server's file, not fetched now.
        FilePick there = queued(in / "show.rar");
        cli_unpack::landed(there, there.target, true);
        CHECK(there.servers);
        CHECK_FALSE(there.fetched);
        // A real Keep both: the server's file under a second name, yours at its name.
        FilePick second = queued(in / "show.rar");
        cli_unpack::landed(second, in / "show (2).rar", false);
        CHECK_FALSE(second.servers);
        CHECK(second.fetched);

        // --existing both, every part fetched with no clash: the set unpacks.
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00")};
        Run run(false, existing::Choice::keep_both);
        for (auto& pick : picks) {
            put(pick.target);
            pick.row = Row::done;
            cli_unpack::landed(pick, pick.target, false);
        }
        CHECK(run.unpacker.after_file(picks, 1, {}) == Went::ok);
        CHECK(run.requests.size() == 1);
    }
    SUBCASE("a gap in the parts' names fails the set before any child: exit code 7") {
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00"), queued(in / "show.r02")};
        Run run;
        done(picks, 0);
        done(picks, 1);
        done(picks, 2);
        CHECK(run.unpacker.after_file(picks, 2, {}) == Went::failed);
        CHECK(run.requests.empty());
        CHECK(run.unpacker.failures() == 1);
        const std::string said = run.said();
        CAPTURE(said);
        CHECK(said.starts_with("grab: error: unpacking show failed: "));
        CHECK(has(said, "show.r01"));
    }
}

TEST_CASE("unpack, the command: a folder pick's sets, each beside itself; at the top of a Save-to rule's own folder as lone archives") {
    Dir d("folder");
    folder::Tree tree;
    tree.files = {tree_file("Rel/rel.rar"), tree_file("Rel/rel.r00"), tree_file("Rel/Subs/subs.rar"), tree_file("top.zip"),
                  tree_file("Rel/rel.nfo")};
    for (const bool rule : {false, true}) {
        CAPTURE(rule);
        Run run;
        CHECK(run.unpacker.after_folder(cli_unpack::tree_entries(tree, {}), d.path, rule, {}) == Went::ok);
        REQUIRE(run.requests.size() == 3);
        for (const auto& r : run.requests) {
            const std::string first = util::path_to_utf8(r.parts.front().path.filename());
            CAPTURE(first);
            const bool top = first == "top.zip";
            CHECK(r.placement == (top && rule ? unpack::Placement::rule_folder : unpack::Placement::folder));
            CHECK(r.target == (first == "rel.rar"    ? (d.path / "Rel").lexically_normal()
                               : first == "subs.rar" ? (d.path / "Rel" / "Subs").lexically_normal()
                                                     : d.path.lexically_normal()));
        }
    }
    {
        // Other files of the folder failed: its whole sets unpack all the same, the one missing a part
        // waits (a later run fetches it), and nothing is said of it.
        folder::Tree failed = tree;
        failed.files[1].status = folder::State::failed;
        failed.files[1].fetched = false;
        Run run;
        CHECK(run.unpacker.after_folder(cli_unpack::tree_entries(failed, {}), d.path, false, {}) == Went::ok);
        REQUIRE(run.requests.size() == 2);
        for (const auto& r : run.requests) CHECK(util::path_to_utf8(r.parts.front().path.filename()) != "rel.rar");
        CHECK_FALSE(has(run.said(), "rel "));
        CHECK(run.unpacker.failures() == 0);
    }
    // A file of a set the folder found already there, or one skipped: that set is left alone.
    tree.files[3].fetched = false;
    tree.files[2].status = folder::State::skipped;
    Run run;
    CHECK(run.unpacker.after_folder(cli_unpack::tree_entries(tree, {}), d.path, false, {}) == Went::ok);
    REQUIRE(run.requests.size() == 1);
    CHECK(part_names(run.requests.front()) == std::vector<std::string>{"rel.rar", "rel.r00"});
    const std::string said = run.said();
    CHECK(has(said, "grab: note: top not unpacked: its archives were already there\n"));
    CHECK(has(said, "grab: note: subs not unpacked: subs.rar wasn't downloaded by this run\n"));
}

TEST_CASE("unpack, the command: files already there that differ: --existing answers them, else the console once per set, else skipped") {
    Dir d("clash");
    const fs::path in = d.path / "dl";
    std::vector<FilePick> picks{queued(in / "show.rar")};
    done(picks, 0);

    SUBCASE("--existing skip: the child has the answer from the start") {
        Run run(false, existing::Choice::skip);
        CHECK(run.unpacker.after_file(picks, 0, {}) == Went::ok);
        REQUIRE(run.requests.size() == 1);
        CHECK(run.requests.front().existing == existing::Choice::skip);
        CHECK(run.prompts.empty());
    }
    SUBCASE("a console: asked once, the answer goes to the child, the question lets Local\\grab-busy go") {
        cli_then::Busy busy(false, own_mark());
        busy.hold(true);
        Run run(true, std::nullopt, unpack::Fate::keep, &busy);
        run.results = {clash(1), unpacked()};
        run.answers = {"what", "k"}; // not an answer: asked again
        std::vector<bool> held;
        run.on_ask = [&] { held.push_back(busy.held()); };
        CHECK(run.unpacker.after_file(picks, 0, {}) == Went::ok);
        REQUIRE(run.requests.size() == 2);
        CHECK(run.requests[0].existing == existing::Choice::ask);
        CHECK(run.requests[1].existing == existing::Choice::keep_both);
        CHECK(run.prompts == std::vector<std::string>{"[r]eplace, [k]eep both, [s]kip, [q]uit: ", "[r]eplace, [k]eep both, [s]kip, [q]uit: "});
        CHECK(held == std::vector<bool>{false, false});
        CHECK(busy.held()); // held again after it
        const std::string said = run.said();
        CAPTURE(said);
        CHECK(has(said, "grab: 3 files from the archive show are already there and differ:\n"));
        CHECK(has(said, std::format("  a.txt  (yours: 5 B, {}; the archive's: 7 B, {})\n", util::local_date(1'600'000'000),
                                    util::local_date(1'700'000'000))));
        CHECK(has(said, "  sub/b.txt  (yours: a folder; the archive's: 9 B)\n"));
        CHECK(has(said, "  ... and 1 more\n"));
    }
    SUBCASE("for each set: another set asks again") {
        std::vector<FilePick> two{queued(in / "show.rar"), queued(in / "film.zip")};
        done(two, 0);
        done(two, 1);
        Run run(true);
        run.results = {clash(), unpacked(), clash(), unpacked()};
        run.answers = {"r", "s"};
        CHECK(run.unpacker.after_file(two, 1, {}) == Went::ok);
        REQUIRE(run.requests.size() == 4);
        CHECK(run.prompts.size() == 2);
        CHECK(run.requests[1].existing == existing::Choice::replace);
        CHECK(run.requests[3].existing == existing::Choice::skip);
    }
    SUBCASE("no console: skipped, said how to choose") {
        Run run;
        run.results = {clash(), unpacked()};
        CHECK(run.unpacker.after_file(picks, 0, {}) == Went::ok);
        REQUIRE(run.requests.size() == 2);
        CHECK(run.requests[1].existing == existing::Choice::skip);
        CHECK(run.prompts.empty());
        CHECK(has(run.said(), "grab: they are skipped; to say what to do without being asked, add --existing replace, both or skip\n"));
    }
    SUBCASE("[q]uit stops the run; Ctrl+C at the question too") {
        Run quit(true);
        quit.results = {clash()};
        quit.answers = {"q"};
        CHECK(quit.unpacker.after_file(picks, 0, {}) == Went::quit);
        CHECK(quit.requests.size() == 1);
        CHECK(quit.unpacker.failures() == 0);

        Run pressed(true);
        pressed.results = {clash()};
        pressed.on_ask = [&pressed] { pressed.stop.request_stop(); }; // Ctrl+C at the prompt: the input ends
        CHECK(pressed.unpacker.after_file(picks, 0, {}) == Went::stopped);
        CHECK(pressed.requests.size() == 1);
    }
}

TEST_CASE("unpack, the command: Ctrl+C during an unpack stops it and the run (130); a failure is 7; Can't unpack is a note") {
    Dir d("ends");
    const fs::path in = d.path / "dl";
    std::vector<FilePick> picks{queued(in / "show.rar")};
    done(picks, 0);

    // The child made its work folder, then Ctrl+C ended it: the folder goes.
    const fs::path work = work_folder(in, "show");
    Run stopped;
    stopped.results = {[&stopped, &work](const unpack::Request&, const Event& say) {
        say(unpack::Work{.path = work});
        stopped.stop.request_stop(); // Ctrl+C: run_child ends the child
        return unpack::failure(unpack::End::cancelled, "The unpack was stopped.");
    }};
    CHECK(stopped.unpacker.after_file(picks, 0, {}) == Went::stopped);
    CHECK(stopped.unpacker.failures() == 0);
    CHECK(has(stopped.said(), "  stopped while unpacking show\n"));
    CHECK(cli_unpack::exit_code(0, true, false, false) == proc::exit_stopped);
    CHECK_FALSE(fs::exists(work));
    CHECK(fs::exists(picks[0].target));

    // A child that ended by itself (done, or a clash's list) took care of its own: one it named stays.
    for (const unpack::End end : {unpack::End::done, unpack::End::clash}) {
        CAPTURE(unpack::end_name(end));
        const fs::path kept = work_folder(in, "show");
        Run run(false, existing::Choice::skip);
        run.results = {[&kept, end](const unpack::Request&, const Event& say) {
            say(unpack::Work{.path = kept});
            return unpack::failure(end, "It ended.");
        }};
        (void)run.unpacker.after_file(picks, 0, {});
        CHECK(run.requests.size() == 1);
        CHECK(unpack::is_work_folder(kept));
        CHECK(unpack::remove_work_folder(kept).empty());
    }

    Run failed;
    failed.results = {ends(unpack::End::failed, "Unpack failed: the archive is damaged (a checksum inside it doesn't match).")};
    CHECK(failed.unpacker.after_file(picks, 0, {}) == Went::failed);
    CHECK(failed.unpacker.failures() == 1);
    CHECK(has(failed.said(), "grab: error: unpacking show failed: the archive is damaged (a checksum inside it doesn't match).\n"));
    CHECK(cli_unpack::exit_code(0, false, false, failed.unpacker.failures() > 0) == 7);

    Run cannot;
    cannot.results = {ends(unpack::End::cannot, "Can't unpack: it's protected by a password. The archives are kept.")};
    CHECK(cannot.unpacker.after_file(picks, 0, {}) == Went::ok);
    CHECK(cannot.unpacker.failures() == 0);
    CHECK(has(cannot.said(), "grab: note: can't unpack show: it's protected by a password. The archives are kept.\n"));
    CHECK(cli_unpack::exit_code(0, false, false, cannot.unpacker.failures() > 0) == 0);
}

TEST_CASE("unpack, the command: a damaged part this run fetched is deleted for the same command to fetch again; one --verify proved stays") {
    Dir d("damaged");
    const fs::path in = d.path / "dl";
    for (const bool verified : {false, true}) {
        CAPTURE(verified);
        std::vector<FilePick> picks{queued(in / "show.rar"), queued(in / "show.r00")};
        done(picks, 0);
        done(picks, 1);
        picks[1].verified = verified;
        Run run;
        run.results = {[](const unpack::Request&, const Event&) {
            auto r = unpack::failure(unpack::End::failed, "Unpack failed: show.r00 doesn't match the release's .sfv.");
            r.damaged = {"show.r00"};
            return r;
        }};
        CHECK(run.unpacker.after_file(picks, 1, {}) == Went::failed);
        CHECK(fs::exists(in / "show.r00") == verified);
        CHECK(fs::exists(in / "show.rar"));
        CHECK(has(run.said(), verified ? "grab: error: unpacking show failed: show.r00 doesn't match the release's .sfv, and it is the "
                                         "same as the server's file: the release is damaged on the server.\n"
                                       : "grab: error: unpacking show failed: show.r00 is damaged: it doesn't match the release's "
                                         ".sfv, so it was deleted; the same command again downloads it again\n"));
    }
}

TEST_CASE("unpack, the command: a pick's entry stands for its file on disk, and an .sfv's names are read") {
    Dir d("entries");
    const fs::path in = d.path / "dl";
    put(in / "show.rar");
    put(in / "show.sfv", "show.rar 00000000\nshow.r00 00000000\n");
    put(in / "readme.txt");
    const std::vector<FilePick> picks{FilePick{.target = in / "SHOW.RAR", .row = Row::done, .fetched = true, .servers = true, .verified = false},
                                      queued(in / "show.r00"), queued(d.path / "elsewhere" / "show.r01")};
    const auto entries = cli_unpack::with_picks(picks, in, cli_unpack::on_disk(in));
    REQUIRE(entries.size() == 4);
    const auto at = [&](std::string_view name) {
        return std::ranges::find_if(entries, [&](const unpack_rows::Entry& e) { return util::to_lower(e.path) == name; });
    };
    REQUIRE(at("show.rar") != entries.end());
    CHECK(at("show.rar")->on_disk);
    CHECK(at("show.rar")->row == Row::done);
    CHECK(at("show.rar")->fetched);
    CHECK(at("show.rar")->ref == 0);
    REQUIRE(at("show.r00") != entries.end());
    CHECK_FALSE(at("show.r00")->on_disk);
    CHECK(at("show.r00")->row == Row::queued);
    CHECK(at("show.r00")->ref == 1);
    REQUIRE(at("show.sfv") != entries.end());
    CHECK(at("show.sfv")->sfv_names == std::vector<std::string>{"show.rar", "show.r00"});
    CHECK(at("show.sfv")->row == Row::none);
}

TEST_CASE("unpack, the command: the live line's words") {
    CHECK(cli_unpack::progress_words("show.s01e01.720p-grp", 21, std::nullopt) == "Unpacking show.s01e01.720p-grp (21 parts)");
    CHECK(cli_unpack::progress_words("show.s01e01.720p-grp", 21, unpack::Progress{.stage = unpack::Stage::unpack, .done = 45, .total = 100}) ==
          "Unpacking show.s01e01.720p-grp (21 parts) 45%");
    CHECK(cli_unpack::progress_words("show", 21, unpack::Progress{.stage = unpack::Stage::sfv, .done = 2, .total = 5}) ==
          "Checking show (21 parts) against its .sfv 40%");
    CHECK(cli_unpack::progress_words("show", 21, unpack::Progress{.stage = unpack::Stage::move, .done = 3, .total = 10}) ==
          "Unpacking show (21 parts): moving 3 of 10 files into place");
    CHECK(cli_unpack::progress_words("film", 1, unpack::Progress{.stage = unpack::Stage::unpack, .done = 7, .total = 7}) ==
          "Unpacking film (1 part) 100%");
    CHECK(cli_unpack::progress_words("film", 1, unpack::Progress{.stage = unpack::Stage::unpack, .done = 0, .total = 0}) ==
          "Unpacking film (1 part) 0%");
}
