// "When done" per download (src/after_done.cpp; AFTER-DOWNLOAD.md section 9, chunk 7a): what a row's
// result is, whether Move, Open and Show run when it ends, which rows take a change, which bring
// archives, and the rows' "after" data and notification. The window (app_after.cpp) acts on these.

#include "after_done.hpp"
#include "json.hpp"
#include "unpack_rows.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <ostream> // IWYU pragma: keep (doctest prints std::string through it)
#include <string>
#include <vector>

using namespace grab;
using after_done::Choices;
using after_done::End;
using after_done::Stage;
using unpack_rows::State;
namespace fs = std::filesystem;

namespace {

fs::path file_dl() { return "E:\\Downloads\\film.mkv"; }
fs::path folder_dl() { return "E:\\Downloads\\Film.2024-GRP"; }
fs::path series() { return "E:\\Series"; }

Choices all() { return Choices{.open = true, .show = true, .move_to = series()}; }

bool never(const fs::path&) { return false; }

after_done::Row file_row(End end, const std::vector<State>& sets) {
    return after_done::Row{.folder = false,
                           .end = end,
                           .sets = sets,
                           .download = file_dl(),
                           .kept_own = false,
                           .unpacked = {},
                           .unpacked_folder = false,
                           .rule_folder = false,
                           .others_inside = false};
}

after_done::Row folder_row(End end, const std::vector<State>& sets) {
    auto r = file_row(end, sets);
    r.folder = true;
    r.download = folder_dl();
    return r;
}

} // namespace

TEST_CASE("when done: the result is what was unpacked, else the download itself") {
    // Nothing unpacked: the file.
    const std::vector<State> none;
    auto p = after_done::plan(file_row(End::done, none), all(), never);
    CHECK_FALSE(p.wait);
    CHECK(p.result == file_dl());
    CHECK_FALSE(p.folder);
    CHECK(p.move);
    CHECK(p.open);
    CHECK(p.show);
    CHECK(p.shown == file_dl());
    CHECK(p.not_moved.empty());
    CHECK(p.not_opened.empty());

    // A good unpack: the one file it came to, or the folder of its own.
    const std::vector<State> unpacked{State::done};
    auto row = file_row(End::done, unpacked);
    row.unpacked = "E:\\Downloads\\film.2024.mkv";
    p = after_done::plan(row, all(), never);
    CHECK(p.result == row.unpacked);
    CHECK_FALSE(p.folder);
    CHECK(p.shown == row.unpacked);
    row.unpacked = "E:\\Downloads\\photos";
    row.unpacked_folder = true;
    p = after_done::plan(row, all(), never);
    CHECK(p.result == row.unpacked);
    CHECK(p.folder);

    // Left alone (Unpack off, not grab's own): the download.
    const std::vector<State> left{State::skipped};
    row = file_row(End::done, left);
    row.unpacked = "E:\\Downloads\\stale.mkv"; // not this run's: the set wasn't unpacked
    p = after_done::plan(row, all(), never);
    CHECK(p.result == file_dl());

    // A folder download: its own folder, with what unpacked inside it.
    p = after_done::plan(folder_row(End::done, unpacked), all(), never);
    CHECK(p.result == folder_dl());
    CHECK(p.folder);
    CHECK(p.move);
    CHECK(p.open);

    // Skip kept the user's own file: nothing of grab's to move or open; Show still shows it.
    row = file_row(End::done, none);
    row.kept_own = true;
    p = after_done::plan(row, all(), never);
    CHECK(p.result.empty());
    CHECK_FALSE(p.move);
    CHECK(p.not_moved == "Not moved: Skip kept your own file there.");
    CHECK_FALSE(p.open);
    CHECK(p.not_opened == "Not opened: Skip kept your own file there.");
    CHECK(p.show);
    CHECK(p.shown == file_dl());
}

TEST_CASE("when done: a failed or cancelled row runs none, and nothing chosen runs nothing") {
    const std::vector<State> none;
    for (const auto& row : {file_row(End::other, none), folder_row(End::other, none)}) {
        const auto p = after_done::plan(row, all(), never);
        CHECK_FALSE(p.wait);
        CHECK_FALSE(p.move);
        CHECK_FALSE(p.open);
        CHECK_FALSE(p.show);
        CHECK(p.not_moved.empty());
        CHECK(p.not_opened.empty());
    }
    const auto p = after_done::plan(file_row(End::done, none), Choices{}, never);
    CHECK_FALSE(p.move);
    CHECK_FALSE(p.open);
    CHECK_FALSE(p.show);
}

TEST_CASE("when done: it waits while one of its sets isn't over") {
    for (const State s : {State::parts, State::turn, State::running, State::paused}) {
        const std::vector<State> sets{State::done, s};
        CAPTURE(static_cast<int>(s));
        const auto p = after_done::plan(folder_row(End::done, sets), all(), never);
        CHECK(p.wait);
        CHECK_FALSE(p.move);
        CHECK_FALSE(p.open);
        CHECK_FALSE(p.show);
    }
    // Over: done, left alone.
    const std::vector<State> over{State::done, State::skipped};
    CHECK_FALSE(after_done::plan(folder_row(End::done, over), all(), never).wait);
}

TEST_CASE("when done: an unpack that failed, can't be done or was cancelled skips Move and Open; Show runs") {
    struct Case {
        State state;
        const char* moved;
        const char* opened;
    };
    for (const auto& c : {Case{.state = State::failed, .moved = "Not moved: the unpack failed.", .opened = "Not opened: the unpack failed."},
                          Case{.state = State::cannot, .moved = "Not moved: it can't be unpacked.", .opened = "Not opened: it can't be unpacked."},
                          Case{.state = State::cancelled, .moved = "Not moved: the unpack was cancelled.", .opened = "Not opened: the unpack was cancelled."}}) {
        CAPTURE(c.moved);
        const std::vector<State> sets{State::done, c.state};
        auto row = file_row(End::done, sets);
        row.unpacked = "E:\\Downloads\\film.2024.mkv";
        const auto p = after_done::plan(row, all(), never);
        CHECK_FALSE(p.wait);
        CHECK_FALSE(p.move);
        CHECK(p.not_moved == c.moved);
        CHECK_FALSE(p.open);
        CHECK(p.not_opened == c.opened);
        CHECK(p.show);
        CHECK(p.shown == file_dl()); // the download, where Retry unpack finds it
        // A folder download alike.
        const auto f = after_done::plan(folder_row(End::done, sets), all(), never);
        CHECK_FALSE(f.move);
        CHECK_FALSE(f.open);
        CHECK(f.show);
        CHECK(f.shown == folder_dl());
    }
}

TEST_CASE("when done: a folder that failed because of some files opens and shows what it has, and doesn't move") {
    // A set missing one of the failed files waits for the folder's Retry, not this end; one unpacking
    // holds it.
    const std::vector<State> unpacking{State::done, State::running};
    CHECK(after_done::plan(folder_row(End::folder_failed, unpacking), all(), never).wait);
    const std::vector<State> sets{State::done, State::parts};
    const auto p = after_done::plan(folder_row(End::folder_failed, sets), all(), never);
    CHECK_FALSE(p.wait);
    CHECK_FALSE(p.move);
    CHECK(p.not_moved == "Not moved: some of its files failed. It moves once Retry brings them in.");
    CHECK(p.open);
    CHECK(p.result == folder_dl());
    CHECK(p.show);
    CHECK(p.shown == folder_dl());
}

TEST_CASE("when done: a program is never opened by itself; a folder always opens in Explorer") {
    const std::vector<State> none;
    const auto programs = [](const fs::path& p) { return p.extension() == ".exe"; };
    auto row = file_row(End::done, none);
    row.download = "E:\\Downloads\\setup.exe";
    auto p = after_done::plan(row, all(), programs);
    CHECK_FALSE(p.open);
    CHECK(p.not_opened == after_done::program_words);
    CHECK(p.not_opened == "Not opened: it's a program. Open it from the row.");
    CHECK(p.move); // it still moves and shows
    CHECK(p.show);
    // A folder named like a program is a folder.
    auto folder = folder_row(End::done, none);
    folder.download = "E:\\Downloads\\tool.exe";
    p = after_done::plan(folder, all(), programs);
    CHECK(p.open);
}

TEST_CASE("when done: a Save-to rule's own folder isn't moved") {
    const std::vector<State> none;
    auto row = folder_row(End::done, none);
    row.rule_folder = true;
    row.download = series();
    const auto p = after_done::plan(row, Choices{.open = true, .show = true, .move_to = "E:\\Elsewhere"}, never);
    CHECK_FALSE(p.move);
    CHECK(p.not_moved == "Not moved: it went into a Save-to rule's own folder, which other downloads share.");
    CHECK(p.open);
    CHECK(p.show);
}

TEST_CASE("when done: the changes the page sends, and which rows take one") {
    using after_done::What;
    for (const What w : {What::unpack, What::open, What::show, What::move_to}) {
        CHECK(after_done::parse_what(after_done::what_name(w)) == w);
    }
    CHECK(after_done::what_name(What::move_to) == "moveTo");
    CHECK_FALSE(after_done::parse_what("whenDone").has_value());
    CHECK_FALSE(after_done::parse_what("Open").has_value());
    using after_done::Status;
    // Unfinished downloads take every change; uploads and finished rows none.
    for (const Status st : {Status::queued, Status::running, Status::paused, Status::failed}) {
        CAPTURE(static_cast<int>(st));
        CHECK(after_done::unfinished(st));
        for (const What w : {What::unpack, What::open, What::show, What::move_to}) {
            CHECK(after_done::takes(w, true, false, st, std::nullopt));
            CHECK(after_done::takes(w, false, false, st, false));
            CHECK_FALSE(after_done::takes(w, true, true, st, true)); // an upload
        }
    }
    for (const Status st : {Status::done, Status::cancelled, Status::skipped}) {
        CAPTURE(static_cast<int>(st));
        CHECK_FALSE(after_done::unfinished(st));
        for (const What w : {What::unpack, What::open, What::show, What::move_to}) CHECK_FALSE(after_done::takes(w, true, false, st, true));
    }
    // Unpack on only where archives may come: unknown (a folder not listed yet) counts as may.
    CHECK(after_done::takes(What::unpack, true, false, Status::running, true));
    CHECK(after_done::takes(What::unpack, true, false, Status::running, std::nullopt));
    CHECK_FALSE(after_done::takes(What::unpack, true, false, Status::running, false));
    CHECK(after_done::takes(What::unpack, false, false, Status::running, false)); // off: every row
    CHECK(after_done::takes(What::open, true, false, Status::running, false));
    CHECK(Choices{.open = false, .show = false, .move_to = series()}.any());
    CHECK_FALSE(Choices{}.any());
}

TEST_CASE("when done: which downloads bring archives, by name") {
    for (const char* name : {"show.rar", "Show.Part01.RAR", "show.part2.rar", "show.r00", "show.r37", "show.s04", "x.z01",
                             "photos.zip", "a.7z", "a.7z.001", "a.zip.002", "dir/sub/show.rar", "dir\\show.r01"}) {
        CAPTURE(name);
        CHECK(after_done::brings_archive(name));
    }
    for (const char* name : {"film.mkv", "comic.cbr", "book.epub", "show.sfv", "show.nfo", ".rar", "x.r5", "x.r100",
                             "x.001", "x.q01", "notes.7zip", "archive.tar.gz", "x.r0a", ""}) {
        CAPTURE(name);
        CHECK_FALSE(after_done::brings_archive(name));
    }
    const std::vector<std::string> release{"Film/film.nfo", "Film/film.r00", "Film/Sample/film-sample.mkv"};
    const std::vector<std::string> media{"Film/film.mkv", "Film/film.nfo"};
    CHECK(after_done::brings_archives(release));
    CHECK_FALSE(after_done::brings_archives(media));
    CHECK_FALSE(after_done::brings_archives(std::vector<std::string>{}));
}

TEST_CASE("when done: its stages") {
    for (const Stage s : {Stage::sets, Stage::turn, Stage::moving, Stage::paused}) CHECK(after_done::pending(s));
    for (const Stage s : {Stage::none, Stage::moved, Stage::not_moved, Stage::done, Stage::cancelled}) {
        CHECK_FALSE(after_done::pending(s));
    }
    CHECK(after_done::busy(Stage::turn));
    CHECK(after_done::busy(Stage::moving));
    CHECK_FALSE(after_done::busy(Stage::sets)); // its sets hold the queue while they unpack
    CHECK_FALSE(after_done::busy(Stage::paused));
    CHECK(after_done::state_name(Stage::none).empty());
    CHECK(after_done::state_name(Stage::sets) == "unpack");
    CHECK(after_done::state_name(Stage::not_moved) == "notMoved");
}

TEST_CASE("when done: the row's after data") {
    after_done::View v{.unpack = true,
                       .choices = Choices{.open = true, .show = false, .move_to = {}},
                       .stage = Stage::none,
                       .done = 0,
                       .total = 0,
                       .to = {},
                       .error = {},
                       .note = {},
                       .restart = false};
    CHECK(json::stringify(after_done::row_json(v)) == R"({"unpack":true,"open":true,"show":false,"moveTo":null})");
    v.choices.move_to = series();
    v.stage = Stage::moving;
    v.done = 45;
    v.total = 100;
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"unpack":true,"open":true,"show":false,"moveTo":"E:\\Series","state":"moving","done":45,"total":100})");
    v.stage = Stage::paused;
    v.restart = true;
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"unpack":true,"open":true,"show":false,"moveTo":"E:\\Series","state":"paused","done":45,"total":100,"restart":true})");
    v.stage = Stage::moved;
    v.to = "E:\\Series\\film.mkv";
    v.note = "Not opened: it's a program. Open it from the row.";
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"unpack":true,"open":true,"show":false,"moveTo":"E:\\Series","state":"moved","to":"E:\\Series\\film.mkv","note":"Not opened: it's a program. Open it from the row."})");
    v.stage = Stage::not_moved;
    v.error = "Not moved: E:\\Series isn't there.";
    v.note.clear();
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"unpack":true,"open":true,"show":false,"moveTo":"E:\\Series","state":"notMoved","error":"Not moved: E:\\Series isn't there."})");
    CHECK(after_done::clash_words("film.mkv", "E:\\Series") ==
          "film.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
}

TEST_CASE("when done: the Downloaded notification says where it moved") {
    const unpack_rows::Notice plain{.title = "Downloaded", .text = "film.mkv", .ok = true};
    const unpack_rows::Notice unpacked{.title = "Downloaded and unpacked", .text = "film", .ok = true};
    const unpack_rows::Notice not_unpacked{.title = "Downloaded; not unpacked", .text = "film\nThe archive is damaged.", .ok = false};
    // The folder in the text: the title has room for few characters.
    auto n = after_done::notice(plain, Stage::moved, series(), {});
    CHECK(n.title == "Downloaded and moved");
    CHECK(n.text == "film.mkv\nMoved to E:\\Series");
    CHECK(n.ok);
    n = after_done::notice(unpacked, Stage::moved, series(), {});
    CHECK(n.title == "Downloaded, unpacked and moved");
    CHECK(n.text == "film\nMoved to E:\\Series");
    // Its Move waits with its question: said now, with the question.
    n = after_done::notice(plain, Stage::paused, series(), "film.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
    CHECK(n.title == "Downloaded; not moved yet");
    CHECK(n.text == "film.mkv\nfilm.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
    CHECK(n.ok);
    CHECK(after_done::notice(unpacked, Stage::paused, series(), "x").title == "Downloaded and unpacked; not moved yet");
    // Cancelled: the download's own, nothing of a Move.
    n = after_done::notice(unpacked, Stage::cancelled, {}, {});
    CHECK(n.title == "Downloaded and unpacked");
    CHECK(n.text == "film");
    n = after_done::notice(plain, Stage::not_moved, series(), "Not moved: E:\\Series isn't there.");
    CHECK(n.title == "Downloaded; not moved");
    CHECK(n.text == "film.mkv\nNot moved: E:\\Series isn't there.");
    CHECK_FALSE(n.ok);
    // The unpack's failure says why already.
    n = after_done::notice(not_unpacked, Stage::not_moved, series(), "Not moved: the unpack failed.");
    CHECK(n.title == "Downloaded; not unpacked");
    CHECK(n.text == not_unpacked.text);
    n = after_done::notice(plain, Stage::done, {}, {});
    CHECK(n.title == "Downloaded");
}

TEST_CASE("when done: a good unpack that placed nothing new neither moves nor opens the archive") {
    const std::vector<State> unpacked{State::done};
    auto row = file_row(End::done, unpacked); // Item::unpacked empty: every file was there already
    const auto p = after_done::plan(row, all(), never);
    CHECK_FALSE(p.wait);
    CHECK_FALSE(p.move);
    CHECK(p.not_moved == "Not moved: its files were already unpacked there.");
    CHECK_FALSE(p.open);
    CHECK(p.not_opened == "Not opened: its files were already unpacked there.");
    CHECK(p.show);
    CHECK(p.shown == file_dl());
}

TEST_CASE("when done: another download still going into it keeps it from moving") {
    const std::vector<State> none;
    for (auto row : {file_row(End::done, none), folder_row(End::done, none)}) {
        row.others_inside = true;
        const auto p = after_done::plan(row, all(), never);
        CHECK_FALSE(p.move);
        CHECK(p.not_moved == "Not moved: another download still goes into it.");
        CHECK(p.open); // it opens and shows where it is
        CHECK(p.show);
    }
}

TEST_CASE("when done: how a download's end counts") {
    using after_done::Status;
    CHECK(after_done::end_of(Status::done, false, false, 0) == End::done);
    CHECK(after_done::end_of(Status::done, true, false, 0) == End::done);
    // A folder that failed with some files in, and no try waiting for it: what it has.
    CHECK(after_done::end_of(Status::failed, true, false, 3) == End::folder_failed);
    // A try waits for it (its end isn't this one), or nothing came: nothing runs.
    CHECK(after_done::end_of(Status::failed, true, true, 3) == End::other);
    CHECK(after_done::end_of(Status::failed, true, false, 0) == End::other);
    CHECK(after_done::end_of(Status::failed, false, false, 1) == End::other); // a file that failed
    for (const Status st : {Status::cancelled, Status::paused, Status::skipped, Status::queued, Status::running}) {
        CHECK(after_done::end_of(st, true, false, 5) == End::other);
    }
    // Back from a restart, nothing runs by itself, unless an update's restart let it go on.
    CHECK(after_done::held_after_restart(true, false));
    CHECK_FALSE(after_done::held_after_restart(true, true));
    CHECK_FALSE(after_done::held_after_restart(false, false));
}

TEST_CASE("when done: paths below a moved place follow it") {
    const fs::path from = "D:\\TV\\Show";
    const fs::path to = "E:\\Series\\Show";
    CHECK(after_done::rebase(from, from, to) == to);                                  // the result itself
    CHECK(after_done::rebase("d:\\tv\\show\\", from, to) == to);                        // case, a separator at its end
    CHECK(after_done::rebase("D:\\TV\\Show\\s01\\e01.mkv", from, to) == to / "s01" / "e01.mkv");
    CHECK(after_done::rebase("d:\\tv\\SHOW\\e01.mkv", "D:\\TV\\Show\\", to) == to / "e01.mkv");
    CHECK(after_done::rebase("D:\\TV\\Show2\\e01.mkv", from, to) == std::nullopt);       // a sibling named alike
    CHECK(after_done::rebase("D:\\TV", from, to) == std::nullopt);                       // above it
    CHECK(after_done::rebase({}, from, to) == std::nullopt);
    CHECK(after_done::rebase("D:\\TV\\Show\\a.mkv", {}, to) == std::nullopt);
    // A drive's root moved from.
    CHECK(after_done::rebase("D:\\a\\b.mkv", "D:\\", "E:\\x") == fs::path("E:\\x") / "a" / "b.mkv");
}
