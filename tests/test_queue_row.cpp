#include <doctest/doctest.h>

// The Downloads table's rows as their actions see them (queue_row.hpp; UPLOADS.md 5.10, the
// audit): an upload's row never reaches what opens, shows or discards a download's local file, and
// a download's never what acts on an upload's server side.

#include "fetch.hpp"
#include "local_name.hpp"
#include "queue_row.hpp"
#include "util.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace grab;
using queue_row::Act;
using queue_row::Direction;

namespace {

queue_row::Row down_row(std::string path, std::filesystem::path dest, std::filesystem::path local_name = {},
                        local::Mapping mapping = {}) {
    return queue_row::Row{.direction = Direction::down,
                          .folder = false,
                          .server = "Main",
                          .path = std::move(path),
                          .dest = std::move(dest),
                          .local_name = std::move(local_name),
                          .source = {},
                          .mapping = std::move(mapping),
                          .dir_is_dest = false};
}

queue_row::Row up_row(std::string server, std::string path, std::filesystem::path source, bool folder = false) {
    return queue_row::Row{.direction = Direction::up,
                          .folder = folder,
                          .server = std::move(server),
                          .path = std::move(path),
                          .dest = {},
                          .local_name = {},
                          .source = std::move(source),
                          .mapping = {},
                          .dir_is_dest = false};
}

// A folder download row; `own`: a save-to rule's own folder, into `dest` itself.
queue_row::Row folder_row(std::string path, std::filesystem::path dest, bool own = false) {
    auto r = down_row(std::move(path), std::move(dest));
    r.folder = true;
    r.dir_is_dest = own;
    return r;
}

} // namespace

TEST_CASE("queue rows: every row action on an upload row acts on the upload, never on a download's local file") {
    // Each action, and whether it is an upload's (up) and a download's (down).
    const std::vector<std::pair<Act, std::pair<bool, bool>>> table = {
        // A download's local file: opened, its folder opened, its partial download deleted on a
        // cancel, the question about files already here.
        {Act::open, {false, true}},
        {Act::open_folder, {false, true}},
        {Act::discard_local, {false, true}},
        {Act::resolve_existing, {false, true}},
        // An upload's partial uploads removed on the server on a cancel, and the answer to its
        // question about files that turned up on the server.
        {Act::discard_server, {true, false}},
        {Act::resolve_server_existing, {true, false}},
    };
    for (const auto& [act, applies] : table) {
        CAPTURE(static_cast<int>(act));
        CHECK(queue_row::allows(Direction::up, act) == applies.first);
        CHECK(queue_row::allows(Direction::down, act) == applies.second);
    }

    // Cancel, and Skip on a folder's file (App::cancel_items, App::file_action): an upload's
    // unfinished work is undone on its server, never by deleting anything on this PC.
    const auto up_file = up_row("Main", "/srv/x.mkv", "E:\\Videos\\x.mkv");
    const auto up_folder = up_row("Main", "/srv/holiday", "E:\\Pictures\\holiday", true);
    CHECK(queue_row::undo_of(up_file) == Act::discard_server);
    CHECK(queue_row::undo_of(up_folder) == Act::discard_server);
    CHECK(queue_row::undo_of(down_row("/srv/x.mkv", "C:\\D")) == Act::discard_local);
    CHECK(queue_row::allows(Direction::up, queue_row::undo_of(up_file)));
    CHECK(queue_row::allows(Direction::down, queue_row::undo_of(down_row("/srv/x.mkv", "C:\\D"))));

    // Show in Explorer on a folder's file (App::show_file): an upload's is the file it sends,
    // whatever name it got on the server; a download's where it landed.
    CHECK(queue_row::local_file(up_folder, "sub/a.jpg") == std::filesystem::path("E:\\Pictures\\holiday\\sub\\a.jpg"));
    CHECK(queue_row::local_file(up_folder, "sub/a.jpg", "sub/a (2).jpg") ==
          std::filesystem::path("E:\\Pictures\\holiday\\sub\\a.jpg"));
    auto down_folder = down_row("/srv/holiday", "C:\\D");
    down_folder.folder = true;
    CHECK(queue_row::local_file(down_folder, "sub/a:b.jpg") == std::filesystem::path(L"C:\\D\\holiday\\sub\\a\uFF1Ab.jpg"));
    CHECK(queue_row::local_file(down_folder, "sub/a.jpg", "sub\\a (2).jpg") ==
          std::filesystem::path("C:\\D\\holiday\\sub\\a (2).jpg"));
    // Show in Explorer and Open folder on the row (App::open_item_folder): an upload's source.
    CHECK(queue_row::local_of(up_folder) == std::filesystem::path("E:\\Pictures\\holiday"));
}

TEST_CASE("queue rows: a row's local side, and the key that keeps two rows from running into one place") {
    // A download lands under the server's name made safe for Windows, or its Keep-both name.
    CHECK(queue_row::local_of(down_row("/srv/a:b.txt", "C:\\D")) == std::filesystem::path(L"C:\\D\\a\uFF1Ab.txt"));
    CHECK(queue_row::local_of(down_row("/srv/a.txt", "C:\\D", "a (2).txt")) == std::filesystem::path("C:\\D\\a (2).txt"));
    // An upload's local side is what it sends, never anything grab writes.
    const auto up = up_row("Main", "/srv/tv/x.mkv", "E:\\Videos\\x.mkv");
    CHECK(queue_row::local_of(up) == std::filesystem::path("E:\\Videos\\x.mkv"));

    // Two downloads into one place, however it is spelled, have one key.
    CHECK(queue_row::key(down_row("/a/x.bin", "D:\\Media\\")) == queue_row::key(down_row("/b/x.bin", "d:\\media")));
    CHECK(queue_row::key(down_row("/a/x.bin", "D:\\Media")) != queue_row::key(down_row("/a/y.bin", "D:\\Media")));
    // An upload's is where it goes on its server: the same file from two places is one upload, the
    // same name on another server another.
    CHECK(queue_row::key(up) == queue_row::key(up_row("Main", "/srv/tv/x.mkv", "F:\\other\\x.mkv")));
    CHECK(queue_row::key(up) != queue_row::key(up_row("Box", "/srv/tv/x.mkv", "E:\\Videos\\x.mkv")));
    CHECK(queue_row::key(up) != queue_row::key(up_row("Main", "/srv/tv/y.mkv", "E:\\Videos\\y.mkv")));
    CHECK(util::path_to_utf8(std::filesystem::path(queue_row::key(up))) == "up|Main|/srv/tv/x.mkv");
    // An upload and a download never share one, whatever their paths.
    CHECK(queue_row::key(up_row("Main", "C:\\D\\x.mkv", "C:\\D\\x.mkv")) != queue_row::key(down_row("/x.mkv", "C:\\D")));
}

TEST_CASE("queue rows: a download keeps the names it started with, so it goes on from its partial file (decision 4)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-queue-row-names";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const local::Mapping under{.replace = "_"};
    // A partial download of the server's a:b.bin, begun under `started` and paused.
    auto begin = [&](const queue_row::Row& row) {
        const auto target = queue_row::local_of(row);
        auto s = fetch::new_state("Main", row.path, 1024, "2026-01-01T00:00:00Z", 1024);
        s.ranges[0].done = 100;
        const auto files = fetch::partial_files(target, 1);
        REQUIRE(util::write_file_atomic(files.record, fetch::state_to_json(s)));
        REQUIRE(util::write_file_atomic(files.part, std::string(1024, 'x')));
        return target;
    };
    // Begun under the look-alikes, then Settings says '_': a row made now would land at a_b.bin,
    // where nothing was begun; the row in the list keeps its mapping and finds its partial file.
    const auto kept = down_row("/srv/a:b.bin", dir);
    CHECK(begin(kept) == dir / util::path_from_utf8("a：b.bin"));
    const auto now = down_row("/srv/a:b.bin", dir, {}, under);
    CHECK(queue_row::local_of(now) == dir / "a_b.bin");
    CHECK_FALSE(fetch::saved_progress(queue_row::local_of(now), "/srv/a:b.bin").has_value());
    CHECK(fetch::saved_progress(queue_row::local_of(kept), "/srv/a:b.bin") ==
          std::optional(std::pair<std::uint64_t, std::uint64_t>{100, 1024}));
    CHECK(queue_row::key(kept) != queue_row::key(now)); // two places on Windows
    // And the other way: begun under '_', then Default.
    const auto under_row = down_row("/srv/c?d.bin", dir, {}, under);
    CHECK(begin(under_row) == dir / "c_d.bin");
    CHECK_FALSE(fetch::saved_progress(queue_row::local_of(down_row("/srv/c?d.bin", dir)), "/srv/c?d.bin").has_value());
    CHECK(fetch::saved_progress(queue_row::local_of(under_row), "/srv/c?d.bin").has_value());
    // A folder's files likewise: its own folder and the file in it by the row's mapping.
    auto folder_row = down_row("/srv/Q: A?", dir, {}, under);
    folder_row.folder = true;
    CHECK(queue_row::local_file(folder_row, "e:1.mkv") == dir / "Q_ A_" / "e_1.mkv");
    folder_row.mapping = {};
    CHECK(queue_row::local_file(folder_row, "e:1.mkv") == dir / util::path_from_utf8("Q： A？") / util::path_from_utf8("e：1.mkv"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("queue rows: a download added to the list takes a row's starting names, or a number when it lands on another's") {
    const std::filesystem::path dest = "C:\\D";
    const local::Mapping under{.replace = "_"};
    const auto none = std::vector<queue_row::Row>{};

    // Nothing in the list: the names Settings gives now, no number.
    auto p = queue_row::place(down_row("/srv/a:b.bin", dest, {}, under), none);
    CHECK(p.mapping == under);
    CHECK(p.local_name.empty());
    CHECK_FALSE(p.twin);

    // A row of the same server file into the same place, begun under the look-alikes, while
    // Settings says '_' now: the new one takes the look-alikes and joins that row, so its partial
    // download goes on (decision 4).
    const auto begun = down_row("/srv/a:b.bin", dest);
    p = queue_row::place(down_row("/srv/a:b.bin", dest, {}, under), {begun});
    CHECK(p.mapping == local::Mapping{});
    CHECK(p.local_name.empty());
    CHECK(p.twin);
    // And the other way: begun under '_', then Default.
    p = queue_row::place(down_row("/srv/a:b.bin", dest), {down_row("/srv/a:b.bin", "c:\\d\\", {}, under)});
    CHECK(p.mapping == under);
    CHECK(p.twin);
    // The same file into another folder, or on another server, is a row of its own.
    p = queue_row::place(down_row("/srv/a:b.bin", "C:\\E", {}, under), {begun});
    CHECK(p.mapping == under);
    CHECK_FALSE(p.twin);
    auto other_server = begun;
    other_server.server = "Box";
    p = queue_row::place(down_row("/srv/a:b.bin", dest, {}, under), {other_server});
    CHECK(p.mapping == under);
    CHECK_FALSE(p.twin);
    CHECK(p.local_name.empty()); // a：b.bin there, a_b.bin here

    // Another server file whose name becomes the same (a:b and a?b with '_'): numbered, as the
    // grab command's picks are; the next one after it (3).
    const auto first = down_row("/srv/a:b.bin", dest, {}, under);
    p = queue_row::place(down_row("/srv/a?b.bin", dest, {}, under), {first});
    CHECK_FALSE(p.twin);
    CHECK(p.mapping == under);
    CHECK(p.local_name == std::filesystem::path("a_b (2).bin"));
    const auto second = down_row("/srv/a?b.bin", dest, p.local_name, under);
    p = queue_row::place(down_row("/srv/a_b.bin", dest, {}, under), {first, second});
    CHECK(p.local_name == std::filesystem::path("a_b (3).bin"));
    // A name that differs only in case, as Windows compares names, likewise.
    p = queue_row::place(down_row("/srv/README", dest), {down_row("/other/readme", "c:\\d")});
    CHECK(p.local_name == std::filesystem::path("README (2)"));
    // The numbered row is found again by its own pick, into the same folder however spelled: it
    // joins that row under its number, not a third name.
    p = queue_row::place(down_row("/srv/a?b.bin", "c:\\d\\", {}, under), {first, second});
    CHECK(p.local_name == std::filesystem::path("a_b (2).bin"));
    CHECK(p.twin);
    // Keep both's name likewise: the row that kept both, not a new one asking again.
    p = queue_row::place(down_row("/srv/x.bin", dest), {down_row("/srv/x.bin", dest, "x (2).bin")});
    CHECK(p.local_name == std::filesystem::path("x (2).bin"));
    CHECK(p.twin);

    // Folders: "name (2)", and its files go into the numbered folder.
    auto folder_a = down_row("/srv/Q:A", dest, {}, under);
    folder_a.folder = true;
    auto folder_b = down_row("/srv/Q?A", dest, {}, under);
    folder_b.folder = true;
    p = queue_row::place(folder_b, {folder_a});
    CHECK(p.local_name == std::filesystem::path("Q_A (2)"));
    folder_b.local_name = p.local_name;
    CHECK(queue_row::local_of(folder_b) == std::filesystem::path("C:\\D\\Q_A (2)"));
    CHECK(queue_row::local_file(folder_b, "e:1.mkv") == std::filesystem::path("C:\\D\\Q_A (2)\\e_1.mkv"));
    // A file and a folder landing on one name are numbered too.
    p = queue_row::place(down_row("/srv/Q*A", dest, {}, under), {folder_a});
    CHECK(p.local_name == std::filesystem::path("Q_A (2)"));
    // An upload's row never takes a download's name.
    p = queue_row::place(down_row("/srv/x.mkv", dest), {up_row("Main", "/srv/x.mkv", "C:\\D\\x.mkv")});
    CHECK(p.local_name.empty());
    CHECK_FALSE(p.twin);
}

TEST_CASE("queue rows: a save-to rule's own folder downloaded writes into the rule's target itself (dir_is_dest)") {
    // downloads/tv by its rule to E:\Series: its contents go into E:\Series, not E:\Series\tv.
    const auto own = folder_row("downloads/tv", "E:\\Series", true);
    CHECK(queue_row::local_of(own) == std::filesystem::path("E:\\Series"));
    CHECK(queue_row::local_file(own, "Lioness S03/ep08.mkv") == std::filesystem::path("E:\\Series\\Lioness S03\\ep08.mkv"));
    CHECK(queue_row::local_file(own, "a.mkv", "a (2).mkv") == std::filesystem::path("E:\\Series\\a (2).mkv"));
    // Without the flag, as every folder: DEST\<its name>.
    CHECK(queue_row::local_of(folder_row("downloads/tv", "E:\\Series")) == std::filesystem::path("E:\\Series\\tv"));
    // One place however it is spelled, and the same as a folder named Series downloaded into E:\.
    CHECK(queue_row::key(own) == queue_row::key(folder_row("downloads/tv", "e:\\SERIES\\", true)));
    CHECK(queue_row::key(own) == queue_row::key(folder_row("/srv/Series", "E:\\")));
    CHECK(queue_row::key(own) != queue_row::key(folder_row("downloads/tv", "E:\\Series")));
    // A drive's root as the target.
    CHECK(queue_row::local_file(folder_row("downloads/tv", "E:\\", true), "x.mkv") == std::filesystem::path("E:\\x.mkv"));
    // A file is never one: it lands under its name.
    auto file = down_row("downloads/tv/a.mkv", "E:\\Series");
    file.dir_is_dest = true;
    CHECK(queue_row::local_of(file) == std::filesystem::path("E:\\Series\\a.mkv"));

    // Never numbered, though another row lands there: overlaps keeps the two apart. The same pick
    // into the same target joins its row.
    auto p = queue_row::place(own, {folder_row("/srv/Series", "E:\\")});
    CHECK(p.local_name.empty());
    CHECK_FALSE(p.twin);
    p = queue_row::place(own, {folder_row("downloads/tv", "e:\\series", true)});
    CHECK(p.twin);
    CHECK(p.local_name.empty());
    // A numbered row of the same pick in that folder isn't it: that one writes in E:\Series\tv (2).
    auto numbered = folder_row("downloads/tv", "E:\\Series");
    numbered.local_name = "tv (2)";
    p = queue_row::place(own, {numbered});
    CHECK_FALSE(p.twin);
    CHECK(p.local_name.empty());
}

TEST_CASE("queue rows: rows that write in one place overlap: the same key, or a file or folder inside another's folder") {
    // The same file however its folder is spelled.
    CHECK(queue_row::overlaps(down_row("/a/x.bin", "D:\\Media\\"), down_row("/b/x.bin", "d:\\media")));
    // A file in a folder row's directory (ep08.mkv by a rule into E:\Series\Lioness S03, and the
    // Lioness S03 folder downloaded into E:\Series), either way round; deeper too.
    const auto season = folder_row("/srv/tv/Lioness S03", "E:\\Series");
    const auto ep = down_row("/srv/tv/Lioness S03/ep08.mkv", "E:\\Series\\Lioness S03");
    CHECK(queue_row::overlaps(ep, season));
    CHECK(queue_row::overlaps(season, ep));
    CHECK(queue_row::overlaps(down_row("/x/deep.mkv", "E:\\Series\\Lioness S03\\Extras\\2"), season));
    // A folder in a folder.
    CHECK(queue_row::overlaps(folder_row("/srv/tv/Lioness S03/Extras", "E:\\Series\\Lioness S03"), season));
    CHECK(queue_row::overlaps(folder_row("/srv/tv", "E:\\Series", true), season));
    // By whole names: tv2 isn't inside tv, and two files side by side don't meet.
    CHECK_FALSE(queue_row::overlaps(down_row("/a/f.mkv", "E:\\X\\tv2"), folder_row("/srv/tv", "E:\\X")));
    CHECK_FALSE(queue_row::overlaps(down_row("/a/f.mkv", "E:\\X"), down_row("/a/g.mkv", "E:\\X")));
    CHECK_FALSE(queue_row::overlaps(down_row("/a/tv.mkv", "E:\\X"), folder_row("/srv/tv", "E:\\X")));
    // Case and a separator at the end don't matter, as Windows compares names.
    CHECK(queue_row::overlaps(down_row("/a/ep08.mkv", "e:\\series\\lioness s03\\"), season));
    CHECK(queue_row::overlaps(down_row("/a/ep08.mkv", "E:/Series/Lioness S03"), season));
    // A rule's own folder against a file in its target, and not one beside it.
    const auto own = folder_row("downloads/tv", "E:\\Series\\", true);
    CHECK(queue_row::overlaps(down_row("/x/a.mkv", "E:\\Series"), own));
    CHECK(queue_row::overlaps(own, down_row("/x/a.mkv", "e:\\series\\Show A")));
    CHECK_FALSE(queue_row::overlaps(down_row("/x/a.mkv", "E:\\Series2"), own));
    CHECK_FALSE(queue_row::overlaps(down_row("/x/a.mkv", "E:\\"), own));
    // Two drives.
    CHECK_FALSE(queue_row::overlaps(down_row("/a/ep08.mkv", "D:\\Series\\Lioness S03"), season));
    // An upload meets only an upload of its own place on the server, never a download's folder.
    CHECK_FALSE(queue_row::overlaps(up_row("Main", "/srv/tv/Lioness S03/a.mkv", "E:\\Series\\Lioness S03\\a.mkv"), season));
    CHECK(queue_row::overlaps(up_row("Main", "/srv/x.mkv", "C:\\a\\x.mkv"), up_row("Main", "/srv/x.mkv", "D:\\b\\x.mkv")));
    CHECK_FALSE(queue_row::overlaps(up_row("Main", "/srv/x", "C:\\x", true), up_row("Main", "/srv/x/y.mkv", "C:\\x\\y.mkv")));
}

TEST_CASE("queue rows: which rows write a file, so cancelling another row leaves its partial download for them") {
    // ep08.mkv by a rule into E:\Series\Lioness S03, and the Lioness S03 folder into E:\Series:
    // each writes the other's file.
    const std::filesystem::path ep08 = R"(E:\Series\Lioness S03\ep08.mkv)";
    const auto season = folder_row("/srv/tv/Lioness S03", "E:\\Series");
    CHECK(queue_row::writes(down_row("/srv/tv/Lioness S03/ep08.mkv", "E:\\Series\\Lioness S03"), ep08));
    CHECK(queue_row::writes(season, ep08));
    CHECK(queue_row::writes(season, "e:\\series\\lioness s03\\Extras\\x.mkv"));
    CHECK(queue_row::writes(folder_row("downloads/tv", "E:\\Series\\", true), ep08));
    // Not a file beside it, another name, a folder named alike by whole names, or another drive.
    CHECK_FALSE(queue_row::writes(down_row("/srv/tv/Lioness S03/ep09.mkv", "E:\\Series\\Lioness S03"), ep08));
    CHECK_FALSE(queue_row::writes(folder_row("/srv/tv/Lioness", "E:\\Series"), ep08));
    CHECK_FALSE(queue_row::writes(folder_row("/srv/tv/Lioness S03", "D:\\Series"), ep08));
    // An upload never writes on this PC.
    CHECK_FALSE(queue_row::writes(up_row("Main", "/srv/tv/Lioness S03/ep08.mkv", ep08), ep08));
}

TEST_CASE("queue rows: a queued row waits while a running row writes where it would, and starts once that one is through") {
    const auto season = folder_row("/srv/tv/Lioness S03", "E:\\Series");
    const auto ep = down_row("/srv/tv/Lioness S03/ep08.mkv", "E:\\Series\\Lioness S03");
    const auto other = down_row("/srv/film/F.mkv", "E:\\Movies");
    // The queued rows in order, and the one running (if any).
    const auto start = [](const std::vector<queue_row::Row>& queued, const std::optional<queue_row::Row>& running,
                          const std::function<bool(std::size_t)>& allowed = {}) {
        const std::span<const queue_row::Row> runs = running ? std::span<const queue_row::Row>(&*running, 1) : std::span<const queue_row::Row>{};
        return queue_row::next_free(queued.size(), allowed, [&](std::size_t k) { return queued[k]; }, runs);
    };
    // The file inside the running folder waits; the row behind it, writing elsewhere, goes first.
    CHECK(start({ep}, {season}) == std::nullopt);
    CHECK(start({ep, other}, {season}) == std::optional<std::size_t>(1));
    // The folder waits while a file of its runs, and either goes once nothing runs there.
    CHECK(start({season}, {ep}) == std::nullopt);
    CHECK(start({ep, season}, {}) == std::optional<std::size_t>(0));
    CHECK(start({season}, {other}) == std::optional<std::size_t>(0));
    // A rule's own folder and a file in its target, from another server too.
    auto from_main2 = down_row("/elsewhere/ep01.mkv", "E:\\Series\\Show A");
    from_main2.server = "Main2";
    CHECK(start({from_main2}, {folder_row("downloads/tv", "E:\\Series", true)}) == std::nullopt);
    // What the window allows (its server's connections) is asked first; none allowed: none starts.
    CHECK(start({ep, other}, {}, [](std::size_t k) { return k == 1; }) == std::optional<std::size_t>(1));
    CHECK(start({ep, other}, {}, [](std::size_t) { return false; }) == std::nullopt);
    CHECK(start({}, {season}) == std::nullopt);
    // The same file into the same place, as before: one at a time.
    CHECK(start({down_row("/b/x.bin", "d:\\media")}, {down_row("/a/x.bin", "D:\\Media\\")}) == std::nullopt);
}
