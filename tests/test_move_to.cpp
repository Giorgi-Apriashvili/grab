// "Move to" when a download is done (src/move_to.cpp; AFTER-DOWNLOAD.md 9.3, chunk 7a): the plan (a
// rename on one volume, a copy to another, the question when the name is taken and each answer, the
// free space, a target missing), and the move itself on real folders: renamed, copied with progress
// and the original removed only after, Replace over a file and into a folder, and a stop midway that
// leaves the original as it was.

#include "existing.hpp"
#include "move_to.hpp"
#include "process.hpp"
#include "util.hpp"

#include <doctest/doctest.h>
#include <windows.h> // IWYU pragma: keep (CreateFileW, CloseHandle)

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <optional>
#include <ostream> // IWYU pragma: keep (doctest prints std::string through it)
#include <set>
#include <stop_token>
#include <string>
#include <system_error>
#include <vector>

using namespace grab;
using existing::Choice;
using move_to::Look;
using move_to::On;
using move_to::Step;
using move_to::Way;
namespace fs = std::filesystem;

namespace {

fs::path from() { return "C:\\Downloads\\film.mkv"; }
fs::path series() { return "E:\\Series"; }

Look clear_look() {
    return Look{.from = On::file,
                .folder_there = true,
                .here = false,
                .inside = false,
                .alias = false,
                .same_volume = true,
                .at_name = On::none,
                .bytes = 1000,
                .links = false,
                .deepest = 0,
                .long_paths = true,
                .free = std::uint64_t{1} << 40,
                .drive = "E:"};
}

bool nothing_taken(const fs::path&) { return false; }

void write(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string read(const fs::path& p) { return util::read_file(p).value_or("<none>"); }

// A scratch folder of its own, empty.
fs::path scratch(const char* name) {
    const auto dir = fs::temp_directory_path() / "grab-test-move-to" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

std::vector<fs::path> listing(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path().lexically_relative(dir));
    return out;
}

// A junction at `link` to `to` (no rights needed), made by cmd's mklink.
void junction(const fs::path& link, const fs::path& to) {
    const std::vector<std::string> argv{"cmd.exe", "/d", "/c", "mklink", "/J", util::path_to_utf8(link), util::path_to_utf8(to)};
    const auto r = proc::run_capture(
        argv, proc::RunOptions{.stop = {}, .detached = true, .input = std::nullopt, .on_output = {}, .environment = {}});
    REQUIRE(r.has_value());
    REQUIRE(r->exit_code == 0);
    REQUIRE(fs::is_directory(link));
}

// A file held open with no sharing while it lives: nothing can read, replace or move it.
struct Held {
    HANDLE h;
    explicit Held(const fs::path& p) : h(CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        REQUIRE(h != INVALID_HANDLE_VALUE);
    }
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    Held(Held&&) = delete;
    Held& operator=(Held&&) = delete;
    ~Held() { CloseHandle(h); }
};

move_to::Plan plan_of(const fs::path& src, const fs::path& to, Choice answer, bool copy) {
    auto look = move_to::look(src, to);
    if (copy) look.same_volume = false;
    return move_to::plan(src, to, look, answer, move_to::new_token(), nothing_taken);
}

} // namespace

TEST_CASE("move: a rename on one volume, a copy with a temp name to another") {
    auto p = move_to::plan(from(), series(), clear_look(), Choice::ask, "0badf00d", nothing_taken);
    CHECK(p.step == Step::move);
    CHECK(p.way == Way::rename);
    CHECK(p.to == series() / "film.mkv");
    CHECK_FALSE(p.replace);
    CHECK(p.temp == series() / "film.mkv.0badf00d.grabmove");
    CHECK(p.bytes == 1000);
    auto look = clear_look();
    look.same_volume = false;
    p = move_to::plan(from(), series(), look, Choice::ask, "0badf00d", nothing_taken);
    CHECK(p.step == Step::move);
    CHECK(p.way == Way::copy);
    CHECK(p.temp == series() / "film.mkv.0badf00d.grabmove");
    // A folder holding a link isn't copied to another drive; renamed on one, it is.
    look.links = true;
    p = move_to::plan(from(), series(), look, Choice::ask, "0badf00d", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why == "Not moved: it holds a link, which grab doesn't copy to another drive.");
    look.same_volume = true;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "0badf00d", nothing_taken).step == Step::move);
}

TEST_CASE("move: the free space is checked before a copy") {
    auto look = clear_look();
    look.same_volume = false;
    look.free = look.bytes + move_to::reserve - 1;
    auto p = move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why.starts_with("Not moved: not enough free space on E: ("));
    look.free = look.bytes + move_to::reserve;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).step == Step::move);
    look.free.reset(); // can't be asked: not short
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).step == Step::move);
    // A rename needs no room.
    look = clear_look();
    look.free = 0;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).step == Step::move);
}

TEST_CASE("move: a target missing, a result gone, a folder into itself, one already there") {
    auto look = clear_look();
    look.folder_there = false;
    auto p = move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why == "Not moved: E:\\Series isn't there.");
    look = clear_look();
    look.from = On::none;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).why == "Not moved: film.mkv isn't there any more.");
    look.from = On::link;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).why == "Not moved: film.mkv is a link to another place.");
    look = clear_look();
    look.inside = true;
    CHECK(move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken).why == "Not moved: E:\\Series is inside it.");
    look = clear_look();
    look.here = true;
    p = move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken);
    CHECK(p.step == Step::here);
    CHECK(p.to == from());
}

TEST_CASE("move: a name taken in the target asks, and each answer is for this move") {
    auto look = clear_look();
    look.at_name = On::file;
    auto p = move_to::plan(from(), series(), look, Choice::ask, "t", nothing_taken);
    CHECK(p.step == Step::ask);
    p = move_to::plan(from(), series(), look, Choice::skip, "t", nothing_taken);
    CHECK(p.step == Step::skip);
    CHECK(p.why == "Not moved: film.mkv is already in E:\\Series, and Skip kept that one.");
    // Keep both: the first free numbered name, Explorer's way; a folder's without an extension.
    const std::set<fs::path> taken{series() / "film (2).mkv"};
    p = move_to::plan(from(), series(), look, Choice::keep_both, "t", [&](const fs::path& q) { return taken.contains(q); });
    CHECK(p.step == Step::move);
    CHECK(p.to == series() / "film (3).mkv");
    CHECK_FALSE(p.replace);
    auto folder = clear_look();
    folder.from = On::folder;
    folder.at_name = On::folder;
    p = move_to::plan("C:\\Downloads\\Film.2024-GRP", series(), folder, Choice::keep_both, "t", nothing_taken);
    CHECK(p.to == series() / "Film.2024-GRP (2)");
    // Replace: a file over the file, a folder into the folder; never one kind over the other.
    p = move_to::plan(from(), series(), look, Choice::replace, "t", nothing_taken);
    CHECK(p.step == Step::move);
    CHECK(p.replace);
    CHECK(p.to == series() / "film.mkv");
    p = move_to::plan("C:\\Downloads\\Film.2024-GRP", series(), folder, Choice::replace, "t", nothing_taken);
    CHECK(p.step == Step::move);
    CHECK(p.replace);
    look.at_name = On::folder;
    p = move_to::plan(from(), series(), look, Choice::replace, "t", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why == "Not moved: E:\\Series\\film.mkv is a folder.");
    folder.at_name = On::file;
    CHECK(move_to::plan("C:\\Downloads\\Film.2024-GRP", series(), folder, Choice::replace, "t", nothing_taken).step == Step::refuse);
    look.at_name = On::link;
    CHECK(move_to::plan(from(), series(), look, Choice::replace, "t", nothing_taken).step == Step::refuse);
}

TEST_CASE("move: temp names") {
    const auto token = move_to::new_token();
    CHECK(token.size() == 8);
    CHECK(token.find_first_not_of("0123456789abcdef") == std::string::npos);
    const auto temp = move_to::temp_of(series(), "film.mkv", "0badf00d");
    CHECK(temp == series() / "film.mkv.0badf00d.grabmove");
    CHECK(move_to::is_temp(temp, series()));
    CHECK(move_to::is_temp(temp, "e:\\series\\"));
    CHECK_FALSE(move_to::is_temp(series() / "film.mkv", series()));
    CHECK_FALSE(move_to::is_temp(series() / "sub" / "x.grabmove", series())); // not a direct child
    CHECK_FALSE(move_to::is_temp(temp, {}));
}

TEST_CASE("move: look sees the disk") {
    const auto dir = scratch("look");
    write(dir / "dl" / "film.mkv", "12345");
    write(dir / "dl" / "Film" / "a.txt", "abc");
    write(dir / "dl" / "Film" / "sub" / "b.txt", "de");
    fs::create_directories(dir / "to");
    write(dir / "to" / "film.mkv", "x");
    auto l = move_to::look(dir / "dl" / "film.mkv", dir / "to");
    CHECK(l.from == On::file);
    CHECK(l.folder_there);
    CHECK_FALSE(l.here);
    CHECK_FALSE(l.inside);
    CHECK(l.same_volume);
    CHECK(l.at_name == On::file);
    CHECK(l.bytes == 5);
    CHECK(l.free.has_value());
    l = move_to::look(dir / "dl" / "Film", dir / "to");
    CHECK(l.from == On::folder);
    CHECK(l.at_name == On::none);
    CHECK(l.bytes == 5);
    CHECK_FALSE(l.links);
    CHECK(l.deepest == (fs::path("sub") / "b.txt").native().size() + 1);
    CHECK_FALSE(l.alias);
    CHECK(move_to::look(dir / "dl" / "Film", dir / "dl" / "Film" / "sub").inside);
    CHECK(move_to::look(dir / "dl" / "Film", dir / "DL").here);
    CHECK_FALSE(move_to::look(dir / "dl" / "film.mkv", dir / "missing").folder_there);
    CHECK(move_to::look(dir / "dl" / "gone.mkv", dir / "to").from == On::none);
    fs::remove_all(dir);
}

TEST_CASE("move: a junction is a link, and removing a tree never follows one") {
    const auto dir = scratch("junction");
    write(dir / "outside" / "keep.txt", "keep");
    write(dir / "tree" / "a.txt", "a");
    write(dir / "tree" / "sub" / "ro.txt", "ro");
    fs::permissions(dir / "tree" / "sub" / "ro.txt", fs::perms::owner_write, fs::perm_options::remove); // read-only
    junction(dir / "tree" / "sub" / "j", dir / "outside");
    CHECK(move_to::what_is(dir / "missing") == On::none);
    CHECK(move_to::what_is(dir / "tree" / "a.txt") == On::file);
    CHECK(move_to::what_is(dir / "tree") == On::folder);
    CHECK(move_to::what_is(dir / "tree" / "sub" / "j") == On::link);
    // A folder holding a junction says so, which is what refuses its copy to another drive.
    CHECK(move_to::look(dir / "tree", dir / "outside").links);
    CHECK(move_to::remove_tree(dir / "tree").empty());
    CHECK_FALSE(fs::exists(dir / "tree"));
    CHECK(read(dir / "outside" / "keep.txt") == "keep"); // the junction went, not what it pointed at
    CHECK(move_to::remove_tree(dir / "missing").empty());
    fs::remove_all(dir);
}

TEST_CASE("move: a rename moves a file and a folder") {
    const auto dir = scratch("rename");
    write(dir / "dl" / "film.mkv", "film");
    write(dir / "dl" / "Film" / "sub" / "b.txt", "b");
    fs::create_directories(dir / "to");
    for (const char* name : {"film.mkv", "Film"}) {
        const auto src = dir / "dl" / name;
        const auto p = move_to::plan(src, dir / "to", move_to::look(src, dir / "to"), Choice::ask, move_to::new_token(), nothing_taken);
        REQUIRE(p.step == Step::move);
        CHECK(p.way == Way::rename);
        const auto m = move_to::run(src, p, {}, std::stop_token{});
        CHECK(m.end == move_to::End::done);
        CHECK(m.to == dir / "to" / name);
        CHECK(m.why.empty());
        CHECK_FALSE(fs::exists(src));
    }
    CHECK(read(dir / "to" / "film.mkv") == "film");
    CHECK(read(dir / "to" / "Film" / "sub" / "b.txt") == "b");
    fs::remove_all(dir);
}

TEST_CASE("move: a copy goes through its temp with progress, and the original goes only after") {
    const auto dir = scratch("copy");
    write(dir / "dl" / "film.mkv", std::string(300000, 'f'));
    write(dir / "dl" / "Film" / "a.txt", "abc");
    write(dir / "dl" / "Film" / "sub" / "b.txt", "de");
    fs::create_directories(dir / "dl" / "Film" / "empty");
    fs::create_directories(dir / "to");
    for (const char* name : {"film.mkv", "Film"}) {
        CAPTURE(name);
        const auto src = dir / "dl" / name;
        auto look = move_to::look(src, dir / "to");
        look.same_volume = false; // as to another drive
        const auto p = move_to::plan(src, dir / "to", look, Choice::ask, "0badf00d", nothing_taken);
        REQUIRE(p.step == Step::move);
        REQUIRE(p.way == Way::copy);
        std::vector<move_to::Progress> seen;
        bool src_there_at_end = false;
        const auto m = move_to::run(src, p,
                                    [&](move_to::Progress pr) {
                                        seen.push_back(pr);
                                        if (pr.done == pr.total) src_there_at_end = fs::exists(src);
                                    },
                                    std::stop_token{});
        CHECK(m.end == move_to::End::done);
        CHECK(m.to == dir / "to" / name);
        REQUIRE_FALSE(seen.empty());
        CHECK(seen.front().done == 0);
        CHECK(seen.back().done == look.bytes);
        CHECK(seen.back().total == look.bytes);
        CHECK(src_there_at_end); // all copied, then the original goes
        CHECK_FALSE(fs::exists(src));
        CHECK_FALSE(fs::exists(p.temp));
    }
    CHECK(read(dir / "to" / "film.mkv") == std::string(300000, 'f'));
    CHECK(read(dir / "to" / "Film" / "a.txt") == "abc");
    CHECK(read(dir / "to" / "Film" / "sub" / "b.txt") == "de");
    CHECK(fs::is_directory(dir / "to" / "Film" / "empty"));
    fs::remove_all(dir);
}

TEST_CASE("move: a stop during a copy removes the temp and leaves the original") {
    const auto dir = scratch("stop");
    write(dir / "dl" / "Film" / "a.txt", std::string(200000, 'a'));
    write(dir / "dl" / "Film" / "b.txt", std::string(200000, 'b'));
    fs::create_directories(dir / "to");
    const auto src = dir / "dl" / "Film";
    const auto before = listing(src);
    auto look = move_to::look(src, dir / "to");
    look.same_volume = false;
    const auto p = move_to::plan(src, dir / "to", look, Choice::ask, "0badf00d", nothing_taken);
    REQUIRE(p.way == Way::copy);
    std::stop_source stop;
    // Pause as soon as the first file is in: the copy stops at its next look.
    const auto m = move_to::run(src, p,
                                [&](move_to::Progress pr) {
                                    if (pr.done >= 200000) stop.request_stop();
                                },
                                stop.get_token());
    CHECK(m.end == move_to::End::stopped);
    CHECK_FALSE(fs::exists(p.temp));
    CHECK_FALSE(fs::exists(dir / "to" / "Film"));
    CHECK(listing(src) == before);
    CHECK(read(src / "a.txt") == std::string(200000, 'a'));
    fs::remove_all(dir);
}

TEST_CASE("move: Replace puts a file over the one there and merges a folder into the one there") {
    const auto dir = scratch("replace");
    write(dir / "dl" / "film.mkv", "new");
    write(dir / "to" / "film.mkv", "old");
    write(dir / "dl" / "Film" / "a.txt", "new a");
    write(dir / "dl" / "Film" / "sub" / "c.txt", "new c");
    write(dir / "to" / "Film" / "a.txt", "old a");
    write(dir / "to" / "Film" / "keep.txt", "yours");
    for (const bool copy : {false, true}) {
        CAPTURE(copy);
        // The target as it was before each round, so both rounds prove the replacement.
        write(dir / "to" / "film.mkv", "old");
        write(dir / "to" / "Film" / "a.txt", "old a");
        write(dir / "to" / "Film" / "keep.txt", "yours");
        fs::remove_all(dir / "to" / "Film" / "sub");
        for (const char* name : {"film.mkv", "Film"}) {
            CAPTURE(name);
            const auto src = dir / "dl" / name;
            auto look = move_to::look(src, dir / "to");
            look.same_volume = !copy;
            const auto p = move_to::plan(src, dir / "to", look, Choice::replace, move_to::new_token(), nothing_taken);
            REQUIRE(p.step == Step::move);
            CHECK(p.replace);
            const auto m = move_to::run(src, p, {}, std::stop_token{});
            CHECK(m.end == move_to::End::done);
            CHECK(m.why.empty());
            CHECK_FALSE(fs::exists(src));
            CHECK_FALSE(fs::exists(p.temp));
        }
        CHECK(read(dir / "to" / "film.mkv") == "new");
        CHECK(read(dir / "to" / "Film" / "a.txt") == "new a");
        CHECK(read(dir / "to" / "Film" / "sub" / "c.txt") == "new c");
        CHECK(read(dir / "to" / "Film" / "keep.txt") == "yours"); // nothing else in it touched
        // Again for the copy's turn.
        write(dir / "dl" / "film.mkv", "new");
        write(dir / "dl" / "Film" / "a.txt", "new a");
        write(dir / "dl" / "Film" / "sub" / "c.txt", "new c");
    }
    fs::remove_all(dir);
}

TEST_CASE("move: Keep both lands beside the one there") {
    const auto dir = scratch("both");
    write(dir / "dl" / "film.mkv", "new");
    write(dir / "to" / "film.mkv", "old");
    const auto src = dir / "dl" / "film.mkv";
    const auto p = move_to::plan(src, dir / "to", move_to::look(src, dir / "to"), Choice::keep_both, move_to::new_token(),
                                 [](const fs::path& q) { return fs::exists(q); });
    REQUIRE(p.step == Step::move);
    const auto m = move_to::run(src, p, {}, std::stop_token{});
    CHECK(m.end == move_to::End::done);
    CHECK(m.to == dir / "to" / "film (2).mkv");
    CHECK(read(dir / "to" / "film.mkv") == "old");
    CHECK(read(dir / "to" / "film (2).mkv") == "new");
    fs::remove_all(dir);
}

TEST_CASE("move: the result's own folder under another name is where it is, whatever the answer") {
    const auto dir = scratch("alias");
    write(dir / "dl" / "film.mkv", "film");
    write(dir / "dl" / "Film" / "a.txt", "a");
    junction(dir / "J", dir / "dl");        // the result's folder under another name
    junction(dir / "JF", dir / "dl" / "Film"); // the folder result itself
    for (const char* name : {"film.mkv", "Film"}) {
        CAPTURE(name);
        const auto src = dir / "dl" / name;
        const auto look = move_to::look(src, dir / "J");
        CHECK(look.here);
        for (const Choice answer : {Choice::ask, Choice::replace, Choice::keep_both}) {
            const auto p = move_to::plan(src, dir / "J", look, answer, move_to::new_token(), nothing_taken);
            CHECK(p.step == Step::here);
        }
    }
    // A folder into itself under another name.
    const auto into_itself = move_to::look(dir / "dl" / "Film", dir / "JF");
    CHECK(into_itself.inside);
    CHECK(move_to::plan(dir / "dl" / "Film", dir / "JF", into_itself, Choice::replace, "0badf00d", nothing_taken).step == Step::refuse);
    const auto below_itself = move_to::look(dir / "dl" / "Film", dir / "JF" / "deeper");
    CHECK(below_itself.inside);
    // A hard link of the file in the target is the file itself.
    fs::create_directories(dir / "to");
    fs::create_hard_link(dir / "dl" / "film.mkv", dir / "to" / "film.mkv");
    const auto linked = move_to::look(dir / "dl" / "film.mkv", dir / "to");
    CHECK(linked.alias);
    const auto p = move_to::plan(dir / "dl" / "film.mkv", dir / "to", linked, Choice::replace, "0badf00d", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why == std::format("Not moved: film.mkv in {} is this same file under another name.", util::path_to_utf8(dir / "to")));
    // Everything still there.
    CHECK(read(dir / "dl" / "film.mkv") == "film");
    CHECK(read(dir / "dl" / "Film" / "a.txt") == "a");
    fs::remove(dir / "J");
    fs::remove(dir / "JF");
    fs::remove_all(dir);
}

TEST_CASE("move: a copy that can't read its source leaves the source and no temp") {
    const auto dir = scratch("unreadable");
    write(dir / "dl" / "film.mkv", std::string(100000, 'f'));
    fs::create_directories(dir / "to");
    const auto src = dir / "dl" / "film.mkv";
    const auto p = plan_of(src, dir / "to", Choice::ask, true);
    REQUIRE(p.way == Way::copy);
    move_to::Moved m;
    {
        const Held held(src);
        m = move_to::run(src, p, {}, std::stop_token{});
    }
    CHECK(m.end == move_to::End::failed);
    CHECK(m.why.starts_with("Not moved: "));
    CHECK_FALSE(m.partly);
    CHECK(read(src) == std::string(100000, 'f'));
    CHECK_FALSE(fs::exists(p.temp));
    CHECK_FALSE(fs::exists(dir / "to" / "film.mkv"));
    fs::remove_all(dir);
}

TEST_CASE("move: Replace into a folder checks the target first: a file held there stops it before anything moved") {
    const auto dir = scratch("held");
    write(dir / "dl" / "Film" / "a.txt", "new a");
    write(dir / "dl" / "Film" / "b.txt", "new b");
    write(dir / "to" / "Film" / "a.txt", "old a");
    write(dir / "to" / "Film" / "b.txt", "old b");
    const auto src = dir / "dl" / "Film";
    for (const bool copy : {false, true}) {
        CAPTURE(copy);
        const auto p = plan_of(src, dir / "to", Choice::replace, copy);
        REQUIRE(p.step == Step::move);
        move_to::Moved m;
        {
            const Held held(dir / "to" / "Film" / "b.txt");
            m = move_to::run(src, p, {}, std::stop_token{});
        }
        CHECK(m.end == move_to::End::failed);
        CHECK_FALSE(m.partly);
        CHECK(read(src / "a.txt") == "new a"); // nothing moved
        CHECK(read(src / "b.txt") == "new b");
        CHECK(read(dir / "to" / "Film" / "a.txt") == "old a");
        CHECK_FALSE(fs::exists(p.temp));
    }
    // A read-only file there is replaced (its mark cleared, as a removal does).
    fs::permissions(dir / "to" / "Film" / "a.txt", fs::perms::owner_write, fs::perm_options::remove);
    const auto m = move_to::run(src, plan_of(src, dir / "to", Choice::replace, false), {}, std::stop_token{});
    CHECK(m.end == move_to::End::done);
    CHECK(read(dir / "to" / "Film" / "a.txt") == "new a");
    CHECK(read(dir / "to" / "Film" / "b.txt") == "new b");
    CHECK_FALSE(fs::exists(src));
    fs::remove_all(dir);
}

TEST_CASE("move: a merge that fails midway says how far it got, and the same move again finishes it") {
    const auto dir = scratch("partly");
    write(dir / "dl" / "Film" / "a.txt", "new a");
    write(dir / "dl" / "Film" / "b.txt", "new b");
    write(dir / "to" / "Film" / "keep.txt", "yours");
    const auto src = dir / "dl" / "Film";
    const auto p = plan_of(src, dir / "to", Choice::replace, false);
    REQUIRE(p.step == Step::move);
    move_to::Moved m;
    {
        const Held held(src / "b.txt"); // it can't leave: a.txt moves first, then this one fails
        m = move_to::run(src, p, {}, std::stop_token{});
    }
    CHECK(m.end == move_to::End::failed);
    CHECK(m.partly);
    CHECK(m.why.starts_with(std::format("Partly moved: 1 of 2 files are in {}; the rest stayed in {}: ", util::path_to_utf8(dir / "to" / "Film"),
                                        util::path_to_utf8(src))));
    CHECK(read(dir / "to" / "Film" / "a.txt") == "new a");
    CHECK(read(src / "b.txt") == "new b");
    // Again, as Resume runs it with the same answer.
    const auto again = move_to::run(src, plan_of(src, dir / "to", Choice::replace, false), {}, std::stop_token{});
    CHECK(again.end == move_to::End::done);
    CHECK(read(dir / "to" / "Film" / "b.txt") == "new b");
    CHECK(read(dir / "to" / "Film" / "keep.txt") == "yours");
    CHECK_FALSE(fs::exists(src));
    fs::remove_all(dir);
}

TEST_CASE("move: only what was copied leaves the old place; a file that came meanwhile stays") {
    const auto dir = scratch("meanwhile");
    write(dir / "dl" / "Film" / "a.txt", std::string(100000, 'a'));
    write(dir / "dl" / "Film" / "sub" / "b.txt", "b");
    fs::create_directories(dir / "to");
    const auto src = dir / "dl" / "Film";
    const auto p = plan_of(src, dir / "to", Choice::ask, true);
    REQUIRE(p.way == Way::copy);
    bool written = false;
    const auto m = move_to::run(src, p,
                                [&](move_to::Progress pr) {
                                    // Another download puts a file in while the copy runs.
                                    if (!written && pr.done > 0) {
                                        write(src / "sub" / "late.txt", "late");
                                        written = true;
                                    }
                                },
                                std::stop_token{});
    REQUIRE(written);
    CHECK(m.end == move_to::End::done);
    CHECK(m.why == std::format("Moved, but 1 other file stayed in {}.", util::path_to_utf8(src)));
    CHECK(read(dir / "to" / "Film" / "a.txt") == std::string(100000, 'a'));
    CHECK(read(dir / "to" / "Film" / "sub" / "b.txt") == "b");
    CHECK(read(src / "sub" / "late.txt") == "late"); // kept, with its folder
    CHECK_FALSE(fs::exists(src / "a.txt"));
    CHECK_FALSE(fs::exists(src / "sub" / "b.txt"));
    fs::remove_all(dir);
}

TEST_CASE("move: a stop asked before it starts moves nothing") {
    const auto dir = scratch("early");
    write(dir / "dl" / "film.mkv", "film");
    fs::create_directories(dir / "to");
    const auto src = dir / "dl" / "film.mkv";
    std::stop_source stop;
    stop.request_stop();
    const auto m = move_to::run(src, plan_of(src, dir / "to", Choice::ask, false), {}, stop.get_token());
    CHECK(m.end == move_to::End::stopped);
    CHECK(read(src) == "film");
    CHECK_FALSE(fs::exists(dir / "to" / "film.mkv"));
    fs::remove_all(dir);
}

TEST_CASE("move: a path too long for Windows here is refused up front, in plain words") {
    auto look = clear_look();
    look.long_paths = false;
    const fs::path deep = "E:\\" + std::string(250, 's');
    auto p = move_to::plan(from(), deep, look, Choice::ask, "0badf00d", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why.starts_with(std::format("Not moved: {} is too long for Windows here (", util::path_to_utf8(deep / "film.mkv"))));
    // A folder's deepest file counts; and a copy's temp name is longer than its final one.
    const fs::path fits = "E:\\" + std::string(230, 's');
    look.from = On::folder;
    look.deepest = 10;
    CHECK(move_to::plan(from(), fits, look, Choice::ask, "0badf00d", nothing_taken).step == Step::move);
    look.deepest = 40;
    CHECK(move_to::plan(from(), fits, look, Choice::ask, "0badf00d", nothing_taken).step == Step::refuse);
    look.deepest = 10;
    look.same_volume = false;
    p = move_to::plan(from(), fits, look, Choice::ask, "0badf00d", nothing_taken);
    CHECK(p.step == Step::refuse);
    CHECK(p.why.find(util::path_to_utf8(p.temp)) != std::string::npos);
    // Long paths on: no limit.
    look.long_paths = true;
    look.deepest = 400;
    CHECK(move_to::plan(from(), deep, look, Choice::ask, "0badf00d", nothing_taken).step == Step::move);
}
