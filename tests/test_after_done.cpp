// "When done" per download (src/after_done.cpp; AFTER-DOWNLOAD.md section 9, chunk 7a): what a row's
// result is, whether Move, Open and Show run when it ends, which rows take a change, and the rows'
// "after" data and notification. The window (app_after.cpp) acts on these.

#include "after_done.hpp"
#include "json.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <ostream> // IWYU pragma: keep (doctest prints std::string through it)
#include <string>

using namespace grab;
using after_done::Choices;
using after_done::End;
using after_done::Stage;
namespace fs = std::filesystem;

namespace {

fs::path file_dl() { return "E:\\Downloads\\film.mkv"; }
fs::path folder_dl() { return "E:\\Downloads\\Film.2024-GRP"; }
fs::path series() { return "E:\\Series"; }

Choices all() { return Choices{.open = true, .show = true, .move_to = series()}; }

bool never(const fs::path&) { return false; }

after_done::Row file_row(End end) {
    return after_done::Row{
        .folder = false, .end = end, .download = file_dl(), .kept_own = false, .rule_folder = false, .others_inside = false};
}

after_done::Row folder_row(End end) {
    auto r = file_row(end);
    r.folder = true;
    r.download = folder_dl();
    return r;
}

} // namespace

TEST_CASE("when done: the result is the download itself") {
    // A file download: the file.
    auto p = after_done::plan(file_row(End::done), all(), never);
    CHECK(p.result == file_dl());
    CHECK_FALSE(p.folder);
    CHECK(p.move);
    CHECK(p.open);
    CHECK(p.show);
    CHECK(p.shown == file_dl());
    CHECK(p.not_moved.empty());
    CHECK(p.not_opened.empty());

    // A folder download: its own folder.
    p = after_done::plan(folder_row(End::done), all(), never);
    CHECK(p.result == folder_dl());
    CHECK(p.folder);
    CHECK(p.move);
    CHECK(p.open);
    CHECK(p.shown == folder_dl());

    // Skip kept the user's own file: nothing of grab's to move or open; Show still shows it.
    auto row = file_row(End::done);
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
    for (const auto& row : {file_row(End::other), folder_row(End::other)}) {
        const auto p = after_done::plan(row, all(), never);
        CHECK_FALSE(p.move);
        CHECK_FALSE(p.open);
        CHECK_FALSE(p.show);
        CHECK(p.not_moved.empty());
        CHECK(p.not_opened.empty());
    }
    const auto p = after_done::plan(file_row(End::done), Choices{}, never);
    CHECK_FALSE(p.move);
    CHECK_FALSE(p.open);
    CHECK_FALSE(p.show);
}

TEST_CASE("when done: a folder that failed because of some files opens and shows what it has, and doesn't move") {
    const auto p = after_done::plan(folder_row(End::folder_failed), all(), never);
    CHECK_FALSE(p.move);
    CHECK(p.not_moved == "Not moved: some of its files failed. It moves once Retry brings them in.");
    CHECK(p.open);
    CHECK(p.result == folder_dl());
    CHECK(p.show);
    CHECK(p.shown == folder_dl());
}

TEST_CASE("when done: a program is never opened by itself; a folder always opens in Explorer") {
    const auto programs = [](const fs::path& p) { return p.extension() == ".exe"; };
    auto row = file_row(End::done);
    row.download = "E:\\Downloads\\setup.exe";
    auto p = after_done::plan(row, all(), programs);
    CHECK_FALSE(p.open);
    CHECK(p.not_opened == after_done::program_words);
    CHECK(p.not_opened == "Not opened: it's a program. Open it from the row.");
    CHECK(p.move); // it still moves and shows
    CHECK(p.show);
    // A folder named like a program is a folder.
    auto folder = folder_row(End::done);
    folder.download = "E:\\Downloads\\tool.exe";
    p = after_done::plan(folder, all(), programs);
    CHECK(p.open);
}

TEST_CASE("when done: a Save-to rule's own folder isn't moved") {
    auto row = folder_row(End::done);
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
    for (const What w : {What::open, What::show, What::move_to}) {
        CHECK(after_done::parse_what(after_done::what_name(w)) == w);
    }
    CHECK(after_done::what_name(What::move_to) == "moveTo");
    CHECK_FALSE(after_done::parse_what("whenDone").has_value());
    CHECK_FALSE(after_done::parse_what("Open").has_value());
    using after_done::Status;
    // Unfinished downloads take a change; uploads and finished rows don't.
    for (const Status st : {Status::queued, Status::running, Status::paused, Status::failed}) {
        CAPTURE(static_cast<int>(st));
        CHECK(after_done::unfinished(st));
        CHECK(after_done::takes(false, st));
        CHECK_FALSE(after_done::takes(true, st)); // an upload
    }
    for (const Status st : {Status::done, Status::cancelled, Status::skipped}) {
        CAPTURE(static_cast<int>(st));
        CHECK_FALSE(after_done::unfinished(st));
        CHECK_FALSE(after_done::takes(false, st));
    }
    CHECK(Choices{.open = false, .show = false, .move_to = series()}.any());
    CHECK_FALSE(Choices{}.any());
}

TEST_CASE("when done: its stages") {
    for (const Stage s : {Stage::ended, Stage::turn, Stage::moving, Stage::paused}) CHECK(after_done::pending(s));
    for (const Stage s : {Stage::none, Stage::moved, Stage::not_moved, Stage::done, Stage::cancelled}) {
        CHECK_FALSE(after_done::pending(s));
    }
    CHECK(after_done::busy(Stage::turn));
    CHECK(after_done::busy(Stage::moving));
    CHECK_FALSE(after_done::busy(Stage::ended)); // planned at once; the row counts as running until then
    CHECK_FALSE(after_done::busy(Stage::paused));
    CHECK(after_done::state_name(Stage::none).empty());
    CHECK(after_done::state_name(Stage::ended) == "ended");
    CHECK(after_done::state_name(Stage::not_moved) == "notMoved");
}

TEST_CASE("when done: the row's after data") {
    after_done::View v{.choices = Choices{.open = true, .show = false, .move_to = {}},
                       .stage = Stage::none,
                       .done = 0,
                       .total = 0,
                       .to = {},
                       .error = {},
                       .note = {},
                       .restart = false};
    CHECK(json::stringify(after_done::row_json(v)) == R"({"open":true,"show":false,"moveTo":null})");
    v.choices.move_to = series();
    v.stage = Stage::moving;
    v.done = 45;
    v.total = 100;
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"open":true,"show":false,"moveTo":"E:\\Series","state":"moving","done":45,"total":100})");
    v.stage = Stage::paused;
    v.restart = true;
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"open":true,"show":false,"moveTo":"E:\\Series","state":"paused","done":45,"total":100,"restart":true})");
    v.stage = Stage::moved;
    v.to = "E:\\Series\\film.mkv";
    v.note = "Not opened: it's a program. Open it from the row.";
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"open":true,"show":false,"moveTo":"E:\\Series","state":"moved","to":"E:\\Series\\film.mkv","note":"Not opened: it's a program. Open it from the row."})");
    v.stage = Stage::not_moved;
    v.error = "Not moved: E:\\Series isn't there.";
    v.note.clear();
    CHECK(json::stringify(after_done::row_json(v)) ==
          R"({"open":true,"show":false,"moveTo":"E:\\Series","state":"notMoved","error":"Not moved: E:\\Series isn't there."})");
    CHECK(after_done::clash_words("film.mkv", "E:\\Series") ==
          "film.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
}

TEST_CASE("when done: the Downloaded notification says where it moved") {
    // The folder in the text: the title has room for few characters.
    auto n = after_done::notice("film.mkv", Stage::moved, series(), {});
    CHECK(n.title == "Downloaded and moved");
    CHECK(n.text == "film.mkv\nMoved to E:\\Series");
    CHECK(n.ok);
    // Its Move waits with its question: said now, with the question.
    n = after_done::notice("film.mkv", Stage::paused, series(), "film.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
    CHECK(n.title == "Downloaded; not moved yet");
    CHECK(n.text == "film.mkv\nfilm.mkv is already in E:\\Series. Resume to choose: replace it, keep both, or skip.");
    CHECK(n.ok);
    // Cancelled: the download's own, nothing of a Move.
    n = after_done::notice("film.mkv", Stage::cancelled, {}, {});
    CHECK(n.title == "Downloaded");
    CHECK(n.text == "film.mkv");
    CHECK(n.ok);
    n = after_done::notice("film.mkv", Stage::not_moved, series(), "Not moved: E:\\Series isn't there.");
    CHECK(n.title == "Downloaded; not moved");
    CHECK(n.text == "film.mkv\nNot moved: E:\\Series isn't there.");
    CHECK_FALSE(n.ok);
    n = after_done::notice("film.mkv", Stage::done, {}, {});
    CHECK(n.title == "Downloaded");
}

TEST_CASE("when done: another download still going into it keeps it from moving") {
    for (auto row : {file_row(End::done), folder_row(End::done)}) {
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
