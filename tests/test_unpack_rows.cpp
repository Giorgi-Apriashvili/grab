// Unpacking per download in the window (src/unpack_rows.cpp; AFTER-DOWNLOAD.md 3.3, 3.7, 3.8, 3.9,
// 3.21; chunk 2): which sets a download brings, 3.3's table of when a set is ready, what a damaged
// part means, and the rows' "unpack" data and notification. The window (app_unpack.cpp) acts on
// these answers.

#include "existing.hpp"
#include "folder.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "unpack_rows.hpp"
#include "unpack_set.hpp"
#include "unpack_write.hpp"

#include <doctest/doctest.h>

#include <cstddef>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <ostream> // IWYU pragma: keep (doctest prints std::string through it)
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace grab;
using unpack_rows::Entry;
using unpack_rows::Ready;
using unpack_rows::Row;
using unpack_rows::SetView;
using unpack_rows::State;

namespace {

// A file a download in the list fetched now and ended done with.
Entry fetched(std::string path, int ref = 0) {
    return Entry{.path = std::move(path),
                 .on_disk = true,
                 .row = Row::done,
                 .fetched = true,
                 .servers = true,
                 .verified = false,
                 .declined = false,
                 .sfv_names = {},
                 .ref = ref};
}

// A file brought by a download standing so (not on disk unless done).
Entry brought(std::string path, Row row, int ref = 0) {
    Entry e = fetched(std::move(path), ref);
    e.row = row;
    e.on_disk = row == Row::done;
    e.fetched = row == Row::done;
    e.servers = row == Row::done;
    return e;
}

// A file on disk no download brings.
Entry own_file(std::string path) {
    Entry e = fetched(std::move(path));
    e.row = Row::none;
    e.fetched = false;
    e.servers = false;
    return e;
}

Entry sfv(std::string path, std::vector<std::string> names) {
    Entry e = fetched(std::move(path));
    e.sfv_names = std::move(names);
    return e;
}

// The one set among `entries`, decided.
unpack_rows::Decision decide_one(const std::vector<Entry>& entries, bool asked = false, bool lone = true) {
    const auto found = unpack_rows::sets_among(entries);
    REQUIRE(found.size() == 1);
    return unpack_rows::decide(found.front(), entries, asked, lone);
}

std::vector<Entry> scene(Row last) {
    return {fetched("show.rar", 1), fetched("show.r00", 2), fetched("show.r01", 3), brought("show.r02", last, 4),
            sfv("show.sfv", {"show.rar", "show.r00", "show.r01", "show.r02"}), fetched("show.nfo", 6)};
}

SetView view(State state, std::string name = "show") {
    return SetView{.state = state,
                   .name = std::move(name),
                   .stage = unpack::Stage::unpack,
                   .done = 0,
                   .total = 0,
                   .of = 4,
                   .more = 0,
                   .sfv = 0,
                   .paused = 0,
                   .failed = {},
                   .coming = {},
                   .error = {},
                   .note = {},
                   .dropped = false,
                   .restart = false,
                   .asking = false,
                   .into = {},
                   .after = {},
                   .archives = {}};
}

std::string text_of(const json::Value& v) { return json::stringify(v); }

} // namespace

TEST_CASE("unpack rows: a set's parts and .sfv files are found among a folder's entries, names as Windows compares them") {
    const std::vector<Entry> entries{fetched("Rel/Show.RAR"), fetched("Rel/show.r00"), sfv("Rel/show.sfv", {"show.rar", "show.r00"}),
                                     fetched("Rel/Sample/sample.mkv"), fetched("Rel/Subs/subs.rar")};
    const auto found = unpack_rows::sets_among(entries);
    REQUIRE(found.size() == 2);
    CHECK(found[0].set.folder == "Rel");
    CHECK(found[0].parts == std::vector<std::size_t>{0, 1});
    CHECK(found[0].sfv == std::vector<std::size_t>{2});
    CHECK(found[1].set.folder == "Rel/Subs");
    CHECK(found[1].parts == std::vector<std::size_t>{4});
    CHECK(unpack_rows::set_of(found, "rel/SHOW.r00") == 0);
    CHECK(unpack_rows::set_of(found, "Rel/Subs/subs.rar") == 1);
    CHECK_FALSE(unpack_rows::set_of(found, "Rel/show.sfv").has_value());
    CHECK_FALSE(unpack_rows::set_of(found, "Rel/Sample/sample.mkv").has_value());
}

TEST_CASE("unpack rows: 3.3's table, by how the download of the set's last part stands") {
    SUBCASE("done: ready") {
        const auto d = decide_one(scene(Row::done));
        CHECK(d.ready == Ready::ready);
        CHECK(d.more == 0);
        CHECK_FALSE(d.busy);
    }
    SUBCASE("queued or running: waits, and the queue is busy with it") {
        const auto d = decide_one(scene(Row::queued));
        CHECK(d.ready == Ready::waiting);
        CHECK(d.more == 1);
        CHECK(d.busy);
    }
    SUBCASE("failed, to be tried again by itself: waits, busy") {
        const auto d = decide_one(scene(Row::retrying));
        CHECK(d.ready == Ready::waiting);
        CHECK(d.busy);
    }
    SUBCASE("paused or waiting for an answer: waits, not busy") {
        const auto d = decide_one(scene(Row::paused));
        CHECK(d.ready == Ready::waiting);
        CHECK(d.paused == 1);
        CHECK_FALSE(d.busy);
    }
    SUBCASE("failed, no retry to come: waits, naming the part, not busy") {
        const auto d = decide_one(scene(Row::failed));
        CHECK(d.ready == Ready::waiting);
        CHECK(d.failed == std::vector<std::string>{"show.r02"});
        CHECK_FALSE(d.busy);
    }
    SUBCASE("cancelled: dropped") {
        const auto d = decide_one(scene(Row::cancelled));
        CHECK(d.ready == Ready::dropped);
        CHECK(d.why == "show.r02 was cancelled");
    }
}

TEST_CASE("unpack rows: the parts still to come are named, in the set's order, with an .sfv a download still brings (3.8's tooltip)") {
    // The last part's row, however it stands while the set waits for it.
    for (const Row row : {Row::queued, Row::retrying, Row::paused, Row::failed}) {
        CAPTURE(static_cast<int>(row));
        CHECK(decide_one(scene(row)).coming == std::vector<std::string>{"show.r02"});
    }
    // Two parts and the release's .sfv still coming, given out of order: the set's order, the .sfv last.
    std::vector<Entry> entries{brought("show.r01", Row::paused, 3), fetched("show.rar", 1), brought("show.r00", Row::queued, 2),
                               brought("show.sfv", Row::queued, 7)};
    auto d = decide_one(entries);
    CHECK(d.ready == Ready::waiting);
    CHECK(d.more == 2); // the .sfv isn't a part
    CHECK(d.sfv == 1);
    CHECK(d.coming == std::vector<std::string>{"show.r00", "show.r01", "show.sfv"});
    // Nothing to come once all are in; a dropped or missing set names none either.
    CHECK(decide_one(scene(Row::done)).coming.empty());
    CHECK(decide_one(scene(Row::cancelled)).coming.empty());
}

TEST_CASE("unpack rows: a part that isn't there and that no download brings fails the set") {
    // The .sfv names a last part nobody downloads: as a file row's, it can be.
    std::vector<Entry> entries{fetched("show.rar"), fetched("show.r00"), sfv("show.sfv", {"show.rar", "show.r00", "show.r01"})};
    auto d = decide_one(entries);
    CHECK(d.ready == Ready::missing);
    CHECK(d.why == "show.r01 isn't here. Download it, then choose Retry unpack.");
    // A folder's: the server hasn't got it.
    d = decide_one(entries, false, false);
    CHECK(d.ready == Ready::missing);
    CHECK(d.why == "Unpack failed: show.r01 is missing.");
    // A gap in the numbers.
    entries = {fetched("show.part1.rar"), fetched("show.part3.rar")};
    d = decide_one(entries, false, false);
    CHECK(d.ready == Ready::missing);
    CHECK(d.why == "Unpack failed: show.part2.rar is missing.");
    // Missing wins over waiting: the set can't become whole by itself.
    entries = {fetched("show.rar"), brought("show.r00", Row::queued), sfv("show.sfv", {"show.rar", "show.r00", "show.r01"})};
    CHECK(decide_one(entries).ready == Ready::missing);
}

TEST_CASE("unpack rows: only grab's own archives unpack by themselves; Unpack does the rest on request") {
    SUBCASE("a part no download brought: left alone") {
        auto entries = scene(Row::done);
        entries[1] = own_file("show.r00");
        auto d = decide_one(entries);
        CHECK(d.ready == Ready::not_own);
        CHECK(d.why == "Not unpacked: show.r00 wasn't downloaded by grab. Unpack does it on request.");
        CHECK(decide_one(entries, true).ready == Ready::ready);
    }
    SUBCASE("a Skip that kept the user's own file") {
        auto entries = scene(Row::done);
        entries[2].servers = false;
        CHECK(decide_one(entries).ready == Ready::not_own);
    }
    SUBCASE("a folder's file the user skipped") {
        auto entries = scene(Row::done);
        entries[2].row = Row::skipped;
        CHECK(decide_one(entries).ready == Ready::not_own);
    }
    SUBCASE("nothing fetched now: every part was already there") {
        auto entries = scene(Row::done);
        for (auto& e : entries) e.fetched = false;
        auto d = decide_one(entries);
        CHECK(d.ready == Ready::not_own);
        CHECK(d.why == "Not unpacked: its archives were already there. Unpack does it on request.");
        CHECK(decide_one(entries, true).ready == Ready::ready);
    }
    SUBCASE("one fetched part is enough when the others came already there from the list's downloads") {
        auto entries = scene(Row::done);
        for (auto& e : entries) e.fetched = false;
        entries[3].fetched = true;
        CHECK(decide_one(entries).ready == Ready::ready);
    }
    SUBCASE("Don't unpack on any of its downloads, or the switch off when one was added") {
        auto entries = scene(Row::done);
        entries[1].declined = true;
        auto d = decide_one(entries);
        CHECK(d.ready == Ready::declined);
        CHECK(d.why == "Not unpacked: one of its downloads isn't set to unpack. Unpack does it on request.");
        CHECK(decide_one(entries, true).ready == Ready::ready);
        // It wins over everything else: such a set is only left alone, never failed or "can't".
        entries[3] = brought("show.r02", Row::cancelled, 4);
        CHECK(decide_one(entries).ready == Ready::declined);
        std::vector<Entry> missing{fetched("show.rar"), fetched("show.r00"), sfv("show.sfv", {"show.rar", "show.r00", "show.r01"})};
        missing[0].declined = true;
        CHECK(decide_one(missing).ready == Ready::declined);
        std::vector<Entry> split{fetched("old.z01"), fetched("old.zip")};
        split[1].declined = true;
        CHECK(decide_one(split).ready == Ready::declined);
    }
    SUBCASE("a split zip is never unpacked") {
        const std::vector<Entry> entries{fetched("old.z01"), fetched("old.zip")};
        const auto d = decide_one(entries);
        CHECK(d.ready == Ready::cannot);
        CHECK(d.why == "Split zip archives (.z01) aren't supported. Unpack it with 7-Zip or WinRAR.");
    }
}

TEST_CASE("unpack rows: an .sfv a download still brings to the set's folder holds the set: its names may tell of more parts") {
    auto entries = scene(Row::done);
    entries.erase(entries.begin() + 4); // the release's .sfv isn't in yet
    entries.push_back(brought("show.sfv", Row::queued, 7));
    auto d = decide_one(entries);
    CHECK(d.ready == Ready::waiting);
    // Every part is in: it waits for the .sfv, which isn't counted as a part ("Waiting for its .sfv").
    CHECK(d.more == 0);
    CHECK(d.sfv == 1);
    CHECK(d.busy);
    entries.back().row = Row::paused;
    d = decide_one(entries);
    CHECK(d.ready == Ready::waiting);
    CHECK(d.paused == 1);
    CHECK_FALSE(d.busy);
    // Ended otherwise (failed, cancelled), or in another folder: it holds nothing.
    for (const Row row : {Row::failed, Row::cancelled}) {
        entries.back().row = row;
        CHECK(decide_one(entries).ready == Ready::ready);
    }
    entries.back() = brought("Other/show.sfv", Row::queued, 7);
    CHECK(decide_one(entries).ready == Ready::ready);
}

TEST_CASE("unpack rows: a file cancelled and downloaded again is the new row's") {
    // The row asked about wins; else the later row unless it is cancelled.
    CHECK(unpack_rows::later_row_wins(false, true, false));
    CHECK(unpack_rows::later_row_wins(false, true, true));
    CHECK_FALSE(unpack_rows::later_row_wins(true, false, false));
    CHECK(unpack_rows::later_row_wins(false, false, false));
    CHECK_FALSE(unpack_rows::later_row_wins(false, false, true));
    // So "show.r02 cancelled, show.r02 downloaded again" decides by the new download: ready.
    auto entries = scene(Row::done);
    const Entry again = entries[3];
    entries[3] = brought("show.r02", Row::cancelled, 4);
    CHECK(decide_one(entries).ready == Ready::dropped);
    if (unpack_rows::later_row_wins(false, true, false)) entries[3] = again;
    CHECK(decide_one(entries).ready == Ready::ready);
}

TEST_CASE("unpack rows: a folder's files stand for its sets as the folder row does (3.3's table)") {
    using folder::State;
    using unpack_rows::folder_file_row;
    // Done and skipped files are so whatever the folder does.
    for (const Row folder : {Row::queued, Row::paused, Row::failed, Row::retrying, Row::cancelled, Row::done}) {
        CHECK(folder_file_row(State::done, folder, false) == Row::done);
        CHECK(folder_file_row(State::skipped, folder, false) == Row::skipped);
    }
    // Queued or running files wait as the folder does: a paused folder's are paused, a cancelled
    // folder's cancelled.
    CHECK(folder_file_row(State::queued, Row::queued, false) == Row::queued);
    CHECK(folder_file_row(State::running, Row::queued, false) == Row::queued);
    CHECK(folder_file_row(State::queued, Row::paused, false) == Row::paused);
    CHECK(folder_file_row(State::queued, Row::cancelled, false) == Row::cancelled);
    CHECK(folder_file_row(State::paused, Row::queued, false) == Row::paused);
    CHECK(folder_file_row(State::paused, Row::cancelled, false) == Row::cancelled);
    // A failed file: tried again by itself only when it failed by its connection and the folder
    // waits for that; a cancelled folder's failed file is cancelled, so the set drops (and the
    // folder's Retry brings it back) instead of keeping the row from Clear finished.
    CHECK(folder_file_row(State::failed, Row::failed, true) == Row::failed);
    CHECK(folder_file_row(State::failed, Row::retrying, true) == Row::retrying);
    CHECK(folder_file_row(State::failed, Row::retrying, false) == Row::failed);
    CHECK(folder_file_row(State::failed, Row::cancelled, false) == Row::cancelled);
    CHECK(folder_file_row(State::failed, Row::cancelled, true) == Row::cancelled);
    // So a cancelled folder whose set waited for a failed part drops it.
    auto entries = scene(Row::done);
    entries[3].row = folder_file_row(State::failed, Row::failed, false);
    CHECK(decide_one(entries, false, false).ready == Ready::waiting);
    entries[3].row = folder_file_row(State::failed, Row::cancelled, false);
    CHECK(decide_one(entries, false, false).ready == Ready::dropped);
}

TEST_CASE("unpack rows: which sets a download's end, or the menu's Unpack, decides again") {
    using unpack_rows::decided_again;
    using unpack_rows::unpacks_again;
    // Waiting for parts, or dropped by a part's cancel: always.
    CHECK(decided_again(State::parts, false, false));
    CHECK(decided_again(State::cancelled, true, false));
    // A folder that runs again (one of its set's rows already) never unpacks a set a second time.
    for (const State s : {State::done, State::failed, State::cannot, State::skipped, State::paused, State::turn, State::running}) {
        CHECK_FALSE(decided_again(s, false, false));
    }
    CHECK_FALSE(decided_again(State::cancelled, false, false));
    // A new download of the set: an ended, failed (3.7: the missing part brought later), cancelled or
    // left-alone set is decided again; one waiting for its turn or unpacking isn't.
    for (const State s : {State::done, State::failed, State::cannot, State::skipped, State::paused, State::cancelled}) {
        CHECK(decided_again(s, false, true));
    }
    CHECK_FALSE(decided_again(State::turn, false, true));
    CHECK_FALSE(decided_again(State::running, false, true));
    // Retry unpack on a row with a set not done: those, not the good ones; all done: Unpack again.
    CHECK_FALSE(unpacks_again(State::done, true));
    CHECK(unpacks_again(State::done, false));
    for (const State s : {State::failed, State::cannot, State::cancelled, State::skipped, State::paused, State::parts}) {
        CHECK(unpacks_again(s, true));
    }
    CHECK_FALSE(unpacks_again(State::turn, false));
    CHECK_FALSE(unpacks_again(State::running, true));
}

TEST_CASE("unpack rows: a set ready when grab closed never unpacks by itself after a restart (3.9)") {
    using unpack_rows::back_after_restart;
    // Its row came back done: "Unpack paused · Resume to unpack", or its turn after an update's restart.
    auto back = back_after_restart(true, false);
    CHECK(back.state == State::paused);
    CHECK(back.restart);
    back = back_after_restart(true, true);
    CHECK(back.state == State::turn);
    CHECK_FALSE(back.restart);
    // Its row isn't done (a failed folder comes back paused): it waits for that row's next end, after
    // its Verify, even after an update's restart.
    for (const bool resume : {false, true}) {
        back = back_after_restart(false, resume);
        CHECK(back.state == State::parts);
        CHECK_FALSE(back.restart);
    }
}

TEST_CASE("unpack rows: the clash question shown, and answered, is the first asking set's only (3.7)") {
    std::vector<SetView> sets{view(State::done, "e01"), view(State::paused, "e02"), view(State::paused, "e03"), view(State::paused, "e04")};
    CHECK_FALSE(unpack_rows::asking_set(sets).has_value()); // paused, but by the user
    sets[2].asking = true;
    sets[3].asking = true;
    CHECK(unpack_rows::asking_set(sets) == 2);
    sets[2].state = State::turn; // answered: the next one's shows
    CHECK(unpack_rows::asking_set(sets) == 3);
}

TEST_CASE("unpack rows: the child's request takes the parts in order, own only when grab's, into their folder") {
    std::vector<Entry> entries{fetched("Rel/show.rar"), own_file("Rel/show.r00"), sfv("Rel/show.sfv", {"show.rar", "show.r00"})};
    const auto found = unpack_rows::sets_among(entries);
    REQUIRE(found.size() == 1);
    const std::filesystem::path root = L"E:\\TV\\Show";
    const auto r = unpack_rows::request_for(found[0], entries, root, unpack::Placement::folder, local::Mapping{.replace = "_"},
                                            existing::Choice::keep_both, unpack::Fate::recycle);
    REQUIRE(r.parts.size() == 2);
    CHECK(r.parts[0].path == std::filesystem::path(L"E:\\TV\\Show\\Rel\\show.rar"));
    CHECK(r.parts[0].own);
    CHECK(r.parts[1].path == std::filesystem::path(L"E:\\TV\\Show\\Rel\\show.r00"));
    CHECK_FALSE(r.parts[1].own);
    REQUIRE(r.sfv.size() == 1);
    CHECK(r.sfv[0].path == std::filesystem::path(L"E:\\TV\\Show\\Rel\\show.sfv"));
    CHECK(r.sfv[0].own);
    CHECK_FALSE(r.sfv_passed);
    CHECK(r.target == std::filesystem::path(L"E:\\TV\\Show\\Rel"));
    CHECK(r.placement == unpack::Placement::folder);
    CHECK(r.mapping.replace == "_");
    CHECK(r.existing == existing::Choice::keep_both);
    CHECK(r.fate == unpack::Fate::recycle);
}

TEST_CASE("unpack rows: a damaged part is fetched again only when grab fetched it and Verify didn't prove it the server's") {
    Entry part = fetched("show.r03");
    CHECK(unpack_rows::damage_of(part) == unpack_rows::Damage::refetch);
    CHECK(unpack_rows::damage_text("show.r03", unpack_rows::Damage::refetch) ==
          "show.r03 is damaged: it doesn't match the release's .sfv. Retry downloads it again, then unpacks.");
    part.verified = true;
    CHECK(unpack_rows::damage_of(part) == unpack_rows::Damage::server);
    CHECK(unpack_rows::damage_text("show.r03", unpack_rows::Damage::server) ==
          "show.r03 doesn't match the release's .sfv, and it is the same as the server's file: the release is damaged on the "
          "server.");
    part.verified = false;
    part.fetched = false;
    CHECK(unpack_rows::damage_of(part) == unpack_rows::Damage::kept);
    CHECK(unpack_rows::damage_of(own_file("show.r03")) == unpack_rows::Damage::kept);
    CHECK(unpack_rows::damage_text("show.r03", unpack_rows::Damage::kept) ==
          "show.r03 doesn't match the release's .sfv. grab didn't download it, so it is kept.");
    // The file at the part's name isn't the server's (a Skip kept the user's own, Verify deleted
    // grab's copy and the user's came back): never deleted, even when a run once fetched it.
    part.fetched = true;
    part.servers = false;
    CHECK(unpack_rows::damage_of(part) == unpack_rows::Damage::kept);
    // Nor one whose download hasn't ended done.
    part.servers = true;
    part.row = Row::failed;
    CHECK(unpack_rows::damage_of(part) == unpack_rows::Damage::kept);
}

TEST_CASE("unpack rows: queue.json's set states, and which states keep a done row and the queue busy") {
    for (const State s : {State::parts, State::turn, State::running}) CHECK(unpack_rows::saved_name(s) == "waiting");
    for (const State s : {State::paused, State::done, State::failed, State::cannot, State::cancelled}) {
        CHECK(unpack_rows::parse_saved(unpack_rows::saved_name(s)) == s);
    }
    CHECK(unpack_rows::parse_saved("waiting") == State::parts);
    CHECK(unpack_rows::saved_name(State::skipped).empty());
    CHECK_FALSE(unpack_rows::parse_saved("unpacking").has_value());
    CHECK_FALSE(unpack_rows::parse_saved("").has_value());
    for (const State s : {State::parts, State::turn, State::running, State::paused}) CHECK(unpack_rows::unfinished(s));
    for (const State s : {State::done, State::failed, State::cannot, State::cancelled, State::skipped}) CHECK_FALSE(unpack_rows::unfinished(s));
    CHECK(unpack_rows::busy(State::turn));
    CHECK(unpack_rows::busy(State::running));
    for (const State s : {State::parts, State::paused, State::done, State::failed, State::cannot}) CHECK_FALSE(unpack_rows::busy(s));
}

TEST_CASE("unpack rows: a row with one set shows its state (3.8, 3.21)") {
    CHECK(unpack_rows::row_json({}).kind == json::Value::Kind::null);
    SetView running = view(State::running);
    running.stage = unpack::Stage::sfv;
    running.done = 40;
    running.total = 100;
    std::vector<SetView> one{running};
    CHECK(text_of(unpack_rows::row_json(one)) == R"({"state":"checking","set":"show","stage":"sfv","done":40,"total":100})");
    one[0].stage = unpack::Stage::move;
    CHECK(text_of(unpack_rows::row_json(one)) == R"({"state":"unpacking","set":"show","stage":"move","done":40,"total":100})");

    SetView parts = view(State::parts);
    parts.more = 3;
    parts.paused = 1;
    parts.failed = {"show.r07"};
    CHECK(text_of(unpack_rows::row_json(std::vector{parts})) ==
          R"({"state":"parts","set":"show","parts":{"have":1,"of":4,"paused":1,"failed":["show.r07"]}})");
    CHECK(text_of(unpack_rows::row_json(std::vector{view(State::turn)})) == R"({"state":"turn","set":"show"})");
    // Which parts, for the tooltip: the first coming_shown of them (have and of tell how many in all).
    parts.coming = {"show.r01", "show.r02", "show.r07"};
    CHECK(text_of(unpack_rows::row_json(std::vector{parts})) ==
          R"({"state":"parts","set":"show","parts":{"have":1,"of":4,"paused":1,"failed":["show.r07"],"coming":["show.r01","show.r02","show.r07"]}})");
    SetView many = view(State::parts);
    many.of = 30;
    many.more = 12;
    for (int k = 0; k < 12; ++k) many.coming.push_back(std::format("show.r{:02}", k + 10));
    const json::Value shown = unpack_rows::row_json(std::vector{many});
    const json::Value* coming = shown.find("parts")->find("coming");
    REQUIRE(coming != nullptr);
    CHECK(coming->items.size() == unpack_rows::coming_shown);
    CHECK(coming->items.front().str == "show.r10");
    CHECK(coming->items.back().str == "show.r19");
    // An .sfv to come is named and counted apart from the parts.
    SetView sfv = view(State::parts);
    sfv.more = 1;
    sfv.sfv = 1;
    sfv.coming = {"show.r03", "show.sfv"};
    CHECK(text_of(unpack_rows::row_json(std::vector{sfv})) ==
          R"({"state":"parts","set":"show","parts":{"have":3,"of":4,"coming":["show.r03","show.sfv"],"sfv":1}})");

    SetView paused = view(State::paused);
    paused.restart = true;
    CHECK(text_of(unpack_rows::row_json(std::vector{paused})) == R"({"state":"paused","set":"show","restart":true})");
    // Paused by the user: the bar as it was left.
    paused.restart = false;
    paused.done = 30;
    paused.total = 100;
    CHECK(text_of(unpack_rows::row_json(std::vector{paused})) == R"({"state":"paused","set":"show","done":30,"total":100})");
    // Its tooltips: where it goes, the set ahead, the archives after it.
    running.into = "E:\\TV";
    CHECK(text_of(unpack_rows::row_json(std::vector{running})).ends_with(R"("done":40,"total":100,"into":"E:\\TV"})"));
    SetView turn = view(State::turn);
    turn.after = "show.s01e02";
    turn.into = "E:\\TV";
    CHECK(text_of(unpack_rows::row_json(std::vector{turn})) == R"({"state":"turn","set":"show","after":"show.s01e02"})");

    SetView done = view(State::done);
    done.note = "Unpacked show (4 parts): 1 file, 2.0 GiB, into E:\\TV.";
    CHECK(text_of(unpack_rows::row_json(std::vector{done})) ==
          R"({"state":"done","set":"show","note":"Unpacked show (4 parts): 1 file, 2.0 GiB, into E:\\TV."})");
    done.into = "E:\\TV";
    done.archives = "kept";
    CHECK(text_of(unpack_rows::row_json(std::vector{done})).ends_with(R"(,"into":"E:\\TV","archives":"kept"})"));

    SetView failed = view(State::failed);
    failed.error = "Unpack failed: show.r07 is missing.";
    CHECK(text_of(unpack_rows::row_json(std::vector{failed})) == R"({"state":"failed","set":"show","error":"Unpack failed: show.r07 is missing."})");
    SetView cannot = view(State::cannot);
    cannot.error = "Can't unpack: it's protected by a password. The archives are kept.";
    CHECK(text_of(unpack_rows::row_json(std::vector{cannot})).starts_with(R"({"state":"cannot",)"));
    SetView cancelled = view(State::cancelled);
    cancelled.note = "The unpack was cancelled.";
    CHECK(text_of(unpack_rows::row_json(std::vector{cancelled})) == R"({"state":"cancelled","set":"show","note":"The unpack was cancelled."})");
    // Dropped by a part's cancelled download: said, as the menu's Unpack can't bring it back.
    cancelled.note = "show.r07 was cancelled";
    cancelled.dropped = true;
    CHECK(text_of(unpack_rows::row_json(std::vector{cancelled})) ==
          R"({"state":"cancelled","set":"show","note":"show.r07 was cancelled","dropped":true})");
    SetView skipped = view(State::skipped);
    skipped.note = "Not unpacked: show.r07 wasn't downloaded by grab. Unpack does it on request.";
    CHECK(text_of(unpack_rows::row_json(std::vector{skipped})) ==
          R"({"state":"none","set":"show","note":"Not unpacked: show.r07 wasn't downloaded by grab. Unpack does it on request."})");
}

TEST_CASE("unpack rows: a row with several sets shows the one worked on and how far the row is (3.8)") {
    SetView a = view(State::done, "e01");
    a.note = "Unpacked e01.";
    SetView b = view(State::running, "e02");
    b.done = 5;
    b.total = 10;
    SetView c = view(State::turn, "e03");
    std::vector<SetView> sets{a, b, c};
    CHECK(text_of(unpack_rows::row_json(sets)) ==
          R"({"state":"unpacking","set":"e02","stage":"unpack","done":5,"total":10,"sets":{"done":1,"of":3,"failed":0,"cannot":0}})");
    // One waits for an answer: the others go on first, then the row shows it ("Unpack paused (1 of 3)").
    sets[2] = view(State::paused, "e03");
    CHECK(text_of(unpack_rows::row_json(sets)).starts_with(R"({"state":"unpacking","set":"e02")"));
    CHECK(text_of(unpack_rows::row_json(sets)).ends_with(R"("sets":{"done":1,"of":3,"failed":0,"cannot":0,"paused":1}})"));
    std::vector<SetView> asking{a, view(State::done, "e02"), view(State::paused, "e03")};
    asking[2].asking = true;
    asking[2].error = "1 file from the archive is already there. Resume to choose: replace it, keep both, or skip.";
    CHECK(text_of(unpack_rows::row_json(asking)) ==
          R"({"state":"paused","set":"e03","error":"1 file from the archive is already there. Resume to choose: replace it, keep both, or skip.","sets":{"done":2,"of":3,"failed":0,"cannot":0,"paused":1}})");
    // All good.
    sets[1] = view(State::done, "e02");
    sets[1].note = "Unpacked e02.";
    sets[2] = view(State::done, "e03");
    sets[2].note = "Unpacked e03.";
    CHECK(text_of(unpack_rows::row_json(sets)) ==
          R"({"state":"done","set":"e01","note":"Unpacked e01.\nUnpacked e02.\nUnpacked e03.","sets":{"done":3,"of":3,"failed":0,"cannot":0}})");
    // Some can't: Unpacked (2 of 3), the one that can't in the message row.
    sets[2] = view(State::cannot, "e03");
    sets[2].error = "Can't unpack: it's protected by a password. The archives are kept.";
    CHECK(text_of(unpack_rows::row_json(sets)) ==
          R"({"state":"done","set":"e03","error":"Can't unpack: it's protected by a password. The archives are kept.","note":"Unpacked e01.\nUnpacked e02.","sets":{"done":2,"of":3,"failed":0,"cannot":1}})");
    // Some failed: Unpack failed (2 of 3), the first failure and how many more.
    sets[1] = view(State::failed, "e02");
    sets[1].error = "Unpack failed: e02.r03 is missing.";
    sets[2] = view(State::failed, "e03");
    sets[2].error = "Unpack failed: the archive is damaged.";
    CHECK(text_of(unpack_rows::row_json(sets)) ==
          R"({"state":"failed","set":"e02","error":"Unpack failed: e02.r03 is missing.","moreFailed":1,"sets":{"done":1,"of":3,"failed":2,"cannot":0}})");
    // A set left alone isn't counted among the row's sets, but said (`left`): the menu's Unpack does
    // it, not Unpack again (unpacks_again: the row is open).
    std::vector<SetView> alone{a, view(State::skipped, "extra")};
    CHECK(text_of(unpack_rows::row_json(alone)) == R"({"state":"done","set":"e01","note":"Unpacked e01.","left":1})");
    alone[0].archives = "gone";
    CHECK(text_of(unpack_rows::row_json(alone)).ends_with(R"("archives":"gone","left":1})"));
    // Only sets left alone: the state says so already.
    CHECK(text_of(unpack_rows::row_json(std::vector{view(State::skipped, "extra")})) == R"({"state":"none","set":"extra"})");
}

TEST_CASE("unpack rows: the notification waits for the unpack and says how it went (3.8)") {
    SetView done = view(State::done);
    auto n = unpack_rows::notice("show.s01e01", std::vector{done});
    CHECK(n.title == "Downloaded and unpacked");
    CHECK(n.text == "show.s01e01");
    CHECK(n.ok);
    n = unpack_rows::notice("Show.S01", std::vector{done, view(State::skipped, "extra")});
    CHECK(n.ok);
    SetView failed = view(State::failed);
    failed.error = "Unpack failed: show.r07 is missing.";
    n = unpack_rows::notice("show.s01e01", std::vector{done, failed});
    CHECK(n.title == "Downloaded; not unpacked");
    CHECK(n.text == "show.s01e01\nUnpack failed: show.r07 is missing.");
    CHECK_FALSE(n.ok);
    SetView asking = view(State::paused);
    asking.error = "2 files from the archive are already there. Resume to choose: replace them, keep both, or skip.";
    n = unpack_rows::notice("show.s01e01", std::vector{asking});
    CHECK(n.text == "show.s01e01\n2 files from the archive are already there. Resume to choose: replace them, keep both, or skip.");
    n = unpack_rows::notice("show.s01e01", std::vector{view(State::cancelled)});
    CHECK(n.text == "show.s01e01\nit was cancelled");
}
