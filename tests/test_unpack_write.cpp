// The write side of unpacking (src/unpack_write.cpp; AFTER-DOWNLOAD.md 3.5, 3.6, 3.7): where the
// files go, the name rules and every refusal, links and junctions, case twins, bombs and caps, the
// work folder and the move into place, times, clashes and their answers, free space through the
// disk seam, the end-marker decision, and the archives' fate with a fake Recycle Bin. Every archive
// here is built by the test itself: zips by libarchive's writer or byte by byte, stored RAR4 by
// tests/rar4_writer.hpp, and RAR5 from tests/data/unpack changed by the test.
//
// The one case that uses the real Recycle Bin runs only with GRAB_TEST_RECYCLE=1 (the shard runner
// refuses GRAB_TEST_* variables, so it never runs there): it recycles a few tiny files of its own
// and then takes exactly those back out of the bin.

#include "local_name.hpp"
#include "process.hpp"
#include "rar4_writer.hpp"
#include "space.hpp"
#include "trash.hpp"
#include "unpack.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <doctest/doctest.h>
#include <windows.h> // IWYU pragma: keep (CreateFileW, DeviceIoControl, DefineDosDeviceW)
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace grab;
namespace fs = std::filesystem;
namespace rar4 = grab::test::rar4;

namespace {

// The time every test archive gives its files: 2026-01-02 00:04:06 UTC.
constexpr std::int64_t test_time = 1767312246;

// A folder of its own in the temp folder, removed afterwards.
struct Dir {
    fs::path path;
    explicit Dir(std::string_view name) : path(fs::temp_directory_path() / "grab-test-unpack-write" / name) {
        std::error_code ec;
        fs::remove_all(path, ec);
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
    Dir(Dir&&) = delete;
    Dir& operator=(Dir&&) = delete;
};

void write_file(const fs::path& path, std::string_view bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
}

std::string read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// What a folder holds: each file's path below it ('/' between folders) with its bytes, and each
// folder's path with a '/' at its end.
std::map<std::string, std::string> tree(const fs::path& folder) {
    std::map<std::string, std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string rel = util::path_to_utf8(it->path().lexically_relative(folder));
        std::ranges::replace(rel, '\\', '/');
        if (it->is_directory() && !it->is_symlink()) out[rel + "/"] = "";
        else out[rel] = read_bytes(it->path());
    }
    return out;
}

// A file's modified time in seconds since 1970.
std::int64_t modified_of(const fs::path& p) {
    const auto t = std::chrono::clock_cast<std::chrono::system_clock>(fs::last_write_time(p));
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

// --- archives ---

// An entry of a zip libarchive's writer writes.
struct Item {
    std::string name; // UTF-8
    std::string data;
    std::string link; // a symbolic link to this, when not empty
    bool folder = false;
};
Item file(std::string name, std::string data) {
    return Item{.name = std::move(name), .data = std::move(data), .link = {}, .folder = false};
}

// A zip of `items` (stored, or deflated), every entry modified at test_time.
std::string zip_of(const std::vector<Item>& items, std::string_view compression = "store") {
    std::size_t total = 0;
    for (const auto& i : items) total += i.data.size() + i.name.size() + 256;
    const std::unique_ptr<archive, decltype(&archive_write_free)> owner(archive_write_new(), &archive_write_free);
    archive* a = owner.get();
    REQUIRE(a != nullptr);
    REQUIRE(archive_write_set_format_zip(a) == ARCHIVE_OK);
    REQUIRE(archive_write_set_format_option(a, "zip", "compression", std::string(compression).c_str()) == ARCHIVE_OK);
    std::string buffer(total + std::size_t{64} * 1024, '\0');
    std::size_t used = 0;
    REQUIRE(archive_write_open_memory(a, buffer.data(), buffer.size(), &used) == ARCHIVE_OK);
    for (const auto& item : items) {
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> e(archive_entry_new(), &archive_entry_free);
        archive_entry_set_pathname_utf8(e.get(), item.name.c_str());
        if (!item.link.empty()) {
            archive_entry_set_filetype(e.get(), AE_IFLNK);
            archive_entry_set_perm(e.get(), 0777);
            archive_entry_set_symlink_utf8(e.get(), item.link.c_str());
        } else {
            archive_entry_set_filetype(e.get(), item.folder ? AE_IFDIR : AE_IFREG);
            archive_entry_set_perm(e.get(), item.folder ? 0755 : 0644);
            archive_entry_set_size(e.get(), static_cast<la_int64_t>(item.data.size()));
        }
        archive_entry_set_mtime(e.get(), test_time, 0);
        REQUIRE(archive_write_header(a, e.get()) == ARCHIVE_OK);
        if (!item.data.empty()) {
            REQUIRE(archive_write_data(a, item.data.data(), item.data.size()) == static_cast<la_ssize_t>(item.data.size()));
        }
    }
    REQUIRE(archive_write_close(a) == ARCHIVE_OK);
    buffer.resize(used);
    return buffer;
}

// An entry of a zip written byte by byte: any name, and sizes that may lie.
struct Raw {
    std::string name; // the bytes as the headers hold them
    std::string data; // stored
    std::optional<std::uint32_t> size; // the uncompressed size both headers give; the data's own when not given
};

// A stored zip of `entries`, byte by byte (PKWARE's APPNOTE), with no UTF-8 flag.
std::string raw_zip(const std::vector<Raw>& entries) {
    namespace d = rar4::detail; // the same little-endian writers
    std::string zip;
    std::string directory;
    for (const auto& e : entries) {
        const auto offset = static_cast<std::uint32_t>(zip.size());
        const auto packed = static_cast<std::uint32_t>(e.data.size());
        const std::uint32_t size = e.size.value_or(packed);
        const std::uint32_t crc = rar4::crc32(e.data);
        const auto name_size = static_cast<std::uint32_t>(e.name.size());
        zip += "PK\x03\x04";
        d::put16(zip, 20);
        d::put16(zip, 0);
        d::put16(zip, 0); // stored
        d::put32(zip, 0);
        d::put32(zip, crc);
        d::put32(zip, packed);
        d::put32(zip, size);
        d::put16(zip, name_size);
        d::put16(zip, 0);
        zip += e.name + e.data;
        directory += "PK\x01\x02";
        d::put16(directory, 20);
        d::put16(directory, 20);
        d::put16(directory, 0);
        d::put16(directory, 0);
        d::put32(directory, 0);
        d::put32(directory, crc);
        d::put32(directory, packed);
        d::put32(directory, size);
        d::put16(directory, name_size);
        d::put16(directory, 0);
        d::put16(directory, 0);
        d::put16(directory, 0);
        d::put16(directory, 0);
        d::put32(directory, 0);
        d::put32(directory, offset);
        directory += e.name;
    }
    const auto at = static_cast<std::uint32_t>(zip.size());
    zip += directory;
    zip += "PK\x05\x06";
    d::put32(zip, 0);
    d::put16(zip, static_cast<std::uint32_t>(entries.size()));
    d::put16(zip, static_cast<std::uint32_t>(entries.size()));
    d::put32(zip, static_cast<std::uint32_t>(directory.size()));
    d::put32(zip, at);
    d::put16(zip, 0);
    return zip;
}

// A little-endian number of `Bytes` bytes at `at`.
template <std::size_t Bytes>
std::uint64_t get_le(const std::string& s, std::size_t at) {
    std::uint64_t v = 0;
    for (std::size_t i = Bytes; i-- > 0;) v = (v << 8U) | static_cast<unsigned char>(s.at(at + i));
    return v;
}
void set_le32(std::string& s, std::size_t at, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) s.at(at + i) = static_cast<char>((v >> (8U * i)) & 0xFFU);
}

// Makes the zip's entry `name` say its uncompressed size is `size`, wherever the zip says it: the
// central directory, the local header (when it gives one), and the data descriptor after the data
// (libarchive's writer streams, so it writes one). Not for Zip64 entries.
void set_zip_size(std::string& zip, std::string_view name, std::uint32_t size) {
    for (std::size_t at = zip.find("PK\x01\x02"); at != std::string::npos; at = zip.find("PK\x01\x02", at + 4)) {
        const auto name_size = static_cast<std::size_t>(get_le<2>(zip, at + 28));
        if (zip.substr(at + 46, name_size) != name) continue;
        REQUIRE(get_le<4>(zip, at + 24) != 0xFFFFFFFFU);
        set_le32(zip, at + 24, size);
        const auto local = static_cast<std::size_t>(get_le<4>(zip, at + 42));
        REQUIRE(zip.substr(local, 4) == "PK\x03\x04");
        if (get_le<4>(zip, local + 22) != 0) set_le32(zip, local + 22, size);
        if ((get_le<2>(zip, local + 6) & 0x8U) != 0) {
            const std::size_t data = local + 30 + get_le<2>(zip, local + 26) + get_le<2>(zip, local + 28);
            const std::size_t descriptor = data + get_le<4>(zip, at + 20);
            REQUIRE(zip.substr(descriptor, 4) == "PK\x07\x08");
            set_le32(zip, descriptor + 12, size);
        }
        return;
    }
    FAIL("no entry ", name);
}

// The tests' content: letters and spaces from a fixed generator.
struct Sample {
    std::size_t size = 0;
    std::uint32_t seed = 0;
};
std::string sample(const Sample& how) {
    std::string out;
    out.reserve(how.size);
    std::uint32_t state = how.seed;
    while (out.size() < how.size) {
        state = state * 1664525U + 1013904223U;
        out += (state >> 16U) % 7U == 0 ? ' ' : static_cast<char>('a' + (state >> 24U) % 26U);
    }
    return out;
}

// Writes `parts` (bytes) into `folder` as `names`; their paths.
std::vector<fs::path> put(const fs::path& folder, const std::vector<std::string>& names, const std::vector<std::string>& parts) {
    REQUIRE(names.size() == parts.size());
    std::vector<fs::path> paths;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        paths.push_back(folder / util::path_from_utf8(names[i]));
        write_file(paths.back(), parts[i]);
    }
    return paths;
}

// A stored RAR4 set of `files` named show.rar, show.r00, ... in `folder`, at most `volume_data`
// bytes of data a part (one archive when 0).
std::vector<fs::path> rar4_set(const fs::path& folder, const std::vector<rar4::File>& files, std::size_t volume_data) {
    const auto parts = rar4::write(files, volume_data, rar4::Naming::old);
    return put(folder, rar4::part_names("show", parts.size(), rar4::Naming::old), parts);
}

// An .sfv naming `parts` with their CRC32s (and `extra` lines as they are).
std::string sfv_of(const std::vector<fs::path>& parts, std::string_view extra = {}) {
    std::string text = "; made by the tests\r\n";
    for (const auto& p : parts) text += std::format("{} {:08x}\r\n", util::path_to_utf8(p.filename()), rar4::crc32(read_bytes(p)));
    return text + std::string(extra);
}

// --- running an unpack ---

// A fake Recycle Bin: it moves what it takes into its own folder, or leaves every file as `answer`
// says.
struct FakeBin {
    fs::path folder;
    trash::Stayed answer = trash::Stayed::no;
    std::vector<fs::path> asked;
};

std::vector<trash::Gone> fake_recycle(FakeBin& bin, std::span<const fs::path> files) {
    std::vector<trash::Gone> out;
    for (const auto& f : files) {
        bin.asked.push_back(f);
        if (bin.answer != trash::Stayed::no) {
            out.push_back(trash::Gone{.stayed = bin.answer, .why = {}, .bin = {}});
            continue;
        }
        fs::create_directories(bin.folder);
        const fs::path to = bin.folder / f.filename();
        std::error_code ec;
        fs::rename(f, to, ec);
        out.push_back(ec ? trash::Gone{.stayed = trash::Stayed::failed, .why = ec.message(), .bin = {}}
                         : trash::Gone{.stayed = trash::Stayed::no, .why = {}, .bin = to});
    }
    return out;
}

// How a test runs an unpack: the real disk unless `free` is given (then every drive is "T:" with
// that much free), the fake bin, the limits, a cancel.
struct With {
    std::optional<std::uint64_t> free;
    FakeBin* bin = nullptr;
    unpack::Limits limits;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(const unpack::Event&)> on_event;
    std::optional<bool> long_paths; // as Windows has them, unless given
};
With plain() {
    return With{.free = std::nullopt, .bin = nullptr, .limits = unpack::Limits{}, .cancel = nullptr, .on_event = {}, .long_paths = std::nullopt};
}

struct Ran {
    unpack::Unpacked result;
    std::vector<unpack::Event> events;

    template <class T>
    [[nodiscard]] std::vector<T> all() const {
        std::vector<T> out;
        for (const auto& e : events) {
            if (const T* t = std::get_if<T>(&e)) out.push_back(*t);
        }
        return out;
    }
};

Ran unpack_with(const unpack::Request& request, const With& with) {
    Ran ran;
    unpack::Seams seams = unpack::real_seams();
    if (with.free) {
        const std::uint64_t free = *with.free;
        seams.disk = space::Disk{.drive_of = [](const fs::path&) { return std::string("T:"); },
                                 .free_bytes = [free](const fs::path&) { return std::optional<std::uint64_t>(free); }};
    }
    // The real Recycle Bin is never called here: without a fake bin, nothing is recycled.
    seams.recycle = [&with](std::span<const fs::path> files) {
        if (with.bin != nullptr) return fake_recycle(*with.bin, files);
        FAIL("the Recycle Bin was asked without a fake bin");
        return std::vector<trash::Gone>{};
    };
    seams.cancel = with.cancel;
    seams.limits = with.limits;
    seams.long_paths = with.long_paths;
    seams.event = [&](const unpack::Event& e) {
        ran.events.push_back(e);
        if (with.on_event) with.on_event(e);
    };
    ran.result = unpack::run(request, seams);
    return ran;
}
Ran unpack_with(const unpack::Request& request) {
    return unpack_with(request, plain());
}

unpack::Request request_of(const std::vector<fs::path>& parts, const fs::path& target,
                           unpack::Placement placement = unpack::Placement::folder) {
    unpack::Request r{.parts = {},
                      .sfv = {},
                      .sfv_passed = false,
                      .target = target,
                      .placement = placement,
                      .mapping = {},
                      .existing = existing::Choice::ask,
                      .fate = unpack::Fate::keep};
    for (const auto& p : parts) r.parts.push_back(unpack::Source{.path = p, .own = true});
    return r;
}

// A clean, good unpack.
void check_done(const Ran& ran) {
    CAPTURE(ran.result.message);
    CHECK(ran.result.end == unpack::End::done);
    CHECK(ran.result.good);
}

// A failure that wrote nothing: the target holds what it held, and no work folder is left.
void check_nothing_written(const Ran& ran, const fs::path& target, const std::map<std::string, std::string>& before) {
    CAPTURE(ran.result.message);
    CHECK(ran.result.end != unpack::End::done);
    CHECK(tree(target) == before);
    CHECK(ran.all<unpack::Placed>().empty());
}

// A junction at `link` to `to` (no rights needed), made by cmd's mklink.
void junction(const fs::path& link, const fs::path& to) {
    const std::vector<std::string> argv{"cmd.exe", "/d", "/c", "mklink", "/J", util::path_to_utf8(link), util::path_to_utf8(to)};
    const auto r = proc::run_capture(argv, proc::RunOptions{.stop = {}, .detached = true, .input = std::nullopt, .on_output = {}, .environment = {}, .memory_limit = std::nullopt});
    REQUIRE(r.has_value());
    REQUIRE(r->exit_code == 0);
    REQUIRE(fs::is_directory(link));
}

} // namespace

TEST_CASE("unpack write: a zip in a folder download lands beside it, each file with its archive's time, and the work folder goes") {
    const Dir dir("beside");
    const fs::path target = dir.path / "Film.2024-GRP";
    const auto parts = put(target, {"film.zip"}, {zip_of({file("film.mkv", sample({.size = 5000, .seed = 1})), file("Subs/film.srt", sample({.size = 300, .seed = 2})),
                                                          Item{.name = "Empty", .data = {}, .link = {}, .folder = true}})});
    const Ran ran = unpack_with(request_of(parts, target));
    check_done(ran);
    CHECK(ran.result.files == 2);
    CHECK(ran.result.bytes == 5300);
    CHECK(ran.result.into == target);
    CHECK(ran.result.single.empty());
    CHECK(ran.result.message ==
          std::format("Unpacked film (1 part): 2 files, 5.2 KiB, into {}.", util::path_to_utf8(target)));
    const auto now = tree(target);
    CHECK(now.size() == 5); // film.zip, film.mkv, Subs/, Subs/film.srt, Empty/
    CHECK(now.at("film.mkv") == sample({.size = 5000, .seed = 1}));
    CHECK(now.at("Subs/film.srt") == sample({.size = 300, .seed = 2}));
    CHECK(now.contains("Empty/"));
    CHECK(modified_of(target / "film.mkv") == test_time);
    CHECK(modified_of(target / "Subs" / "film.srt") == test_time);
    CHECK_FALSE(fs::exists(target / "film.grabunpack"));
    // The events: the headers, the work folder, each file placed, in that order.
    const auto headers = ran.all<unpack::Headers>();
    REQUIRE(headers.size() == 1);
    CHECK(headers[0].files == 2);
    CHECK(headers[0].folders == 1);
    CHECK(headers[0].bytes == 5300);
    CHECK(headers[0].into == target);
    CHECK_FALSE(headers[0].own_folder);
    const auto work = ran.all<unpack::Work>();
    REQUIRE(work.size() == 1);
    CHECK(work[0].path == target / "film.grabunpack");
    const auto placed = ran.all<unpack::Placed>();
    REQUIRE(placed.size() == 2);
    CHECK(placed[0].path == target / "film.mkv");
    CHECK(placed[0].size == 5000);
    CHECK(std::holds_alternative<unpack::Headers>(ran.events.front()));
    CHECK(std::holds_alternative<unpack::Placed>(ran.events.back()));
}

TEST_CASE("unpack write: decision 2: a lone archive of several things gets a folder named after it; one file or one top folder lands beside it") {
    const Dir dir("decision-2");
    const fs::path target = dir.path / "Downloads";
    const auto several = zip_of({file("IMG_0001.jpg", "one"), file("IMG_0002.jpg", "two")});
    SUBCASE("lone, several: Downloads\\photos\\") {
        const auto parts = put(target, {"photos.zip"}, {several});
        const Ran ran = unpack_with(request_of(parts, target, unpack::Placement::lone));
        check_done(ran);
        CHECK(ran.result.into == target / "photos");
        CHECK(read_bytes(target / "photos" / "IMG_0002.jpg") == "two");
        REQUIRE(ran.all<unpack::Headers>().size() == 1);
        CHECK(ran.all<unpack::Headers>()[0].own_folder);
    }
    SUBCASE("at the top of a Save-to rule's own folder: as a lone one") {
        const auto parts = put(target, {"photos.zip"}, {several});
        const Ran ran = unpack_with(request_of(parts, target, unpack::Placement::rule_folder));
        check_done(ran);
        CHECK(read_bytes(target / "photos" / "IMG_0001.jpg") == "one");
    }
    SUBCASE("in a folder download: beside it, whatever it holds") {
        const auto parts = put(target, {"photos.zip"}, {several});
        check_done(unpack_with(request_of(parts, target, unpack::Placement::folder)));
        CHECK(read_bytes(target / "IMG_0001.jpg") == "one");
    }
    SUBCASE("lone, one file: beside it") {
        const auto parts = put(target, {"film.zip"}, {zip_of({file("film.mkv", "film")})});
        const Ran ran = unpack_with(request_of(parts, target, unpack::Placement::lone));
        check_done(ran);
        CHECK(read_bytes(target / "film.mkv") == "film");
        CHECK(ran.result.single == target / "film.mkv");
    }
    SUBCASE("lone, one top folder: beside it") {
        const auto parts = put(target, {"album.zip"}, {zip_of({file("Album/01.flac", "1"), file("Album/02.flac", "2")})});
        check_done(unpack_with(request_of(parts, target, unpack::Placement::lone)));
        CHECK(read_bytes(target / "Album" / "02.flac") == "2");
        CHECK_FALSE(fs::exists(target / "album"  / "Album"));
    }
    SUBCASE("the folder's name taken by a file: photos (2)") {
        const auto parts = put(target, {"photos.zip"}, {several});
        write_file(target / "photos", "a file of yours");
        const Ran ran = unpack_with(request_of(parts, target, unpack::Placement::lone));
        check_done(ran);
        CHECK(read_bytes(target / "photos") == "a file of yours");
        CHECK(read_bytes(target / "photos (2)" / "IMG_0001.jpg") == "one");
    }
    SUBCASE("the folder's name taken by a folder: into it, its files meeting the clash rule") {
        const auto parts = put(target, {"photos.zip"}, {several});
        write_file(target / "photos" / "IMG_0001.jpg", "yours");
        write_file(target / "photos" / "mine.txt", "mine");
        const Ran ran = unpack_with(request_of(parts, target, unpack::Placement::lone));
        CHECK(ran.result.end == unpack::End::clash);
        CHECK(read_bytes(target / "photos" / "IMG_0001.jpg") == "yours");
        CHECK_FALSE(fs::exists(target / "photos" / "IMG_0002.jpg"));
    }
}

TEST_CASE("unpack write: an entry whose name leaves its folder refuses the whole archive, and nothing is written") {
    const Dir dir("unsafe");
    const fs::path source = dir.path / "source";
    const fs::path target = dir.path / "target";
    fs::create_directories(target);
    write_file(target / "yours.txt", "yours");
    const auto before = tree(target);
    for (const std::string bad : {"../evil.txt", "a/../../evil.txt", R"(a\..\..\evil.txt)", "..", "/evil.txt", R"(\evil.txt)", "C:evil.txt",
                                  "C:/evil.txt", R"(c:\evil.txt)", R"(\\server\share\evil.txt)", "//server/share/evil.txt",
                                  R"(\\?\C:\evil.txt)", "sub/../../../evil.txt"}) {
        CAPTURE(bad);
        // A good file first, so a writer that went entry by entry would have written it.
        const auto parts = put(source, {"set.zip"}, {raw_zip({Raw{.name = "good.txt", .data = "good", .size = std::nullopt},
                                                              Raw{.name = bad, .data = "evil", .size = std::nullopt}})});
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, before);
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message.starts_with("Not unpacked: the archive names a file outside its folder ("));
        CHECK(ran.result.message.ends_with("). Nothing was written."));
        CHECK_FALSE(ran.result.entry.empty());
        CHECK(ran.all<unpack::Work>().empty());
        CHECK_FALSE(fs::exists(dir.path / "evil.txt"));
        CHECK_FALSE(fs::exists(source / "evil.txt"));
    }
    // RAR4 names, as UnRAR gives them ('\' in the archive).
    for (const std::string bad : {R"(..\evil.txt)", R"(sub\..\..\evil.txt)"}) {
        CAPTURE(bad);
        fs::remove_all(source);
        const auto parts = rar4_set(source, {rar4::File{.name = "good.txt", .data = "good"}, rar4::File{.name = bad, .data = "evil"}}, 0);
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, before);
        CHECK(ran.result.message.starts_with("Not unpacked: the archive names a file outside its folder"));
        CHECK_FALSE(fs::exists(dir.path / "evil.txt"));
    }
}

TEST_CASE("unpack write: names Windows can't use go through local::name, with grab's look-alikes and with a chosen character") {
    const Dir dir("names");
    const std::vector<std::string> names{"CON", "aux.txt", "COM1.log", "end.", "space ", "ab:c.txt", "q?.txt", "REPORT~1.DOC",
                                         "dot./x.txt", "tab\x01.txt", "./plain.txt"};
    std::vector<Raw> raws;
    for (std::size_t i = 0; i < names.size(); ++i) raws.push_back(Raw{.name = names[i], .data = std::to_string(i), .size = std::nullopt});
    for (const std::string mapping : {"", "_"}) {
        CAPTURE(mapping);
        const fs::path target = dir.path / (mapping.empty() ? "look-alikes" : "underscore");
        const auto parts = put(target, {"names.zip"}, {raw_zip(raws)});
        auto request = request_of(parts, target);
        request.mapping = local::Mapping{.replace = mapping};
        check_done(unpack_with(request));
        for (std::size_t i = 0; i < names.size(); ++i) {
            CAPTURE(names[i]);
            fs::path expected = target;
            std::string name = names[i];
            if (name.starts_with("./")) name = name.substr(2);
            for (const auto& part : {name.substr(0, name.find('/')), name.find('/') == std::string::npos ? std::string() : name.substr(name.find('/') + 1)}) {
                if (!part.empty()) expected /= util::path_from_utf8(local::name(part, request.mapping));
            }
            CHECK(read_bytes(expected) == std::to_string(i));
        }
        // A few written out: devices and 8.3 shapes get "_", the rest look-alikes or the character.
        CHECK(fs::exists(target / "CON_"));
        CHECK(fs::exists(target / "aux_.txt"));
        CHECK(fs::exists(target / "REPORT~1_.DOC"));
        CHECK(fs::exists(target / util::path_from_utf8(mapping.empty() ? "ab\xef\xbc\x9a" "c.txt" : "ab_c.txt")));
        CHECK(fs::exists(target / "plain.txt"));
    }
}

TEST_CASE("unpack write: links in the archive are skipped and counted, and the archives are kept") {
    const Dir dir("links");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"l.zip"}, {zip_of({file("a.txt", "a"), Item{.name = "link", .data = {}, .link = "a.txt", .folder = false},
                                                        Item{.name = "dir/escape", .data = {}, .link = "../../..", .folder = false}})});
    FakeBin bin{.folder = dir.path / "bin", .answer = trash::Stayed::no, .asked = {}};
    auto request = request_of(parts, target);
    request.fate = unpack::Fate::recycle;
    With with = plain();
    with.bin = &bin;
    const Ran ran = unpack_with(request, with);
    CHECK(ran.result.end == unpack::End::done);
    CHECK_FALSE(ran.result.good);
    CHECK(ran.result.links == 2);
    CHECK(ran.result.message.ends_with("2 links were skipped, so the archives were kept."));
    CHECK(bin.asked.empty());
    CHECK(fs::exists(parts[0]));
    CHECK(read_bytes(target / "a.txt") == "a");
    CHECK_FALSE(fs::exists(fs::symlink_status(target / "link")));
    CHECK_FALSE(fs::exists(target / "dir"));
}

TEST_CASE("unpack write: a link or junction on an entry's way refuses the unpack, naming it; nothing goes through it") {
    const Dir dir("junction");
    const fs::path target = dir.path / "t";
    const fs::path elsewhere = dir.path / "elsewhere";
    fs::create_directories(target);
    fs::create_directories(elsewhere);
    junction(target / "Subs", elsewhere);
    const auto parts = put(dir.path / "src", {"set.zip"}, {zip_of({file("film.mkv", "film"), file("Subs/x.srt", "subs")})});
    const auto before = tree(target);
    const Ran ran = unpack_with(request_of(parts, target));
    check_nothing_written(ran, target, before);
    CHECK(ran.result.message == std::format("Not unpacked: {} is a link to another place.", util::path_to_utf8(target / "Subs")));
    CHECK(tree(elsewhere).empty());
    // The set's own folder (a lone archive of several things) as a junction: the same.
    junction(target / "set", elsewhere);
    const Ran lone = unpack_with(request_of(parts, target, unpack::Placement::lone));
    CHECK(lone.result.end == unpack::End::failed);
    CHECK(lone.result.message == std::format("Not unpacked: {} is a link to another place.", util::path_to_utf8(target / "set")));
    CHECK(tree(elsewhere).empty());
    fs::remove(target / "Subs");
    fs::remove(target / "set");
}

TEST_CASE("unpack write: case twins: the second file gets (2), and folders that differ by case are one") {
    const Dir dir("twins");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"twins.zip"}, {zip_of({file("Readme.TXT", "1"), file("readme.txt", "2"), file("README.txt", "3"),
                                                           file("Sub/a.txt", "a"), file("SUB/b.txt", "b"), file("x", "file x"),
                                                           file("X/y.txt", "y"), file("same.txt", "first"), file("same.txt", "second")})});
    check_done(unpack_with(request_of(parts, target)));
    CHECK(read_bytes(target / "Readme.TXT") == "1");
    CHECK(read_bytes(target / "readme (2).txt") == "2");
    CHECK(read_bytes(target / "README (3).txt") == "3");
    CHECK(read_bytes(target / "Sub" / "a.txt") == "a");
    CHECK(read_bytes(target / "Sub" / "b.txt") == "b");
    CHECK(read_bytes(target / "x (2)") == "file x");
    CHECK(read_bytes(target / "X" / "y.txt") == "y");
    CHECK(read_bytes(target / "same.txt") == "first");
    CHECK(read_bytes(target / "same (2).txt") == "second");
}

TEST_CASE("unpack write: an entry that holds more data than its header gives stops the unpack as damaged") {
    const Dir dir("longer");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    const auto parts = put(dir.path / "src", {"long.zip"}, {raw_zip({Raw{.name = "first.txt", .data = "first", .size = std::nullopt},
                                                                      Raw{.name = "long.bin", .data = sample({.size = 5000, .seed = 3}), .size = 100}})});
    const Ran ran = unpack_with(request_of(parts, target));
    check_nothing_written(ran, target, {});
    CHECK(ran.result.end == unpack::End::failed);
    // libarchive 3.8.11 checks this itself as it reads, before it hands the data on, so grab's own
    // check ("long.bin holds more data than its header gives") stays a second guard none of the
    // readers reaches now.
    CHECK(ran.result.message.starts_with("Unpack failed: the archive is damaged ("));
    CHECK(ran.result.message.find("expected 100") != std::string::npos);
    CHECK(ran.result.entry == "long.bin");
    // Deflated: 16 MiB of zeros whose headers say 100 bytes. The read stops at its first block past
    // the size, not at the entry's end.
    std::string zip = zip_of({file("first.txt", "first"), file("zeros.bin", std::string(std::size_t{16} << 20U, '\0'))}, "deflate");
    set_zip_size(zip, "zeros.bin", 100);
    const auto deflated = put(dir.path / "src2", {"zeros.zip"}, {zip});
    const Ran stopped = unpack_with(request_of(deflated, target));
    check_nothing_written(stopped, target, {});
    CAPTURE(stopped.result.message);
    CHECK(stopped.result.entry == "zeros.bin");
    const std::string_view m = stopped.result.message;
    const auto at = m.find("read at least ");
    REQUIRE(at != std::string_view::npos);
    CHECK(std::stoull(std::string(m.substr(at + 14, m.find(',', at) - at - 14))) < std::uint64_t{1} << 20U);
}

TEST_CASE("unpack write: bombs: the whole set's 1000:1 rule over 1 GiB on the headers' sizes, an overlapping zip, and the limits' values") {
    const unpack::Limits limits;
    CHECK(limits.ratio == 1000);
    CHECK(limits.floor == std::uint64_t{1} << 30U);
    CHECK(limits.entries == 100000);
    CHECK(limits.reserve == std::uint64_t{64} << 20U);
    const Dir dir("bomb");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    {
        // Two entries whose headers declare 2 GiB each over a few bytes: refused on the sizes alone,
        // before any data is read.
        const auto parts = put(dir.path / "src", {"lies.zip"}, {raw_zip({Raw{.name = "a.bin", .data = "tiny", .size = 0x80000000U},
                                                                          Raw{.name = "b.bin", .data = "tiny", .size = 0x80000000U}})});
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, {});
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message == std::format("Not unpacked: {} would unpack to 4.0 GiB.", util::format_size(fs::file_size(parts[0]))));
        CHECK(ran.all<unpack::Headers>().empty());
    }
    {
        // Fifield's overlap: 1 MiB of zeros deflated once, and 1100 directory entries that all point
        // at its one local header (1.07 GiB declared from 65 KiB). libarchive's seekable reader
        // reads each local header once, so the set holds one entry: nothing to refuse.
        const std::string one = zip_of({file("zeros", std::string(std::size_t{1} << 20U, '\0'))}, "deflate");
        const auto end = one.rfind("PK\x05\x06");
        REQUIRE(end != std::string::npos);
        const auto directory_at = static_cast<std::size_t>(static_cast<unsigned char>(one[end + 16])) |
                                  (static_cast<std::size_t>(static_cast<unsigned char>(one[end + 17])) << 8U) |
                                  (static_cast<std::size_t>(static_cast<unsigned char>(one[end + 18])) << 16U);
        const std::string local = one.substr(0, directory_at);
        const std::string central = one.substr(directory_at, end - directory_at);
        std::string zip = local;
        std::string directory;
        for (int i = 0; i < 1100; ++i) directory += central;
        zip += directory;
        namespace d = rar4::detail;
        zip += "PK\x05\x06";
        d::put32(zip, 0);
        d::put16(zip, 1100);
        d::put16(zip, 1100);
        d::put32(zip, static_cast<std::uint32_t>(directory.size()));
        d::put32(zip, static_cast<std::uint32_t>(local.size()));
        d::put16(zip, 0);
        const auto parts = put(dir.path / "src2", {"overlap.zip"}, {zip});
        const Ran ran = unpack_with(request_of(parts, target));
        CHECK(ran.result.end == unpack::End::done);
        CHECK(ran.result.files == 1);
        REQUIRE(ran.all<unpack::Headers>().size() == 1);
        CHECK(ran.all<unpack::Headers>()[0].entries == 1);
        CHECK(fs::file_size(target / "zeros") == std::uint64_t{1} << 20U);
        fs::remove(target / "zeros");
    }
    {
        // A set under both limits unpacks; with smaller limits (as tests pass them) it is a bomb.
        const auto parts = put(dir.path / "src3", {"small.zip"}, {zip_of({file("zeros", std::string(100000, '\0'))}, "deflate")});
        check_done(unpack_with(request_of(parts, target)));
        fs::remove(target / "zeros");
        With with = plain();
        with.limits.ratio = 10;
        with.limits.floor = 1000;
        const Ran ran = unpack_with(request_of(parts, target), with);
        CHECK(ran.result.message.starts_with("Not unpacked: "));
        CHECK(ran.result.message.ends_with(std::format("would unpack to {}.", util::format_size(100000))));
        CHECK_FALSE(fs::exists(target / "zeros"));
    }
}

namespace {

// rar5-stored.rar (sample.bin 7000 bytes, notes.txt 300) with both files' headers saying their size
// is unknown (FHFL_UNPUNKNOWN), and no quick open record for UnRAR to read the old headers from.
std::string rar5_unsized() {
    std::string rar5 = read_bytes(util::path_from_utf8(GRAB_SOURCE_DIR) / "tests" / "data" / "unpack" / "rar5-stored.rar");
    REQUIRE(rar5.size() == 7488);
    namespace d = rar4::detail;
    // The CRC32 of `covered` (a piece of rar5) written at `at`.
    const auto put_crc = [&](std::size_t at, std::string_view covered) {
        std::string crc;
        d::put32(crc, rar4::crc32(covered));
        rar5.replace(at, 4, crc);
    };
    // The locator's quick open offset to 0 (as test_unpack.cpp does), then the main header's CRC32.
    REQUIRE(rar5.substr(0x14, 4) == std::string("\xe9\xb9\x80\x00", 4));
    rar5.replace(0x14, 4, std::string("\x80\x80\x80\x00", 4));
    put_crc(8, std::string_view(rar5).substr(0x0C, 0x18 - 0x0C));
    // The file headers at 24 (38 bytes after its 1-byte HEAD_SIZE) and 7067 (37): FILE_FLAGS at 34
    // and 7077, 4 (a CRC32 follows) becoming 12.
    for (const auto& [block, size, flags] : {std::tuple{std::size_t{24}, std::size_t{38}, std::size_t{34}},
                                            std::tuple{std::size_t{7067}, std::size_t{37}, std::size_t{7077}}}) {
        REQUIRE(rar5[flags] == '\x04');
        rar5[flags] = '\x0c';
        put_crc(block, std::string_view(rar5).substr(block + 4, 1 + size));
    }
    return rar5;
}

} // namespace

TEST_CASE("unpack write: an entry with no size in its header is written under the bomb rule and the free-space reserve as it grows") {
    const Dir dir("unsized");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    const auto parts = put(dir.path / "src", {"unsized.rar"}, {rar5_unsized()});
    {
        // Read as it is: sizes unknown, and the files right.
        std::vector<unpack::Entry> entries;
        const auto r = unpack::read_set(parts, unpack::Sink{.entry = [&](const unpack::Entry& e) { entries.push_back(e); }, .data = {}, .progress = {}},
                                        unpack::Options{.pass = unpack::Pass::headers, .sfv_passed = false, .cancel = nullptr});
        REQUIRE(r.outcome == unpack::Outcome::clean);
        REQUIRE(entries.size() == 2);
        CHECK_FALSE(entries[0].size.has_value());
        CHECK_FALSE(entries[1].size.has_value());
    }
    check_done(unpack_with(request_of(parts, target)));
    CHECK(fs::file_size(target / "sample.bin") == 7000);
    CHECK(fs::file_size(target / "notes.txt") == 300);
    fs::remove(target / "sample.bin");
    fs::remove(target / "notes.txt");
    {
        // Past the bomb rule while it is written (the limits made small).
        With with = plain();
        with.limits.ratio = 0;
        with.limits.floor = 5000;
        const Ran ran = unpack_with(request_of(parts, target), with);
        check_nothing_written(ran, target, {});
        CHECK(ran.result.message.starts_with(std::format("Not unpacked: {} would unpack to ", util::format_size(7488))));
        CHECK(ran.result.entry == "sample.bin");
    }
    {
        // The drive filling while it is written: free space is looked at as it grows.
        With with = plain();
        with.limits.space_every = 1000;
        std::size_t asked = 0;
        unpack::Seams seams = unpack::real_seams();
        seams.limits = with.limits;
        seams.disk = space::Disk{.drive_of = [](const fs::path&) { return std::string("T:"); },
                                 .free_bytes = [&asked](const fs::path&) {
                                     // Room at the start (the headers declare nothing), then none.
                                     return std::optional<std::uint64_t>(asked++ == 0 ? std::uint64_t{1} << 30U : 1000);
                                 }};
        const auto r = unpack::run(request_of(parts, target), seams);
        CHECK(r.end == unpack::End::failed);
        CHECK(r.message == "Not enough space on T: to unpack: sample.bin has no size in its header, and it filled the drive.");
        CHECK(tree(target).empty());
    }
}

TEST_CASE("unpack write: at most 100 000 entries, counted in the headers pass") {
    const Dir dir("entries");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    {
        std::vector<Raw> raws;
        for (int i = 0; i < 4; ++i) raws.push_back(Raw{.name = std::format("f{}", i), .data = "x", .size = std::nullopt});
        const auto parts = put(dir.path / "src", {"four.zip"}, {raw_zip(raws)});
        With with = plain();
        with.limits.entries = 3;
        const Ran ran = unpack_with(request_of(parts, target), with);
        check_nothing_written(ran, target, {});
        CHECK(ran.result.message == "Not unpacked: it holds more than 3 entries.");
        with.limits.entries = 4;
        check_done(unpack_with(request_of(parts, target), with));
    }
    fs::remove_all(target);
    fs::create_directories(target);
    // 100 001 empty files in one stored RAR4 (a zip past 65 535 entries would need Zip64).
    std::vector<rar4::File> files;
    files.reserve(100001);
    for (int i = 0; i <= 100000; ++i) files.push_back(rar4::File{.name = std::to_string(i), .data = {}});
    const auto parts = rar4_set(dir.path / "src2", files, 0);
    const Ran ran = unpack_with(request_of(parts, target));
    check_nothing_written(ran, target, {});
    CHECK(ran.result.message == "Not unpacked: it holds more than 100000 entries.");
}

TEST_CASE("unpack write: free space: the headers' sizes and the 64 MiB reserve against the target's drive, through the disk seam") {
    const Dir dir("space");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    const auto parts = put(dir.path / "src", {"s.zip"}, {zip_of({file("a.bin", sample({.size = 10000, .seed = 4})), file("b.bin", sample({.size = 20000, .seed = 5}))})});
    const std::uint64_t need = 30000 + (std::uint64_t{64} << 20U);
    With with = plain();
    with.free = need - 1;
    const Ran short_by_one = unpack_with(request_of(parts, target), with);
    check_nothing_written(short_by_one, target, {});
    // Both read 64.0 MiB, so the bytes are given.
    CHECK(short_by_one.result.message == std::format("Not enough space on T: to unpack: needs {} bytes, {} bytes free.", need, need - 1));
    with.free = 1000;
    CHECK(unpack_with(request_of(parts, target), with).result.message ==
          std::format("Not enough space on T: to unpack: needs {}, 1000 B free.", util::format_size(need)));
    with.free = need;
    check_done(unpack_with(request_of(parts, target), with));
    // A file already there needs no room.
    fs::remove(target / "b.bin");
    with.free = 20000 + (std::uint64_t{64} << 20U);
    const Ran rest = unpack_with(request_of(parts, target), with);
    CHECK(rest.result.end == unpack::End::done);
    CHECK(rest.result.already == 1);
}

TEST_CASE("unpack write: all or nothing: a damaged file in the middle, or a cancel, leaves the target as it was, and a Replace waits for the last step") {
    const Dir dir("all-or-nothing");
    const fs::path target = dir.path / "t";
    const fs::path source = dir.path / "src";
    const std::vector<rar4::File> files{rar4::File{.name = "one.bin", .data = sample({.size = 150000, .seed = 11})},
                                        rar4::File{.name = "two.bin", .data = sample({.size = 90000, .seed = 12})},
                                        rar4::File{.name = "three.bin", .data = sample({.size = 60000, .seed = 13})}};
    auto parts = rar4_set(source, files, 100000);
    REQUIRE(parts.size() == 3);
    // Yours, different: the answer Replace.
    write_file(target / "two.bin", "yours");
    write_file(target / "mine.txt", "mine");
    const auto before = tree(target);
    auto request = request_of(parts, target);
    request.existing = existing::Choice::replace;
    {
        // A byte of two.bin's data changed, in the third part.
        std::string bytes = read_bytes(parts[2]);
        const auto at = bytes.find(files[1].data.substr(80000, 16));
        REQUIRE(at != std::string::npos);
        bytes[at] = static_cast<char>(bytes[at] ^ 0x55);
        write_file(parts[2], bytes);
        const Ran ran = unpack_with(request);
        check_nothing_written(ran, target, before);
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message == "Unpack failed: the archive is damaged (a checksum doesn't match), in two.bin.");
        CHECK(ran.all<unpack::Work>().size() == 1);
        CHECK_FALSE(fs::exists(target / "show.grabunpack"));
    }
    parts = rar4_set(source, files, 100000);
    {
        std::atomic<bool> cancel{false};
        With with = plain();
        with.cancel = &cancel;
        with.on_event = [&](const unpack::Event& e) {
            if (const auto* p = std::get_if<unpack::Progress>(&e); p != nullptr && p->stage == unpack::Stage::unpack) cancel = true;
        };
        const Ran ran = unpack_with(request, with);
        check_nothing_written(ran, target, before);
        CHECK(ran.result.end == unpack::End::cancelled);
        CHECK(ran.result.message == "The unpack was cancelled. Nothing was written.");
        CHECK_FALSE(fs::exists(target / "show.grabunpack"));
    }
    const Ran ran = unpack_with(request);
    check_done(ran);
    CHECK(read_bytes(target / "two.bin") == files[1].data);
    CHECK(read_bytes(target / "mine.txt") == "mine");
}

TEST_CASE("unpack write: clashes: the same size and time is already there; a different file is listed and ends the unpack; each answer") {
    const Dir dir("clashes");
    const fs::path target = dir.path / "t";
    const auto parts = put(dir.path / "src", {"c.zip"}, {zip_of({file("a.txt", "archive a"), file("b.txt", "archive b")})});
    const auto reset = [&] {
        fs::remove_all(target);
        write_file(target / "a.txt", "yours, a");
        write_file(target / "b.txt", "archive b");
        // b.txt: the archive's size and time, so it is the archive's own (3.7).
        fs::last_write_time(target / "b.txt", std::chrono::clock_cast<fs::file_time_type::clock>(
                                                    std::chrono::system_clock::time_point(std::chrono::seconds(test_time))));
    };
    reset();
    const auto before = tree(target);
    auto request = request_of(parts, target);
    {
        const Ran ran = unpack_with(request);
        check_nothing_written(ran, target, before);
        CHECK(ran.result.end == unpack::End::clash);
        CHECK(ran.result.message == "1 file from the archive is already there, and it differs.");
        const auto clashes = ran.all<unpack::Clashes>();
        REQUIRE(clashes.size() == 1);
        REQUIRE(clashes[0].files.size() == 1);
        CHECK(clashes[0].more == 0);
        const unpack::Clash& c = clashes[0].files[0];
        CHECK(c.entry == "a.txt");
        CHECK(c.path == target / "a.txt");
        CHECK(c.size == 9);
        CHECK(c.modified == test_time);
        CHECK(c.there_size == 8);
        CHECK_FALSE(c.folder);
        CHECK(ran.all<unpack::Work>().empty());
    }
    for (const auto answer : {existing::Choice::replace, existing::Choice::keep_both, existing::Choice::skip}) {
        CAPTURE(existing::name(answer));
        reset();
        request.existing = answer;
        FakeBin bin{.folder = dir.path / "bin", .answer = trash::Stayed::no, .asked = {}};
        request.fate = unpack::Fate::recycle;
        With with = plain();
        with.bin = &bin;
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.end == unpack::End::done);
        CHECK(ran.result.already == 1);
        // b.txt was already there: not written, so the archives stay whatever the answer.
        CHECK_FALSE(ran.result.good);
        CHECK(bin.asked.empty());
        CHECK(read_bytes(target / "b.txt") == "archive b");
        switch (answer) {
        case existing::Choice::replace:
            CHECK(read_bytes(target / "a.txt") == "archive a");
            CHECK(ran.result.files == 1);
            break;
        case existing::Choice::keep_both:
            CHECK(read_bytes(target / "a.txt") == "yours, a");
            CHECK(read_bytes(target / "a (2).txt") == "archive a");
            break;
        case existing::Choice::skip:
            CHECK(read_bytes(target / "a.txt") == "yours, a");
            CHECK(ran.result.skipped == 1);
            CHECK(ran.result.files == 0);
            break;
        case existing::Choice::ask: break;
        }
        CHECK(ran.result.message.ends_with("1 file was already there, so the archives were kept."));
    }
    // Every file already there: nothing to write, and the archives stay.
    fs::remove_all(target);
    fs::create_directories(target);
    check_done(unpack_with(request_of(parts, target)));
    const Ran again = unpack_with(request_of(parts, target));
    CHECK(again.result.end == unpack::End::done);
    CHECK(again.result.already == 2);
    CHECK(again.result.files == 0);
    CHECK_FALSE(again.result.good);
    // A folder where a file goes: Replace won't.
    fs::remove_all(target);
    fs::create_directories(target / "a.txt");
    request.existing = existing::Choice::replace;
    request.fate = unpack::Fate::keep;
    const Ran folder = unpack_with(request);
    CHECK(folder.result.end == unpack::End::failed);
    CHECK(folder.result.message ==
          std::format("Unpack failed: {} is a folder, so grab won't replace it with a file.", util::path_to_utf8(target / "a.txt")));
}

TEST_CASE("unpack write: a folder past 260 characters unpacks while long paths are on; each place is checked first") {
    const Dir dir("long");
    fs::path target = dir.path;
    for (int i = 0; i < 6; ++i) target /= std::string(50, static_cast<char>('a' + i));
    fs::create_directories(target);
    REQUIRE(target.native().size() > 300);
    const auto parts = put(target, {"long.zip"}, {zip_of({file(std::string(40, 'f') + "/x.txt", "deep")})});
    const Ran ran = unpack_with(request_of(parts, target));
    if (util::long_paths()) {
        check_done(ran);
        CHECK(read_bytes(target / std::string(40, 'f') / "x.txt") == "deep");
    } else {
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message.starts_with("Not unpacked: "));
        CHECK(ran.result.message.find("is too long for Windows here") != std::string::npos);
    }
}

TEST_CASE("unpack write: the end-marker decision: a RAR set without its end marker unpacks, but its archives always stay") {
    const Dir dir("end-marker");
    const fs::path target = dir.path / "t";
    const fs::path source = dir.path / "src";
    const std::vector<rar4::File> files{rar4::File{.name = "a.bin", .data = sample({.size = 5000, .seed = 21})}, rar4::File{.name = "b.txt", .data = sample({.size = 300, .seed = 22})}};
    const auto write_set = [&](bool cut, bool more) {
        fs::remove_all(source);
        auto bytes = rar4::write(files, 2000, rar4::Naming::old);
        REQUIRE(bytes.size() == 3);
        if (cut) bytes[2].resize(bytes[2].size() - 7); // no end block on the last part
        if (more) bytes[2] = bytes[2].substr(0, bytes[2].size() - 7) + rar4::detail::end_header(true);
        return put(source, rar4::part_names("show", 3, rar4::Naming::old), bytes);
    };
    FakeBin bin{.folder = dir.path / "bin", .answer = trash::Stayed::no, .asked = {}};
    With with = plain();
    with.bin = &bin;
    fs::create_directories(target);
    {
        const auto parts = write_set(true, false);
        auto request = request_of(parts, target);
        request.fate = unpack::Fate::recycle;
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.end == unpack::End::done);
        CHECK_FALSE(ran.result.good);
        CHECK(ran.result.message == "Unpacked, but show.r01 has no end marker, so grab can't tell the set is whole. The archives were kept.");
        CHECK(read_bytes(target / "a.bin") == files[0].data);
        CHECK(read_bytes(target / "b.txt") == files[1].data);
        CHECK(bin.asked.empty());
        CHECK(ran.result.files == 2);
        // With an .sfv that names every part and passes: a good unpack, and the archives go.
        fs::remove_all(target);
        fs::create_directories(target);
        write_file(source / "show.sfv", sfv_of(parts));
        request.sfv.push_back(unpack::Source{.path = source / "show.sfv", .own = true});
        const Ran proven = unpack_with(request, with);
        check_done(proven);
        CHECK(proven.result.message.ends_with("The 3 archives and the .sfv went to the Recycle Bin."));
        CHECK(bin.asked == std::vector<fs::path>{parts[0], parts[1], parts[2], source / "show.sfv"});
        CHECK(proven.all<unpack::Progress>().front().stage == unpack::Stage::sfv);
    }
    {
        // A last part that says another follows: a part is missing, whatever the decision.
        fs::remove_all(target);
        fs::create_directories(target);
        bin.asked.clear();
        const auto parts = write_set(false, true);
        const Ran ran = unpack_with(request_of(parts, target), with);
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message == "Unpack failed: a part is missing: show.r02.");
        CHECK(tree(target).empty());
    }
}

TEST_CASE("unpack write: the .sfv is checked first: a damaged part fails the set by name, before anything is written") {
    const Dir dir("sfv");
    const fs::path target = dir.path / "t";
    const fs::path source = dir.path / "src";
    const auto parts = rar4_set(source, {rar4::File{.name = "a.bin", .data = sample({.size = 5000, .seed = 31})}}, 2000);
    REQUIRE(parts.size() == 3);
    write_file(source / "show.sfv", sfv_of(parts));
    std::string bytes = read_bytes(parts[1]);
    bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 1);
    write_file(parts[1], bytes);
    auto request = request_of(parts, target);
    request.sfv.push_back(unpack::Source{.path = source / "show.sfv", .own = true});
    fs::create_directories(target);
    const Ran ran = unpack_with(request);
    check_nothing_written(ran, target, {});
    CHECK(ran.result.message == "Unpack failed: show.r00 doesn't match the release's .sfv.");
    CHECK(ran.result.damaged == std::vector<std::string>{"show.r00"});
    CHECK(ran.all<unpack::Headers>().empty());
    // A part the .sfv names that isn't there: missing, before any read.
    fs::remove(parts[2]);
    const Ran missing = unpack_with(request_of({parts[0], parts[1]}, target));
    CHECK(missing.result.end == unpack::End::failed);
    request.parts.pop_back();
    const Ran named = unpack_with(request);
    CHECK(named.result.message == "Unpack failed: show.r01 is missing.");
    CHECK(named.result.missing == std::vector<std::string>{"show.r01"});
}

TEST_CASE("unpack write: the archives' fate after a good unpack: keep, the Recycle Bin, delete; what keeps them; a file that won't go") {
    const Dir dir("fate");
    const fs::path source = dir.path / "src";
    const fs::path target = dir.path / "t";
    const std::vector<rar4::File> files{rar4::File{.name = "a.bin", .data = sample({.size = 5000, .seed = 41})}};
    std::vector<fs::path> parts;
    const auto fresh = [&](std::string_view sfv_extra = {}) {
        fs::remove_all(source);
        fs::remove_all(target);
        fs::create_directories(target);
        parts = rar4_set(source, files, 2000);
        write_file(source / "show.sfv", sfv_of(parts, sfv_extra));
        write_file(source / "show.nfo", "nfo");
        auto request = request_of(parts, target);
        request.sfv.push_back(unpack::Source{.path = source / "show.sfv", .own = true});
        return request;
    };
    FakeBin bin{.folder = dir.path / "bin", .answer = trash::Stayed::no, .asked = {}};
    With with = plain();
    with.bin = &bin;
    SUBCASE("keep") {
        auto request = fresh();
        check_done(unpack_with(request, with));
        CHECK(bin.asked.empty());
        for (const auto& p : parts) CHECK(fs::exists(p));
    }
    SUBCASE("the Recycle Bin: the parts and the .sfv go, the .nfo stays") {
        auto request = fresh();
        request.fate = unpack::Fate::recycle;
        const Ran ran = unpack_with(request, with);
        check_done(ran);
        CHECK(ran.result.removed == 4);
        CHECK(ran.result.kept == 0);
        CHECK(bin.asked.size() == 4);
        for (const auto& p : parts) CHECK_FALSE(fs::exists(p));
        CHECK_FALSE(fs::exists(source / "show.sfv"));
        CHECK(fs::exists(source / "show.nfo"));
        const auto archives = ran.all<unpack::Archive>();
        REQUIRE(archives.size() == 4);
        for (const auto& a : archives) CHECK(a.gone == unpack::Gone::recycled);
    }
    SUBCASE("delete for good") {
        auto request = fresh();
        request.fate = unpack::Fate::remove;
        const Ran ran = unpack_with(request, with);
        check_done(ran);
        CHECK(ran.result.message.ends_with("The 3 archives and the .sfv were deleted."));
        CHECK(bin.asked.empty());
        for (const auto& p : parts) CHECK_FALSE(fs::exists(p));
        CHECK(fs::exists(source / "show.nfo"));
        CHECK(ran.all<unpack::Archive>().size() == 4);
    }
    SUBCASE("a part grab didn't bring keeps every archive") {
        auto request = fresh();
        request.fate = unpack::Fate::remove;
        request.parts[1].own = false;
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.good);
        CHECK(ran.result.message.ends_with("The archives were kept: show.r00 wasn't downloaded by grab."));
        for (const auto& p : parts) CHECK(fs::exists(p));
        CHECK(fs::exists(source / "show.sfv"));
    }
    SUBCASE("an .sfv that names other files, or that grab didn't bring, stays") {
        auto request = fresh("show.nfo 01234567\r\n");
        request.fate = unpack::Fate::remove;
        check_done(unpack_with(request, with));
        for (const auto& p : parts) CHECK_FALSE(fs::exists(p));
        CHECK(fs::exists(source / "show.sfv"));
        request = fresh();
        request.fate = unpack::Fate::remove;
        request.sfv[0].own = false;
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.message.ends_with("The 3 archives were deleted."));
        CHECK(fs::exists(source / "show.sfv"));
    }
    SUBCASE("a part another program has open stays, and is reported") {
        auto request = fresh();
        request.fate = unpack::Fate::remove;
        const HANDLE held = CreateFileW(parts[1].c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(held != INVALID_HANDLE_VALUE);
        const Ran ran = unpack_with(request, with);
        CloseHandle(held);
        CHECK(ran.result.good);
        CHECK(ran.result.removed == 3);
        CHECK(ran.result.kept == 1);
        CHECK(fs::exists(parts[1]));
        CHECK_FALSE(fs::exists(parts[0]));
        CHECK(ran.result.message.find("3 of the 4 archive files were deleted; 1 stayed (show.r00: ") != std::string::npos);
        const auto archives = ran.all<unpack::Archive>();
        REQUIRE(archives.size() == 4);
        CHECK(archives[1].gone == unpack::Gone::kept);
        CHECK_FALSE(archives[1].why.empty());
    }
    SUBCASE("no Recycle Bin, or too big for it: kept, never deleted for good, and said why") {
        for (const auto answer : {trash::Stayed::no_bin, trash::Stayed::too_big}) {
            auto request = fresh();
            request.fate = unpack::Fate::recycle;
            bin.answer = answer;
            const Ran ran = unpack_with(request, with);
            CHECK(ran.result.good);
            CHECK(ran.result.removed == 0);
            CHECK(ran.result.kept == 4);
            const std::string drive = space::drive_of(source);
            CHECK(ran.result.message.ends_with(answer == trash::Stayed::no_bin
                                                   ? std::format("The archives were kept: {} has no Recycle Bin.", drive)
                                                   : std::format("The archives were kept: they don't fit in {}'s Recycle Bin.", drive)));
            for (const auto& p : parts) CHECK(fs::exists(p));
        }
    }
}

TEST_CASE("unpack write: the work folder: one that isn't grab's is never removed and refuses the unpack; a forged marker isn't grab's") {
    const Dir dir("work");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"w.zip"}, {zip_of({file("a.txt", "a")})});
    const fs::path work = unpack::work_folder(target, "w", {});
    CHECK(work == target / "w.grabunpack");
    write_file(work / "yours.txt", "yours");
    const Ran ran = unpack_with(request_of(parts, target));
    CHECK(ran.result.end == unpack::End::failed);
    CHECK(ran.result.message ==
          std::format("Not unpacked: {} is in the way, and it isn't grab's work folder.", util::path_to_utf8(work)));
    CHECK(read_bytes(work / "yours.txt") == "yours");
    CHECK_FALSE(unpack::is_work_folder(work));
    CHECK_FALSE(unpack::remove_work_folder(work).empty());
    CHECK(fs::exists(work / "yours.txt"));
    // A marker written as grab's but not sealed for this user by DPAPI: still not grab's.
    write_file(work / "grab-unpack.marker", "grab unpack work folder 1\n" + util::base64_encode("W.GRABUNPACK") + "\n");
    CHECK_FALSE(unpack::is_work_folder(work));
    CHECK(fs::exists(work / "yours.txt"));
    // A file of that name: in the way too.
    fs::remove_all(work);
    write_file(work, "a file");
    CHECK(unpack_with(request_of(parts, target)).result.end == unpack::End::failed);
    CHECK(read_bytes(work) == "a file");
    fs::remove(work);
    check_done(unpack_with(request_of(parts, target)));
    // The archive holding an entry named like the work folder.
    const auto clash = put(dir.path / "u", {"w.zip"}, {zip_of({file("w.grabunpack", "x"), file("b.txt", "b")})});
    const Ran named = unpack_with(request_of(clash, dir.path / "u"));
    CHECK(named.result.message == "Not unpacked: the archive holds w.grabunpack, the name of grab's own work folder.");
}

TEST_CASE("unpack write: the request: parts in one folder, a target that is there, and the parts of one set in its order") {
    const Dir dir("request");
    const fs::path target = dir.path / "t";
    const auto parts = rar4_set(dir.path / "src", {rar4::File{.name = "a.bin", .data = sample({.size = 5000, .seed = 51})}}, 2000);
    REQUIRE(parts.size() == 3);
    const auto message = [&](const unpack::Request& r) { return unpack_with(r).result.message; };
    CHECK(message(request_of(parts, dir.path / "nowhere")) ==
          std::format("Unpack failed: the folder to unpack into isn't there: {}.", util::path_to_utf8(dir.path / "nowhere")));
    fs::create_directories(target);
    CHECK(message(request_of({}, target)) == "Unpack failed: the request names no parts.");
    CHECK(message(request_of({parts[1], parts[0], parts[2]}, target)) == "Unpack failed: the parts given aren't one archive set in its order.");
    write_file(dir.path / "src" / "notes.txt", "x");
    CHECK(message(request_of({dir.path / "src" / "notes.txt"}, target)) ==
          "Unpack failed: notes.txt isn't a part of an archive set grab unpacks.");
    CHECK(message(request_of({parts[0], parts[2], parts[1]}, target)) == "Unpack failed: the parts given aren't one archive set in its order.");
    // A part left out of the request while it is in the folder: not the set the folder holds.
    CHECK(message(request_of({parts[0], parts[2]}, target)) == "Unpack failed: the parts given aren't one archive set in its order.");
    CHECK(message(request_of({parts[0], parts[1]}, target)) == "Unpack failed: the parts given aren't one archive set in its order.");
    write_file(dir.path / "other" / "show.r01", read_bytes(parts[2]));
    CHECK(message(request_of({parts[0], parts[1], dir.path / "other" / "show.r01"}, target)) ==
          "Unpack failed: the set's parts and its .sfv must be full paths in one folder.");
    write_file(dir.path / "src" / "x.z01", "z");
    write_file(dir.path / "src" / "x.zip", "z");
    const auto split = unpack_with(request_of({dir.path / "src" / "x.zip", dir.path / "src" / "x.z01"}, target));
    CHECK(split.result.end == unpack::End::cannot);
    CHECK(split.result.message == "Can't unpack: split zip archives (.z01) aren't supported. Unpack it with 7-Zip or WinRAR.");
    // Only the .zip named, its .z01 beside it: the folder's files say it is a split zip.
    const auto whole = put(dir.path / "split", {"split.zip"}, {zip_of({file("a.txt", "a")})});
    write_file(dir.path / "split" / "split.z01", "z");
    auto alone = request_of(whole, target);
    alone.fate = unpack::Fate::remove;
    const auto lone = unpack_with(alone);
    CHECK(lone.result.end == unpack::End::cannot);
    CHECK(lone.result.message == "Can't unpack: split zip archives (.z01) aren't supported. Unpack it with 7-Zip or WinRAR.");
    CHECK(fs::exists(whole[0]));
    CHECK(tree(target).empty());
}

TEST_CASE("unpack write: a zip whose names aren't UTF-8 (no UTF-8 flag) reads them in the OEM code page, as 7-Zip does") {
    // 0x81 is "ü" in CP437 (and CP850): an old zip's "München.txt" comes out so, never "Mnchen.txt"
    // (the C1 control libarchive's "C" locale made of it). Another PC's OEM code page reads it as 7-Zip
    // does there.
    const Dir dir("cp437");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"old.zip"}, {raw_zip({Raw{.name = "M\x81nchen.txt", .data = "old", .size = std::nullopt}})});
    const Ran ran = unpack_with(request_of(parts, target));
    check_done(ran);
    const auto placed = ran.all<unpack::Placed>();
    REQUIRE(placed.size() == 1);
    CHECK(placed[0].path.parent_path() == target);
    const std::string raw = "M\x81nchen.txt";
    std::wstring oem(raw.size() * 2, L'\0');
    oem.resize(static_cast<std::size_t>(
        MultiByteToWideChar(CP_OEMCP, 0, raw.data(), static_cast<int>(raw.size()), oem.data(), static_cast<int>(oem.size()))));
    CHECK(placed[0].path.filename().wstring() == oem);
    if (const UINT cp = GetOEMCP(); cp == 437 || cp == 850) CHECK(util::path_to_utf8(placed[0].path.filename()) == "München.txt");
    CHECK(read_bytes(placed[0].path) == "old");
}

TEST_CASE("unpack write: a zip name with the UTF-8 flag stays UTF-8 whatever the OEM code page") {
    const Dir dir("utf8-flag");
    const fs::path target = dir.path / "t";
    std::string zip = raw_zip({Raw{.name = "Grüße.txt", .data = "new", .size = std::nullopt}});
    // General purpose bit 11 (0x0800, little-endian) in the local header and in the directory's entry.
    zip[6] = '\x00';
    zip[7] = '\x08';
    const auto central = zip.find("PK\x01\x02");
    REQUIRE(central != std::string::npos);
    zip[central + 8] = '\x00';
    zip[central + 9] = '\x08';
    const auto parts = put(target, {"new.zip"}, {zip});
    const Ran ran = unpack_with(request_of(parts, target));
    check_done(ran);
    const auto placed = ran.all<unpack::Placed>();
    REQUIRE(placed.size() == 1);
    CHECK(util::path_to_utf8(placed[0].path.filename()) == "Grüße.txt");
}

TEST_CASE("unpack write: an entry landing on the set's own archive is never Replaced") {
    const Dir dir("own-archive");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"self.zip"}, {zip_of({file("self.zip", "not the archive"), file("x.txt", "x")})});
    auto request = request_of(parts, target);
    request.existing = existing::Choice::replace;
    const Ran ran = unpack_with(request);
    CHECK(ran.result.end == unpack::End::failed);
    CHECK(ran.result.message ==
          std::format("Unpack failed: {} is one of the set's own archives, so grab won't replace it.", util::path_to_utf8(parts[0])));
    CHECK(fs::file_size(parts[0]) > 20);
}

namespace {

// A stored RAR4 file whose header declares `size` (with HIGH_UNP_SIZE for the top 32 bits, as
// LHD_LARGE allows) whatever its data.
struct Declared {
    std::string name;
    std::string data;
    std::uint64_t size = 0;
};

std::string rar4_declaring(const std::vector<Declared>& files) {
    namespace d = rar4::detail;
    std::string out = std::string(d::marker) + d::main_header(false, true, rar4::Naming::old);
    for (const auto& f : files) {
        std::string body;
        d::put32(body, static_cast<std::uint32_t>(f.data.size())); // PACK_SIZE
        d::put32(body, static_cast<std::uint32_t>(f.size & 0xFFFFFFFFU)); // UNP_SIZE
        body += '\x02'; // HOST_OS: Windows
        d::put32(body, rar4::crc32(f.data));
        d::put32(body, d::dos_time);
        body += '\x14'; // UNP_VER: 2.0
        body += '\x30'; // METHOD: stored
        d::put16(body, static_cast<std::uint32_t>(f.name.size()));
        d::put32(body, 0x20); // ATTR: archive
        d::put32(body, 0); // HIGH_PACK_SIZE
        d::put32(body, static_cast<std::uint32_t>(f.size >> 32U)); // HIGH_UNP_SIZE
        body += f.name;
        out += d::block(d::Block::file, 0x8000U | 0x0100U, body) + f.data;
    }
    return out + d::end_header(false);
}

// The local time rar4_writer's DOS time stands for (2026-01-02 00:04:06 on this PC's clock), in
// seconds since 1970: RAR4 keeps local times.
std::int64_t rar4_local_time() {
    std::tm t{.tm_sec = 6, .tm_min = 4, .tm_hour = 0, .tm_mday = 2, .tm_mon = 0, .tm_year = 126, .tm_wday = 0, .tm_yday = 0, .tm_isdst = -1};
    return static_cast<std::int64_t>(std::mktime(&t));
}

fs::path fixture(std::string_view name) {
    return util::path_from_utf8(GRAB_SOURCE_DIR) / "tests" / "data" / "unpack" / util::path_from_utf8(name);
}

} // namespace

TEST_CASE("unpack write: declared sizes that add up past 2^64 are a bomb and too big for any drive, never a total wrapped round to nothing") {
    const Dir dir("wrap");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    // 2^63 - 1 twice, and 2: 2^64, which wraps round to 0.
    constexpr std::uint64_t half = (std::uint64_t{1} << 63U) - 1;
    const auto parts = put(dir.path / "src", {"wrap.rar"},
                           {rar4_declaring({Declared{.name = "a.bin", .data = "tiny", .size = half}, Declared{.name = "b.bin", .data = "tiny", .size = half},
                                            Declared{.name = "c.bin", .data = "ab", .size = 2}})});
    With with = plain();
    with.free = std::uint64_t{1} << 40U;
    const Ran ran = unpack_with(request_of(parts, target), with);
    check_nothing_written(ran, target, {});
    CHECK(ran.result.message == std::format("Not unpacked: {} would unpack to {}.", util::format_size(fs::file_size(parts[0])),
                                            util::format_size(std::numeric_limits<std::uint64_t>::max())));
    CHECK(ran.all<unpack::Headers>().empty());
    // With no ratio to stop it (as a test may set the limits), the free-space check sees the whole.
    with.limits.ratio = std::numeric_limits<std::uint64_t>::max();
    const Ran room = unpack_with(request_of(parts, target), with);
    check_nothing_written(room, target, {});
    CHECK(room.result.message == std::format("Not enough space on T: to unpack: needs {}, 1.0 TiB free.",
                                             util::format_size(std::numeric_limits<std::uint64_t>::max())));
}

TEST_CASE("unpack write: a target that is itself a junction is the user's choice: the files go where it points; one to nowhere is refused") {
    const Dir dir("target-link");
    const fs::path real = dir.path / "real";
    fs::create_directories(real);
    const fs::path link = dir.path / "Downloads";
    junction(link, real);
    const auto parts = put(dir.path / "src", {"t.zip"}, {zip_of({file("a.txt", "a"), file("Sub/b.txt", "b")})});
    check_done(unpack_with(request_of(parts, link)));
    CHECK(read_bytes(real / "a.txt") == "a");
    CHECK(read_bytes(real / "Sub" / "b.txt") == "b");
    CHECK_FALSE(fs::exists(real / "t.grabunpack"));
    fs::remove(link);
    // A junction whose folder is gone.
    const fs::path gone = dir.path / "gone";
    fs::create_directories(gone);
    junction(link, gone);
    fs::remove(gone);
    const Ran ran = unpack_with(request_of(parts, link));
    CHECK(ran.result.end == unpack::End::failed);
    CHECK(ran.result.message ==
          std::format("Unpack failed: the folder to unpack into is a link to a place that isn't there: {}.", util::path_to_utf8(link)));
    fs::remove(link);
}

TEST_CASE("unpack write: a file entry with no name refuses the archive, so an unpack never drops a file and calls itself whole") {
    const Dir dir("no-name");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    for (const std::string name : {".", "./."}) {
        CAPTURE(name);
        const auto parts = put(dir.path / "src", {"n.zip"}, {raw_zip({Raw{.name = "good.txt", .data = "good", .size = std::nullopt},
                                                                       Raw{.name = name, .data = "lost", .size = std::nullopt}})});
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, {});
        CHECK(ran.result.message == "Not unpacked: the archive holds a file with no name.");
    }
}

TEST_CASE("unpack write: names longer than Windows allows (255 characters) refuse the archive before anything is written") {
    const Dir dir("long-names");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    const std::string long_name = std::string(256, 'n');
    const std::string longest = std::string(251, 'm') + ".txt"; // 255: allowed, but not with " (2)"
    for (const auto& raws : {std::vector<Raw>{Raw{.name = long_name, .data = "x", .size = std::nullopt}},
                             std::vector<Raw>{Raw{.name = long_name + "/a.txt", .data = "x", .size = std::nullopt}},
                             std::vector<Raw>{Raw{.name = longest, .data = "1", .size = std::nullopt}, Raw{.name = longest, .data = "2", .size = std::nullopt}}}) {
        CAPTURE(raws.front().name.size());
        const auto parts = put(dir.path / "src", {"l.zip"}, {raw_zip(raws)});
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, {});
        CHECK(ran.result.message.starts_with("Not unpacked: "));
        CHECK(ran.result.message.ends_with(" has a name longer than Windows allows (255 characters)."));
        CHECK(ran.all<unpack::Work>().empty());
    }
}

TEST_CASE("unpack write: a path too long while long paths are off is refused before anything is written, whatever this PC's setting") {
    const Dir dir("too-long");
    fs::path target = dir.path;
    for (int i = 0; i < 5; ++i) target /= std::string(45, static_cast<char>('a' + i));
    fs::create_directories(target);
    const auto parts = put(dir.path / "src", {"long.zip"}, {zip_of({file(std::string(30, 'f') + "/x.txt", "deep")})});
    With with = plain();
    with.long_paths = false;
    const Ran ran = unpack_with(request_of(parts, target), with);
    check_nothing_written(ran, target, {});
    CHECK(ran.result.message.starts_with("Not unpacked: "));
    CHECK(ran.result.message.find("is too long for Windows here") != std::string::npos);
    CHECK(ran.all<unpack::Work>().empty());
}

TEST_CASE("unpack write: a failure in the move takes every file back: those placed, the old ones replaced, the folders made") {
    const Dir dir("move-back");
    const fs::path target = dir.path / "t";
    const fs::path elsewhere = dir.path / "elsewhere";
    fs::create_directories(elsewhere);
    const auto parts = put(dir.path / "src", {"m.zip"}, {zip_of({file("a.txt", "new a"), file("Sub/b.txt", "new b"), file("c.txt", "new c")})});
    const fs::path work = target / "m.grabunpack";
    auto request = request_of(parts, target);
    request.existing = existing::Choice::replace;
    const auto fresh = [&](bool c_too) {
        fs::remove_all(target);
        write_file(target / "a.txt", "yours, a");
        if (c_too) write_file(target / "c.txt", "yours, c");
        write_file(target / "mine.txt", "mine");
        return tree(target);
    };
    SUBCASE("a file appears at a later file's place") {
        auto before = fresh(false);
        With with = plain();
        with.on_event = [&](const unpack::Event& e) {
            if (std::holds_alternative<unpack::Work>(e)) write_file(target / "c.txt", "someone else's");
        };
        const Ran ran = unpack_with(request, with);
        before["c.txt"] = "someone else's";
        check_nothing_written(ran, target, before);
        CHECK(ran.result.message == std::format("Unpack failed: {} couldn't be moved into place: {}. Nothing was changed.",
                                                util::path_to_utf8(target / "c.txt"), "Cannot create a file when that file already exists"));
        CHECK_FALSE(fs::exists(work));
    }
    SUBCASE("an old file to be replaced is held by another program") {
        const auto before = fresh(true);
        const HANDLE held = CreateFileW((target / "c.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(held != INVALID_HANDLE_VALUE);
        const Ran ran = unpack_with(request);
        CloseHandle(held);
        check_nothing_written(ran, target, before);
        CHECK(ran.result.message.starts_with(std::format("Unpack failed: {} couldn't be replaced: ", util::path_to_utf8(target / "c.txt"))));
        CHECK(ran.result.message.ends_with(" another process. Nothing was changed."));
        CHECK(ran.result.message.find("..") == std::string::npos);
        CHECK_FALSE(fs::exists(work));
    }
    SUBCASE("a junction appears on a file's way") {
        const auto before = fresh(false);
        With with = plain();
        with.on_event = [&](const unpack::Event& e) {
            if (std::holds_alternative<unpack::Work>(e)) junction(target / "Sub", elsewhere);
        };
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.message ==
              std::format("Unpack failed: {} is a link to another place. Nothing was changed.", util::path_to_utf8(target / "Sub")));
        CHECK(tree(elsewhere).empty());
        fs::remove(target / "Sub");
        CHECK(tree(target) == before);
        CHECK_FALSE(fs::exists(work));
    }
    SUBCASE("a file to be replaced became a folder") {
        fresh(false);
        With with = plain();
        with.on_event = [&](const unpack::Event& e) {
            if (!std::holds_alternative<unpack::Work>(e)) return;
            fs::remove(target / "a.txt");
            write_file(target / "a.txt" / "inside.txt", "a folder now");
        };
        const Ran ran = unpack_with(request, with);
        CHECK(ran.result.message == std::format("Unpack failed: {} is a folder now, so grab won't replace it with a file. Nothing was changed.",
                                                util::path_to_utf8(target / "a.txt")));
        CHECK(read_bytes(target / "a.txt" / "inside.txt") == "a folder now");
        CHECK_FALSE(fs::exists(target / "Sub"));
        CHECK_FALSE(fs::exists(work));
    }
    SUBCASE("a new file that can't be taken back stays, the old one stays in the work folder, and the words say where") {
        fresh(false);
        HANDLE held = INVALID_HANDLE_VALUE;
        With with = plain();
        with.limits.progress_every = std::chrono::milliseconds(0);
        with.on_event = [&](const unpack::Event& e) {
            const auto* p = std::get_if<unpack::Progress>(&e);
            if (p == nullptr || p->stage != unpack::Stage::move || p->done != 1) return;
            // a.txt is in place: another program opens it, and a file takes c.txt's place.
            held = CreateFileW((target / "a.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
            write_file(target / "c.txt", "someone else's");
        };
        const Ran ran = unpack_with(request, with);
        REQUIRE(held != INVALID_HANDLE_VALUE);
        CloseHandle(held);
        CAPTURE(ran.result.message);
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(ran.result.message.find("Not everything could be put back: the new " + util::path_to_utf8(target / "a.txt") + " stays in place") !=
              std::string::npos);
        CHECK(ran.result.message.find("your old one is at " + util::path_to_utf8(work / "replaced" / "0")) != std::string::npos);
        CHECK(read_bytes(target / "a.txt") == "new a");
        CHECK_FALSE(fs::exists(target / "Sub")); // b.txt went back, and the folder made for it
        REQUIRE(unpack::is_work_folder(work));
        CHECK(read_bytes(work / "replaced" / "0") == "yours, a");
        // Its place holds another file: the work folder stays, for the parent and the next unpack.
        const std::string kept = unpack::remove_work_folder(work);
        CHECK(kept == std::format("your old {} is at {}, because another file is in its place now", util::path_to_utf8(target / "a.txt"),
                                  util::path_to_utf8(work / "replaced" / "0")));
        CHECK(fs::exists(work / "replaced" / "0"));
        const Ran refused = unpack_with(request);
        CHECK(refused.result.message.starts_with("Not unpacked: grab's work folder from an earlier unpack holds a file of yours: your old "));
        CHECK(read_bytes(work / "replaced" / "0") == "yours, a");
        // Once its place is free, the next unpack puts it back before anything else.
        fs::remove(target / "a.txt");
        fs::remove(target / "c.txt");
        request.existing = existing::Choice::ask;
        const Ran asked = unpack_with(request);
        CHECK(asked.result.end == unpack::End::clash);
        CHECK(read_bytes(target / "a.txt") == "yours, a");
        CHECK_FALSE(fs::exists(work));
    }
}

TEST_CASE("unpack write: Replace over a junction at a file's place replaces the junction itself; where it points is untouched") {
    const Dir dir("replace-link");
    const fs::path target = dir.path / "t";
    const fs::path elsewhere = dir.path / "elsewhere";
    write_file(elsewhere / "keep.txt", "keep");
    fs::create_directories(target);
    junction(target / "a.txt", elsewhere);
    const auto parts = put(dir.path / "src", {"r.zip"}, {zip_of({file("a.txt", "new a")})});
    auto request = request_of(parts, target);
    request.existing = existing::Choice::replace;
    check_done(unpack_with(request));
    CHECK(fs::is_regular_file(fs::symlink_status(target / "a.txt")));
    CHECK(read_bytes(target / "a.txt") == "new a");
    CHECK(tree(elsewhere) == std::map<std::string, std::string>{{"keep.txt", "keep"}});
    CHECK_FALSE(fs::exists(target / "r.grabunpack"));
}

TEST_CASE("unpack write: more than 100 clashes: the first 100 are listed and the rest counted") {
    const Dir dir("many-clashes");
    const fs::path target = dir.path / "t";
    std::vector<Item> items;
    for (int i = 0; i < 150; ++i) {
        items.push_back(file(std::format("f{:03}.txt", i), "archive"));
        write_file(target / std::format("f{:03}.txt", i), "yours");
    }
    const auto parts = put(dir.path / "src", {"c.zip"}, {zip_of(items)});
    const Ran ran = unpack_with(request_of(parts, target));
    CHECK(ran.result.end == unpack::End::clash);
    CHECK(ran.result.message == "150 files from the archive are already there, and they differ.");
    const auto clashes = ran.all<unpack::Clashes>();
    REQUIRE(clashes.size() == 1);
    CHECK(clashes[0].files.size() == 100);
    CHECK(clashes[0].more == 50);
    CHECK(clashes[0].files.front().entry == "f000.txt");
}

TEST_CASE("unpack write: an archive of links only has nothing inside; two whole archives named as one set fail and keep both") {
    const Dir dir("odd-sets");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    {
        const auto parts = put(dir.path / "src", {"l.zip"}, {zip_of({Item{.name = "a", .data = {}, .link = "b", .folder = false},
                                                                      Item{.name = "b", .data = {}, .link = "a", .folder = false}})});
        const Ran ran = unpack_with(request_of(parts, target));
        check_nothing_written(ran, target, {});
        CHECK(ran.result.message == "Unpack failed: nothing inside.");
    }
    {
        // show.rar and show.r00, each a whole archive of its own (no volume flags).
        const fs::path source = dir.path / "src2";
        const auto first = rar4::write(std::vector<rar4::File>{rar4::File{.name = "a.bin", .data = "first"}}, 0);
        const auto second = rar4::write(std::vector<rar4::File>{rar4::File{.name = "b.bin", .data = "second"}}, 0);
        const auto parts = put(source, {"show.rar", "show.r00"}, {first[0], second[0]});
        auto request = request_of(parts, target);
        request.fate = unpack::Fate::remove;
        const Ran ran = unpack_with(request);
        CAPTURE(ran.result.message);
        CHECK(ran.result.end == unpack::End::failed);
        CHECK(fs::exists(parts[0]));
        CHECK(fs::exists(parts[1]));
        CHECK(ran.all<unpack::Archive>().empty());
        CHECK(tree(target).empty());
    }
}

TEST_CASE("unpack write: a cancel while the .sfv is checked ends the unpack before anything is written") {
    const Dir dir("sfv-cancel");
    const fs::path target = dir.path / "t";
    const fs::path source = dir.path / "src";
    fs::create_directories(target);
    const auto parts = rar4_set(source, {rar4::File{.name = "a.bin", .data = sample({.size = 50000, .seed = 61})}}, 20000);
    write_file(source / "show.sfv", sfv_of(parts));
    auto request = request_of(parts, target);
    request.sfv.push_back(unpack::Source{.path = source / "show.sfv", .own = true});
    std::atomic<bool> cancel{false};
    With with = plain();
    with.cancel = &cancel;
    with.on_event = [&](const unpack::Event& e) {
        if (const auto* p = std::get_if<unpack::Progress>(&e); p != nullptr && p->stage == unpack::Stage::sfv) cancel = true;
    };
    const Ran ran = unpack_with(request, with);
    check_nothing_written(ran, target, {});
    CHECK(ran.result.end == unpack::End::cancelled);
    CHECK(ran.result.message == "The unpack was cancelled. Nothing was written.");
    CHECK(ran.all<unpack::Headers>().empty());
    CHECK(ran.all<unpack::Work>().empty());
}

TEST_CASE("unpack write: RAR times: RAR4's local DOS time and RAR5's UTC time reach the files, and a second unpack finds every file already there") {
    const Dir dir("rar-times");
    const fs::path target = dir.path / "t";
    const fs::path source = dir.path / "src";
    fs::create_directories(target);
    const std::vector<rar4::File> files{rar4::File{.name = "a.bin", .data = sample({.size = 5000, .seed = 71})},
                                        rar4::File{.name = "Sub\\b.txt", .data = sample({.size = 300, .seed = 72})}};
    const auto parts = rar4_set(source, files, 2000);
    check_done(unpack_with(request_of(parts, target)));
    CHECK(modified_of(target / "a.bin") == rar4_local_time());
    CHECK(modified_of(target / "Sub" / "b.txt") == rar4_local_time());
    // Again into the same place: every file the same size and time, so nothing is written, and the
    // archives stay though delete was chosen.
    FakeBin bin{.folder = dir.path / "bin", .answer = trash::Stayed::no, .asked = {}};
    With with = plain();
    with.bin = &bin;
    auto request = request_of(parts, target);
    request.fate = unpack::Fate::remove;
    const Ran again = unpack_with(request, with);
    CHECK(again.result.end == unpack::End::done);
    CHECK(again.result.already == 2);
    CHECK(again.result.files == 0);
    CHECK_FALSE(again.result.good);
    for (const auto& p : parts) CHECK(fs::exists(p));
    // RAR5 keeps UTC: rar5-stored.rar's files were made at test_time.
    const fs::path rar5 = dir.path / "src5" / "rar5-stored.rar";
    fs::create_directories(rar5.parent_path());
    fs::copy_file(fixture("rar5-stored.rar"), rar5);
    const fs::path target5 = dir.path / "t5";
    fs::create_directories(target5);
    check_done(unpack_with(request_of({rar5}, target5)));
    CHECK(modified_of(target5 / "sample.bin") == test_time);
    CHECK(modified_of(target5 / "notes.txt") == test_time);
}

TEST_CASE("unpack write: a RAR5 junction (a folder link) is skipped and counted as a link, never made as a folder") {
    const Dir dir("rar5-junction");
    const fs::path target = dir.path / "t";
    fs::create_directories(target);
    const fs::path archive = dir.path / "src" / "rar5-junction.rar";
    fs::create_directories(archive.parent_path());
    fs::copy_file(fixture("rar5-junction.rar"), archive);
    const Ran ran = unpack_with(request_of({archive}, target));
    CHECK(ran.result.end == unpack::End::done);
    CHECK_FALSE(ran.result.good);
    CHECK(ran.result.links == 1);
    CHECK(read_bytes(target / "a.txt") == "a file beside a junction");
    CHECK_FALSE(fs::exists(fs::symlink_status(target / "j")));
    CHECK(ran.result.message.ends_with("1 link was skipped, so the archives were kept."));
}

TEST_CASE("unpack write: while many small files are written after the read is through, progress keeps coming; the move says its files") {
    const Dir dir("keep-alive");
    const fs::path target = dir.path / "t";
    std::vector<Item> items;
    for (int i = 0; i < 300; ++i) items.push_back(file(std::format("f{:03}.txt", i), "x"));
    const auto parts = put(dir.path / "src", {"small.zip"}, {zip_of(items)});
    fs::create_directories(target);
    With with = plain();
    with.limits.progress_every = std::chrono::milliseconds(0); // every chance to speak is taken
    const Ran ran = unpack_with(request_of(parts, target), with);
    check_done(ran);
    std::size_t unpacking = 0;
    std::vector<unpack::Progress> moving;
    for (const auto& p : ran.all<unpack::Progress>()) {
        if (p.stage == unpack::Stage::unpack) ++unpacking;
        if (p.stage == unpack::Stage::move) moving.push_back(p);
    }
    CHECK(unpacking >= 300); // one at least per file, though the read took every byte at once
    REQUIRE(moving.size() == 300);
    CHECK(moving.back().done == 300);
    CHECK(moving.back().total == 300);
    // At the default pace, the same values are said again only after a while: not once per file.
    const fs::path target2 = dir.path / "t2";
    fs::create_directories(target2);
    const Ran paced = unpack_with(request_of(parts, target2));
    check_done(paced);
    CHECK(paced.all<unpack::Progress>().size() < 50);
}

TEST_CASE("unpack write: a lone archive deleted after a good unpack is 'The archive was deleted.'") {
    const Dir dir("one-archive");
    const fs::path target = dir.path / "t";
    const auto parts = put(target, {"one.zip"}, {zip_of({file("a.txt", "a")})});
    auto request = request_of(parts, target);
    request.fate = unpack::Fate::remove;
    const Ran ran = unpack_with(request);
    check_done(ran);
    CHECK(ran.result.message.ends_with(" The archive was deleted."));
    CHECK_FALSE(fs::exists(parts[0]));
}

TEST_CASE("unpack write: the Recycle Bin's rule before the Shell is asked: no bin, its size or setting unknown, delete at once, too big") {
    using trash::detail::Bin;
    // Why the files stay; "went" when the rule lets them go to the Shell.
    const auto room = [](const Bin& bin, std::uint64_t bytes) {
        const auto stays = trash::detail::bin_room(bin, bytes, "E:");
        return stays ? trash::stayed_words(stays.value_or(trash::Gone{.stayed = trash::Stayed::no, .why = {}, .bin = {}}), "E:") : std::string("went");
    };
    const Bin fine{.has_bin = true, .volume_known = true, .max_capacity_mb = 100, .nuke_on_delete = 0};
    CHECK(room(fine, 0) == "went");
    CHECK(room(fine, std::uint64_t{100} << 20U) == "went");
    CHECK(room(fine, (std::uint64_t{100} << 20U) + 1) == "it doesn't fit in E:'s Recycle Bin");
    // Not set at all: the bin keeps files as it always did.
    CHECK(room(Bin{.has_bin = true, .volume_known = true, .max_capacity_mb = 100, .nuke_on_delete = std::nullopt}, 1) == "went");
    CHECK(room(Bin{.has_bin = false, .volume_known = true, .max_capacity_mb = 100, .nuke_on_delete = 0}, 1) == "E: has no Recycle Bin");
    CHECK(room(Bin{.has_bin = true, .volume_known = false, .max_capacity_mb = 100, .nuke_on_delete = 0}, 1) == "grab can't tell which drive E: is");
    CHECK(room(Bin{.has_bin = true, .volume_known = true, .max_capacity_mb = std::nullopt, .nuke_on_delete = 0}, 1) ==
          "grab can't tell how much E:'s Recycle Bin holds");
    CHECK(room(Bin{.has_bin = true, .volume_known = true, .max_capacity_mb = 100, .nuke_on_delete = 1}, 1) ==
          "E:'s Recycle Bin is set to delete files at once");
    // A limit of 0 takes nothing.
    CHECK(room(Bin{.has_bin = true, .volume_known = true, .max_capacity_mb = 0, .nuke_on_delete = 0}, 1) == "it doesn't fit in E:'s Recycle Bin");
}

// --- the real Recycle Bin, only with GRAB_TEST_RECYCLE=1 ---

namespace {

// A free drive letter from Y: down, as "Q:": one no drive has, and no remembered network connection
// either (HKCU\Network\<letter>, read only), since a network drive that is away isn't in
// GetLogicalDrives. Never Z:.
std::wstring free_letter() {
    const DWORD used = GetLogicalDrives();
    for (int i = 24; i >= 3; --i) {
        if ((used & (1U << static_cast<unsigned>(i))) != 0) continue;
        const std::wstring key = std::wstring(L"Network\\") + static_cast<wchar_t>(L'A' + i);
        HKEY remembered = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &remembered) == ERROR_SUCCESS) {
            RegCloseKey(remembered);
            continue;
        }
        return std::wstring{static_cast<wchar_t>(L'A' + i), L':'};
    }
    return {};
}

// A substituted drive (as subst.exe makes) over a folder, removed when it goes.
struct Subst {
    std::wstring letter;
    fs::path folder;
    Subst(std::wstring l, fs::path f) : letter(std::move(l)), folder(std::move(f)) {
        REQUIRE(DefineDosDeviceW(0, letter.c_str(), folder.c_str()));
    }
    ~Subst() { DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, letter.c_str(), folder.c_str()); }
    Subst(const Subst&) = delete;
    Subst& operator=(const Subst&) = delete;
    Subst(Subst&&) = delete;
    Subst& operator=(Subst&&) = delete;
};

// The original path a Recycle Bin item's $I file holds (its version 2 layout: 8 bytes version, 8
// size, 8 time, 4 the path's length in characters, then the path in UTF-16).
std::optional<fs::path> original_of(const fs::path& info) {
    const std::string bytes = read_bytes(info);
    if (bytes.size() < 28) return std::nullopt;
    std::uint32_t chars = 0;
    for (int i = 3; i >= 0; --i) chars = (chars << 8U) | static_cast<unsigned char>(bytes[24 + static_cast<std::size_t>(i)]);
    if (bytes.size() < 28 + std::size_t{chars} * 2) return std::nullopt;
    std::wstring path(chars, L'\0');
    for (std::uint32_t i = 0; i < chars; ++i) {
        path[i] = static_cast<wchar_t>(static_cast<unsigned char>(bytes[28 + 2 * i]) | (static_cast<unsigned char>(bytes[29 + 2 * i]) << 8U));
    }
    while (!path.empty() && path.back() == L'\0') path.pop_back();
    return fs::path(path);
}

// Takes one item of ours back out of the Recycle Bin: its $R file and its $I record, both by the
// place PostDeleteItem gave, after its $I says it came from `from` (our own scratch folder).
bool take_out_of_bin(const fs::path& item, const Dir& from) {
    const std::wstring name = item.filename().native();
    if (!name.starts_with(L"$R")) return false;
    const fs::path info = item.parent_path() / (L"$I" + name.substr(2));
    const auto original = original_of(info);
    std::error_code ec;
    if (!original || !fs::equivalent(original->parent_path(), from.path, ec)) return false;
    return DeleteFileW(item.c_str()) && DeleteFileW(info.c_str());
}

} // namespace

TEST_CASE("unpack write: the real Recycle Bin (GRAB_TEST_RECYCLE=1 only): tiny files of ours go in and come back out; no bin and too big stay") {
    if (util::getenv_utf8("GRAB_TEST_RECYCLE") != "1") return;
    const std::string tag = std::format("grab-afterdl-{:08x}", static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const Dir dir(tag);
    const fs::path folder = fs::absolute(dir.path);
    std::vector<fs::path> files;
    for (int i = 1; i <= 3; ++i) {
        files.push_back(folder / std::format("{}-{}.txt", tag, i));
        write_file(files.back(), std::format("tiny {}", i));
    }
    const auto gone = trash::recycle(files);
    REQUIRE(gone.size() == files.size());
    std::vector<fs::path> bin_items;
    for (std::size_t i = 0; i < files.size(); ++i) {
        CAPTURE(util::path_to_utf8(files[i]));
        CHECK(gone[i].stayed == trash::Stayed::no);
        CHECK(gone[i].why.empty());
        CHECK_FALSE(fs::exists(files[i]));
        CHECK_FALSE(gone[i].bin.empty());
        if (!gone[i].bin.empty()) bin_items.push_back(gone[i].bin);
    }
    for (const auto& item : bin_items) {
        CAPTURE(util::path_to_utf8(item));
        CHECK(fs::exists(item));
        CHECK(take_out_of_bin(item, dir));
        const fs::path info = item.parent_path() / (L"$I" + item.filename().native().substr(2));
        CHECK_FALSE(fs::exists(item));
        CHECK_FALSE(fs::exists(info));
        MESSAGE("recycled and taken back out: ", util::path_to_utf8(item));
    }

    // A drive with no Recycle Bin: a substituted drive over our folder.
    const std::wstring letter = free_letter();
    REQUIRE_FALSE(letter.empty());
    {
        const Subst subst(letter, folder);
        const fs::path on_subst = fs::path(letter + L"\\") / std::format("{}-nobin.txt", tag);
        write_file(on_subst, "no bin");
        const auto nobin = trash::recycle(std::vector<fs::path>{on_subst});
        REQUIRE(nobin.size() == 1);
        CAPTURE(nobin[0].why);
        CHECK(nobin[0].stayed == trash::Stayed::no_bin);
        CHECK(fs::exists(on_subst));
        if (!nobin[0].bin.empty()) CHECK(take_out_of_bin(nobin[0].bin, dir));
        MESSAGE("on a substituted drive: ", trash::stayed_words(nobin[0], util::to_utf8(letter)));
        // The Shell asked straight, past that rule: the progress sink refuses the delete Windows
        // would do for good, so the file stays.
        const fs::path unchecked = fs::path(letter + L"\\") / std::format("{}-sink.txt", tag);
        write_file(unchecked, "the sink keeps it");
        const auto sink = trash::detail::recycle_unchecked(std::vector<fs::path>{unchecked});
        REQUIRE(sink.size() == 1);
        CAPTURE(sink[0].why);
        CHECK(sink[0].stayed == trash::Stayed::no_bin);
        CHECK(read_bytes(unchecked) == "the sink keeps it");
        if (!sink[0].bin.empty()) CHECK(take_out_of_bin(sink[0].bin, dir));
        MESSAGE("the Shell asked straight on a substituted drive: ", trash::stayed_words(sink[0], util::to_utf8(letter)));
    }

    // Too big for the bin: a sparse file larger than the whole drive it is on.
    ULARGE_INTEGER total{};
    REQUIRE(GetDiskFreeSpaceExW(folder.c_str(), nullptr, &total, nullptr));
    const fs::path big = folder / std::format("{}-big.bin", tag);
    {
        const HANDLE h = CreateFileW(big.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        DWORD returned = 0;
        REQUIRE(DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr));
        LARGE_INTEGER size{};
        size.QuadPart = static_cast<LONGLONG>(total.QuadPart + (std::uint64_t{1} << 30U));
        REQUIRE(SetFilePointerEx(h, size, nullptr, FILE_BEGIN));
        REQUIRE(SetEndOfFile(h));
        CloseHandle(h);
    }
    const auto toobig = trash::recycle(std::vector<fs::path>{big});
    REQUIRE(toobig.size() == 1);
    CAPTURE(toobig[0].why);
    CHECK(toobig[0].stayed == trash::Stayed::too_big);
    CHECK(fs::exists(big));
    if (!toobig[0].bin.empty()) CHECK(take_out_of_bin(toobig[0].bin, dir));
    MESSAGE("a sparse file of ", util::format_size(fs::exists(big) ? fs::file_size(big) : 0), ": ", trash::stayed_words(toobig[0], "C:"));
    fs::remove(big);
}
