// The read (src/unpack.cpp; AFTER-DOWNLOAD.md 3.4): rar through RARLAB's UnRAR library, zip and 7z
// through libarchive. For each kind of archive grab unpacks, a clean read gives the right bytes, and
// one byte changed in the data makes the read fail; a set with a part missing, a part too many or a
// password fails too, each with its reason. Stored RAR4 comes from tests/rar4_writer.hpp, zip and 7z
// from libarchive's own writer, the rest from tests/data/unpack (its README.md says how each was
// made).
//
// Chunk 1b adds the headers pass, progress, cancel, grab's own libarchive callbacks (which parts
// were read) and the RAR4 end-block rule.
//
// Two oracle cases, for an independent check of grab's read against UnRAR and 7-Zip (the last two
// below): with GRAB_TEST_UNPACK_DIR set, the first reads every set in that folder, one set per
// subfolder, and prints a line per entry; with GRAB_TEST_UNPACK_TREE set, the second finds the sets
// of a folder tree as grab does and prints, per set, its parts, its .sfv check, its headers pass
// and its read.

#include "rar4_writer.hpp"
#include "sfv.hpp"
#include "unpack.hpp"
#include "unpack_set.hpp"
#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <doctest/doctest.h>
#include <openssl/evp.h>
#include <windows.h> // IWYU pragma: keep (CreateFileW and DeviceIoControl, for a sparse file)
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

using namespace grab;
namespace fs = std::filesystem;
namespace rar4 = grab::test::rar4;

namespace {

// The words a read fails with (src/unpack.cpp).
constexpr std::string_view bad_checksum = "a checksum doesn't match";
constexpr std::string_view password = "it's protected by a password";

// The tests' content (tests/data/unpack/README.md): letters and spaces from a fixed generator,
// so compression has something to squeeze and no 16 bytes repeat by chance.
struct Sample {
    std::size_t size = 0;
    std::uint32_t seed = 0;
};
std::string unpack_sample(const Sample& sample) {
    std::string out;
    out.reserve(sample.size);
    std::uint32_t state = sample.seed;
    while (out.size() < sample.size) {
        state = state * 1664525U + 1013904223U;
        out += (state >> 16U) % 7U == 0 ? ' ' : static_cast<char>('a' + (state >> 24U) % 26U);
    }
    return out;
}

const std::string& sample_bin() {
    static const std::string data = unpack_sample({.size = 7000, .seed = 1});
    return data;
}
const std::string& notes_txt() {
    static const std::string data = unpack_sample({.size = 300, .seed = 2});
    return data;
}

std::string sha256(std::string_view data) {
    return util::sha256_hex(data);
}

// What a read handed on: each entry, each file's bytes, and its progress.
struct Read {
    unpack::Result result;
    std::vector<unpack::Entry> entries;
    std::vector<std::string> data;      // one per entry, empty for folders and links
    std::vector<std::uint64_t> progress; // each `done` reported
    std::uint64_t total = 0;             // the total reported (the same each time)
    bool total_changed = false;
};

unpack::Options options_of(unpack::Pass pass, bool sfv_passed = false, const std::atomic<bool>* cancel = nullptr) {
    return unpack::Options{.pass = pass, .sfv_passed = sfv_passed, .cancel = cancel};
}

// `on_progress` runs after each progress report is noted.
Read read_parts(const std::vector<fs::path>& parts, const unpack::Options& options,
                const std::function<void(const Read&)>& on_progress = {}) {
    Read read;
    const unpack::Sink sink{.entry =
                                [&read](const unpack::Entry& e) {
                                    read.entries.push_back(e);
                                    read.data.emplace_back();
                                },
                            .data =
                                [&read](std::span<const std::byte> block) {
                                    read.data.back().append(reinterpret_cast<const char*>(block.data()), block.size());
                                },
                            .progress =
                                [&](std::uint64_t done, std::uint64_t total) {
                                    if (!read.progress.empty() && total != read.total) read.total_changed = true;
                                    read.progress.push_back(done);
                                    read.total = total;
                                    if (on_progress) on_progress(read);
                                }};
    read.result = unpack::read_set(parts, sink, options);
    return read;
}

Read read_parts(const std::vector<fs::path>& parts) {
    return read_parts(parts, options_of(unpack::Pass::data));
}

// A folder of its own in the temp folder, removed afterwards.
struct Dir {
    fs::path path;
    explicit Dir(std::string_view name) : path(fs::temp_directory_path() / "grab-test-unpack" / name) {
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
    Dir(Dir&&) = delete;
    Dir& operator=(Dir&&) = delete;
};

void write_file(const fs::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
}

std::string read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Writes `parts` (bytes) into `folder` as `names`, in order; their paths.
std::vector<fs::path> put_parts(const fs::path& folder, const std::vector<std::string>& names,
                                const std::vector<std::string>& parts) {
    REQUIRE(names.size() == parts.size());
    std::vector<fs::path> paths;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        paths.push_back(folder / names[i]);
        write_file(paths.back(), parts[i]);
    }
    return paths;
}
std::vector<fs::path> put_parts(const Dir& dir, const std::vector<std::string>& names, const std::vector<std::string>& parts) {
    return put_parts(dir.path, names, parts);
}

// The archive in tests/data/unpack.
fs::path fixture(std::string_view name) {
    return util::path_from_utf8(GRAB_SOURCE_DIR) / "tests" / "data" / "unpack" / util::path_from_utf8(name);
}

// The four parts of rar5-stored-set, in order. Its last part is 375 bytes.
std::vector<fs::path> rar5_stored_set() {
    std::vector<fs::path> parts;
    for (int i = 1; i <= 4; ++i) parts.push_back(fixture(std::format("rar5-stored-set.part{}.rar", i)));
    return parts;
}

// Copies of `parts` in `dir`, so a byte can be changed in one or one left out.
std::vector<fs::path> copy_parts(const Dir& dir, const std::vector<fs::path>& parts) {
    std::vector<fs::path> copies;
    for (const auto& p : parts) {
        copies.push_back(dir.path / p.filename());
        fs::copy_file(p, copies.back(), fs::copy_options::overwrite_existing);
    }
    return copies;
}

// Changes the byte at `at` in `path`.
void flip_at(const fs::path& path, std::size_t at) {
    std::string bytes = read_bytes(path);
    REQUIRE(at < bytes.size());
    bytes[at] = static_cast<char>(static_cast<unsigned char>(bytes[at]) ^ 0x55U);
    write_file(path, bytes);
}

// Where stored data lies in `path`: the middle of the first 16 bytes of any of `contents` found in
// it, so the change lands in a file's data and not in a header.
std::size_t stored_data_at(const fs::path& path, std::initializer_list<std::string_view> contents) {
    const std::string bytes = read_bytes(path);
    for (const auto content : contents) {
        for (std::size_t from = 0; from + 16 <= content.size(); from += 16) {
            const auto at = bytes.find(content.substr(from, 16));
            if (at != std::string::npos) return at + 8;
        }
    }
    FAIL("no stored data found in ", util::path_to_utf8(path));
    return 0;
}

// The clean read of the two sample files, as the RAR fixtures and the writers hold them.
void check_samples(const Read& read) {
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.message.empty());
    CHECK(read.result.entries == 2);
    REQUIRE(read.entries.size() == 2);
    CHECK(read.entries[0].name == "sample.bin");
    CHECK(read.entries[0].kind == unpack::Kind::file);
    CHECK(read.entries[0].size == std::uint64_t{7000});
    CHECK(read.data[0] == sample_bin());
    CHECK(read.entries[1].name == "notes.txt");
    CHECK(read.entries[1].size == std::uint64_t{300});
    CHECK(read.data[1] == notes_txt());
}

// A read that failed in a file's data, not in a header: damaged, with the reason and the entry
// named. `message` is checked when given.
void check_damaged_data(const Read& read, std::string_view message = {}) {
    CHECK(read.result.outcome == unpack::Outcome::damaged);
    CHECK_FALSE(read.result.entry.empty());
    CHECK_FALSE(read.result.message.empty());
    if (!message.empty()) CHECK(read.result.message == message);
}

// A read that failed for a part: damaged, with this reason.
void check_part_failure(const Read& read, std::string_view message) {
    CHECK(read.result.outcome == unpack::Outcome::damaged);
    CHECK(read.result.message == message);
}

// A RAR read whose part `part` has no end marker (the end-block rule; the user's decision of
// 2026-12-08): clean, with the part named in Result::no_end, so its set unpacks but keeps its
// archives (unpack_write.cpp).
void check_no_end(const Read& read, std::string_view part) {
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.message.empty());
    CHECK(read.result.no_end == part);
}

std::vector<rar4::File> sample_files() {
    return {rar4::File{.name = "sample.bin", .data = sample_bin()}, rar4::File{.name = "notes.txt", .data = notes_txt()}};
}

// Which archive libarchive's writer writes for the tests.
enum class Written {
    zip,
    seven_zip,
};

// A zip or 7z of `files` (the two sample files when none are given), by libarchive's own writer,
// with compression as its "compression" option names it; a zip encrypted with ZipCrypto when a
// password is given.
std::string libarchive_written(Written written, std::string_view compression, std::vector<rar4::File> files = {},
                               std::string_view zipcrypt_password = {}) {
    if (files.empty()) files = sample_files();
    const std::string format = written == Written::zip ? "zip" : "7zip";
    std::size_t total = 0;
    for (const auto& file : files) total += file.data.size();
    const std::unique_ptr<archive, decltype(&archive_write_free)> owner(archive_write_new(), &archive_write_free);
    archive* a = owner.get();
    REQUIRE(a != nullptr);
    REQUIRE(archive_write_set_format_by_name(a, format.c_str()) == ARCHIVE_OK);
    REQUIRE(archive_write_set_format_option(a, format.c_str(), "compression", std::string(compression).c_str()) ==
            ARCHIVE_OK);
    if (!zipcrypt_password.empty()) {
        REQUIRE(archive_write_set_format_option(a, "zip", "encryption", "zipcrypt") == ARCHIVE_OK);
        REQUIRE(archive_write_set_passphrase(a, std::string(zipcrypt_password).c_str()) == ARCHIVE_OK);
    }
    std::string buffer(total + std::size_t{64} * 1024, '\0');
    std::size_t used = 0;
    REQUIRE(archive_write_open_memory(a, buffer.data(), buffer.size(), &used) == ARCHIVE_OK);
    for (const auto& file : files) {
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> e(archive_entry_new(), &archive_entry_free);
        archive_entry_set_pathname(e.get(), file.name.c_str());
        archive_entry_set_filetype(e.get(), AE_IFREG);
        archive_entry_set_perm(e.get(), 0644);
        archive_entry_set_size(e.get(), static_cast<la_int64_t>(file.data.size()));
        archive_entry_set_mtime(e.get(), 1767312246, 0);
        REQUIRE(archive_write_header(a, e.get()) == ARCHIVE_OK);
        REQUIRE(archive_write_data(a, file.data.data(), file.data.size()) == static_cast<la_ssize_t>(file.data.size()));
    }
    REQUIRE(archive_write_close(a) == ARCHIVE_OK);
    buffer.resize(used);
    return buffer;
}

std::string_view naming_name(rar4::Naming naming) {
    return naming == rar4::Naming::old ? "show.rar, show.r00, ..." : "show.part01.rar, ...";
}

} // namespace

TEST_CASE("unpack: the test RAR4 writer writes the sets UnRAR 7.20 and 7-Zip 26.06 tested All OK") {
    // tests/rar4_writer.hpp's twin in Python wrote these, and both tools tested them clean.
    const auto files = sample_files();
    const auto one = rar4::write(files, 0);
    REQUIRE(one.size() == 1);
    CHECK(sha256(one[0]) == "f220ed11bb047935a38060561518b14d7ab32c9cded4c822828f8e447d19af59");
    const auto old = rar4::write(files, 2000, rar4::Naming::old);
    REQUIRE(old.size() == 4);
    CHECK(sha256(old[0]) == "b340aa6d7c8e7ab183479fab07563cee035ed1a000871a7fedfeed3f902b4110"); // show.rar
    CHECK(sha256(old[1]) == "bed4d810737bf06147921472bdd97ab02d260701a235e559c43bc6e2ca9c7547"); // show.r00
    CHECK(sha256(old[2]) == "b1ba9bf5aac2f68df9b1291acf29663acb9b6f46b92058ebf5d90fdce721c7f2"); // show.r01
    CHECK(sha256(old[3]) == "af3dfb28785764865570f78b36c48ec3e5913ba3ef379b5392abd6f029be5b6c"); // show.r02
    const auto part = rar4::write(files, 2000, rar4::Naming::part);
    REQUIRE(part.size() == 4);
    CHECK(sha256(part[0]) == "a88f511eb6f87c40ecc5d17c50bd832248524142cce844f2e96524990a4a9608");
    CHECK(sha256(part[1]) == "9e66c5f958be7c73e30d1c32e61e13f12e1f43f8b92c558cb34c246c3fc24b59");
    CHECK(sha256(part[2]) == "1581b7813b954eb8bdb9875570d5d59d68cfeda4705adb24d1b4a19ffe22a55f");
    CHECK(sha256(part[3]) == "d7a187482c91e1b07903cbaa0093adde048548c1a40f488a6c7148ec5776ec5c");
    CHECK(rar4::part_names("show", 3, rar4::Naming::old) == std::vector<std::string>{"show.rar", "show.r00", "show.r01"});
    CHECK(rar4::part_names("show", 2, rar4::Naming::part) == std::vector<std::string>{"show.part01.rar", "show.part02.rar"});
}

TEST_CASE("unpack: stored RAR4 in one part reads right; one byte changed in its data fails it") {
    const Dir dir("rar4-one");
    const auto paths = put_parts(dir, {"show.rar"}, rar4::write(sample_files(), 0));
    check_samples(read_parts(paths));

    flip_at(paths[0], stored_data_at(paths[0], {sample_bin()}));
    const Read flipped = read_parts(paths);
    check_damaged_data(flipped, bad_checksum);
    CHECK(flipped.result.entry == "sample.bin");
}

TEST_CASE("unpack: a stored RAR4 set, in both namings, reads right; one byte changed in its first, a middle or its last part fails it") {
    for (const auto naming : {rar4::Naming::old, rar4::Naming::part}) {
        CAPTURE(naming_name(naming));
        const auto parts = rar4::write(sample_files(), 2000, naming);
        REQUIRE(parts.size() == 4);
        const auto names = rar4::part_names("show", parts.size(), naming);
        {
            const Dir dir("rar4-set");
            check_samples(read_parts(put_parts(dir, names, parts)));
        }
        for (const std::size_t flipped : {std::size_t{0}, std::size_t{2}, std::size_t{3}}) {
            CAPTURE(flipped);
            const Dir dir("rar4-set-flipped");
            const auto paths = put_parts(dir, names, parts);
            flip_at(paths[flipped], stored_data_at(paths[flipped], {sample_bin(), notes_txt()}));
            check_damaged_data(read_parts(paths), bad_checksum);
        }
    }
}

TEST_CASE("unpack: a RAR4 set with its middle or its last part missing fails, naming the part, in both namings") {
    for (const auto naming : {rar4::Naming::old, rar4::Naming::part}) {
        CAPTURE(naming_name(naming));
        const auto parts = rar4::write(sample_files(), 2000, naming);
        const auto names = rar4::part_names("show", parts.size(), naming);
        for (const std::size_t missing : {std::size_t{1}, std::size_t{3}}) {
            CAPTURE(missing);
            const Dir dir("rar4-set-missing");
            auto paths = put_parts(dir, names, parts);
            fs::remove(paths[missing]);
            paths.erase(paths.begin() + static_cast<std::ptrdiff_t>(missing));
            check_part_failure(read_parts(paths), "a part is missing: " + names[missing]);
        }
    }
}

TEST_CASE("unpack: compressed RAR4 (libarchive's own test file) reads right; one byte changed in its data fails it") {
    const auto original = fixture("rar4-compressed.rar");
    const Read read = read_parts({original});
    CHECK(read.result.outcome == unpack::Outcome::clean);
    REQUIRE(read.entries.size() == 6);
    // The SHA-256s as Windows' own libarchive (System32\archiveint.dll, 3.8.9) reads them.
    const std::string html = "ee16390e87152d7dec632ae2b37566da6135966e46b5166e6f40a1c827fa61ad";
    CHECK(read.entries[0].name == "LibarchiveAddingTest.html");
    CHECK(read.entries[0].size == std::uint64_t{20111});
    CHECK(sha256(read.data[0]) == html);
    CHECK(read.data[0].ends_with("<P STYLE=\"margin-bottom: 0in\"><BR>\n</P>\n</BODY>\n</HTML>"));
    CHECK(read.entries[1].name == "testlink");
    CHECK(read.entries[1].kind == unpack::Kind::link);
    CHECK(read.data[1].empty());
    CHECK(read.entries[2].name == "testdir/test.txt");
    CHECK(read.data[2] == "test text document\r\n");
    CHECK(read.entries[3].name == "testdir/LibarchiveAddingTest.html");
    CHECK(sha256(read.data[3]) == html);
    CHECK(read.entries[4].name == "testdir");
    CHECK(read.entries[4].kind == unpack::Kind::folder);
    CHECK(read.entries[5].name == "testemptydir");
    CHECK(read.entries[5].kind == unpack::Kind::folder);

    // LibarchiveAddingTest.html's packed data is bytes 87 to 7178 (the file's middle is a header).
    const Dir dir("rar4-compressed");
    const auto copy = copy_parts(dir, {original});
    flip_at(copy[0], 3600);
    const Read flipped = read_parts(copy);
    check_damaged_data(flipped);
    CHECK(flipped.result.entry == "LibarchiveAddingTest.html");
}

TEST_CASE("unpack: stored RAR5 in one part reads right; one byte changed in its data fails it") {
    const auto original = fixture("rar5-stored.rar");
    check_samples(read_parts({original}));

    const Dir dir("rar5-one");
    const auto copy = copy_parts(dir, {original});
    flip_at(copy[0], stored_data_at(copy[0], {sample_bin()}));
    check_damaged_data(read_parts(copy), bad_checksum);
}

TEST_CASE("unpack: a stored RAR5 set of 4 parts whose last part is 375 bytes reads right; one byte changed in its first, a middle or its last part fails it") {
    // libarchive 3.8.10 and 3.8.11 can't read past such a last part, which UnRAR reads; and
    // notes.txt starts with an empty piece at the end of part 3.
    const auto originals = rar5_stored_set();
    REQUIRE(fs::file_size(originals.back()) == 375);
    check_samples(read_parts(originals));

    for (const std::size_t flipped : {std::size_t{0}, std::size_t{1}, std::size_t{3}}) {
        CAPTURE(flipped);
        const Dir dir("rar5-set");
        const auto copies = copy_parts(dir, originals);
        flip_at(copies[flipped], stored_data_at(copies[flipped], {sample_bin(), notes_txt()}));
        check_damaged_data(read_parts(copies), bad_checksum);
    }
}

TEST_CASE("unpack: a RAR5 set with its middle or its last part missing fails, naming the part") {
    for (const std::size_t missing : {std::size_t{1}, std::size_t{3}}) {
        CAPTURE(missing);
        const Dir dir("rar5-set-missing");
        auto copies = copy_parts(dir, rar5_stored_set());
        const std::string name = util::path_to_utf8(copies[missing].filename());
        fs::remove(copies[missing]);
        copies.erase(copies.begin() + static_cast<std::ptrdiff_t>(missing));
        check_part_failure(read_parts(copies), "a part is missing: " + name);
    }
}

TEST_CASE("unpack: a RAR set read into a part it wasn't given, or given a part it never reads, fails") {
    SUBCASE("a part on disk that isn't in the list") {
        const Dir dir("rar5-set-unlisted");
        auto copies = copy_parts(dir, rar5_stored_set());
        copies.pop_back();
        check_part_failure(read_parts(copies), "it goes on into a file that isn't one of its parts: rar5-stored-set.part4.rar");
    }
    SUBCASE("two whole archives named like the parts of one") {
        const Dir dir("rar4-two-wholes");
        const auto whole = rar4::write(sample_files(), 0).front();
        const auto paths = put_parts(dir, {"film.part1.rar", "film.part2.rar"}, {whole, whole});
        const Read read = read_parts(paths);
        check_part_failure(read, "a part was never read: film.part2.rar");
        CHECK(read.result.entries == 2);
    }
    SUBCASE("a set given from its second part") {
        const Dir dir("rar5-set-second-first");
        const auto copies = copy_parts(dir, rar5_stored_set());
        const Read read = read_parts({copies[1], copies[2], copies[3], copies[0]});
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK_FALSE(read.result.message.empty());
    }
}

TEST_CASE("unpack: compressed RAR5 reads right; one byte changed in its data fails it") {
    const auto original = fixture("rar5-compressed.rar");
    check_samples(read_parts({original}));

    // sample.bin's packed data is bytes 67 to 4669 of 5016.
    const Dir dir("rar5-compressed");
    const auto copy = copy_parts(dir, {original});
    flip_at(copy[0], fs::file_size(copy[0]) / 2);
    const Read flipped = read_parts(copy);
    check_damaged_data(flipped);
    CHECK(flipped.result.entry == "sample.bin");
}

TEST_CASE("unpack: solid RAR5 reads right; one byte changed in its data fails it") {
    // Rar.exe's -s puts notes.txt first (it sorts a solid archive's files by type), and sample.bin
    // goes on from its dictionary.
    const auto original = fixture("rar5-solid.rar");
    const Read read = read_parts({original});
    CHECK(read.result.outcome == unpack::Outcome::clean);
    REQUIRE(read.entries.size() == 2);
    CHECK(read.entries[0].name == "notes.txt");
    CHECK(read.data[0] == notes_txt());
    CHECK(read.entries[1].name == "sample.bin");
    CHECK(read.data[1] == sample_bin());

    const Dir dir("rar5-solid");
    const auto copy = copy_parts(dir, {original});
    flip_at(copy[0], fs::file_size(copy[0]) / 2);
    check_damaged_data(read_parts(copy));
}

TEST_CASE("unpack: a RAR5 set protected by a password, or with its headers encrypted, can't be read") {
    SUBCASE("-p: the files' data") {
        const Read read = read_parts({fixture("rar5-password-set.part1.rar"), fixture("rar5-password-set.part2.rar")});
        CHECK(read.result.outcome == unpack::Outcome::unsupported);
        CHECK(read.result.message == password);
        CHECK(read.result.entry == "sample.bin");
        CHECK(read.data.empty());
    }
    SUBCASE("-hp: the headers too, so not even a name can be read") {
        const Read read = read_parts({fixture("rar5-headers-set.part1.rar"), fixture("rar5-headers-set.part2.rar")});
        CHECK(read.result.outcome == unpack::Outcome::unsupported);
        CHECK(read.result.message == password);
        CHECK(read.result.entry.empty());
        CHECK(read.entries.empty());
    }
}

TEST_CASE("unpack: the reader goes by the first part's bytes, not its name") {
    SUBCASE("a zip named .rar") {
        const Dir dir("zip-as-rar");
        check_samples(read_parts(put_parts(dir, {"sample.rar"}, {libarchive_written(Written::zip, "store")})));
    }
    SUBCASE("a RAR5 named .zip") {
        const Dir dir("rar-as-zip");
        const auto copy = dir.path / "sample.zip";
        fs::copy_file(fixture("rar5-stored.rar"), copy);
        check_samples(read_parts({copy}));
    }
    SUBCASE("a 7z named .rar") {
        const Dir dir("7z-as-rar");
        check_samples(read_parts(put_parts(dir, {"sample.rar"}, {libarchive_written(Written::seven_zip, "copy")})));
    }
    SUBCASE("anything else is unsupported, whatever its name") {
        for (const std::string_view bytes : {std::string_view("not an archive"), std::string_view(), std::string_view("Rar!\x1a\x07"),
                                             std::string_view("MZ\x90\x00", 4)}) {
            CAPTURE(bytes);
            const Dir dir("unknown");
            const Read read = read_parts(put_parts(dir, {"show.rar"}, {std::string(bytes)}));
            CHECK(read.result.outcome == unpack::Outcome::unsupported);
            CHECK(read.result.message == "it isn't a rar, zip or 7z archive");
        }
    }
    SUBCASE("a RAR4 or RAR5 marker and nothing else is damaged (UnRAR opens it and finds nothing)") {
        for (const std::string_view marker : {std::string_view("Rar!\x1a\x07\x00", 7), std::string_view("Rar!\x1a\x07\x01\x00", 8)}) {
            CAPTURE(marker.size());
            const Dir dir("rar-marker");
            const Read read = read_parts(put_parts(dir, {"show.rar"}, {std::string(marker)}));
            CHECK(read.result.outcome == unpack::Outcome::damaged);
            CHECK(read.result.message == "nothing inside: UnRAR found no file in it");
        }
    }
}

TEST_CASE("unpack: one byte changed in a RAR file's header fails it") {
    SUBCASE("stored RAR4") {
        const Dir dir("rar4-header");
        const auto paths = put_parts(dir, {"show.rar"}, rar4::write(sample_files(), 0));
        flip_at(paths[0], read_bytes(paths[0]).find("notes.txt") + 2);
        const Read read = read_parts(paths);
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK_FALSE(read.result.message.empty());
    }
    SUBCASE("stored RAR5") {
        const Dir dir("rar5-header");
        const auto copy = copy_parts(dir, {fixture("rar5-stored.rar")});
        flip_at(copy[0], read_bytes(copy[0]).find("notes.txt") + 2);
        const Read read = read_parts(copy);
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK_FALSE(read.result.message.empty());
    }
}

TEST_CASE("unpack: a RAR set in a folder past 260 characters reads right through a \\\\?\\ path") {
    const Dir dir("long-path");
    // \\?\ itself, made, read and removed: without it Windows' own long paths would have to be on.
    const fs::path base = fs::path(LR"(\\?\)" + fs::absolute(dir.path).wstring());
    fs::path folder = base;
    for (int i = 0; i < 6; ++i) folder /= std::string(50, static_cast<char>('a' + i));
    fs::create_directories(folder);
    REQUIRE(folder.native().size() > 300);
    const auto parts = rar4::write(sample_files(), 2000, rar4::Naming::part);
    const auto paths = put_parts(folder, rar4::part_names("show", parts.size(), rar4::Naming::part), parts);
    check_samples(read_parts(paths));
    std::error_code ec;
    fs::remove_all(base / "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", ec);
    CHECK_FALSE(ec);
}

TEST_CASE("unpack: what the sink throws comes out of read_set, and the next read is clean") {
    const unpack::Sink throwing{.entry = {}, .data = [](std::span<const std::byte>) { throw std::runtime_error("sink full"); }, .progress = {}};
    const auto rar = fixture("rar5-stored.rar");
    CHECK_THROWS_WITH_AS(std::ignore = unpack::read_set(std::vector<fs::path>{rar}, throwing), "sink full", std::runtime_error);
    check_samples(read_parts({rar}));
    const Dir dir("sink-throws");
    const auto zip = put_parts(dir, {"sample.zip"}, {libarchive_written(Written::zip, "store")});
    CHECK_THROWS_WITH_AS(std::ignore = unpack::read_set(zip, throwing), "sink full", std::runtime_error);
    check_samples(read_parts(zip));
}

TEST_CASE("unpack: zip, stored and deflated, reads right; one byte changed in its data fails it") {
    for (const std::string_view compression : {"store", "deflate"}) {
        CAPTURE(compression);
        const Dir dir("zip");
        const auto paths = put_parts(dir, {"sample.zip"}, {libarchive_written(Written::zip, compression)});
        check_samples(read_parts(paths));

        flip_at(paths[0], compression == "store" ? stored_data_at(paths[0], {sample_bin()}) : fs::file_size(paths[0]) / 2);
        check_damaged_data(read_parts(paths));
    }
}

TEST_CASE("unpack: 7z, LZMA2 and copied, reads right; one byte changed in its data fails it, though libarchive calls a 7z CRC error a warning") {
    for (const std::string_view compression : {"lzma2", "copy"}) {
        CAPTURE(compression);
        const Dir dir("7z");
        const auto paths = put_parts(dir, {"sample.7z"}, {libarchive_written(Written::seven_zip, compression)});
        check_samples(read_parts(paths));

        flip_at(paths[0], compression == "copy" ? stored_data_at(paths[0], {sample_bin()}) : fs::file_size(paths[0]) / 2);
        check_damaged_data(read_parts(paths));
    }
}

TEST_CASE("unpack: no parts, or a first part that isn't there, is damaged") {
    const unpack::Sink nothing{.entry = {}, .data = {}, .progress = {}};
    CHECK(unpack::read_set({}, nothing).outcome == unpack::Outcome::damaged);
    const Dir dir("missing");
    const auto r = unpack::read_set(std::vector<fs::path>{dir.path / "gone.rar"}, nothing);
    CHECK(r.outcome == unpack::Outcome::damaged);
    CHECK(r.message == "a part is missing: gone.rar");
    CHECK(unpack::outcome_name(unpack::Outcome::clean) == "clean");
    CHECK(unpack::outcome_name(unpack::Outcome::damaged) == "damaged");
    CHECK(unpack::outcome_name(unpack::Outcome::unsupported) == "unsupported");
    CHECK(unpack::outcome_name(unpack::Outcome::cancelled) == "cancelled");
    CHECK(unpack::kind_name(unpack::Kind::file) == "file");
    CHECK(unpack::kind_name(unpack::Kind::folder) == "folder");
    CHECK(unpack::kind_name(unpack::Kind::link) == "link");
    CHECK(unpack::kind_name(unpack::Kind::other) == "other");
}

TEST_CASE("unpack: a RAR file's NTFS stream (WinRAR's -os) isn't its data: the file reads clean, its header's size and no more") {
    // UnRAR's test mode hands the stream's 16 bytes to the callback after the file's 32.
    const Read read = read_parts({fixture("rar5-stream.rar")});
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.message.empty());
    CHECK(read.result.entries == 1);
    REQUIRE(read.entries.size() == 1);
    CHECK(read.entries[0].name == "host.txt");
    CHECK(read.entries[0].size == std::uint64_t{32});
    CHECK(read.data[0] == "hello stream host, twenty-eight\n");
}

TEST_CASE("unpack: a RAR set given without its first part fails, saying so, in RAR4's two namings and in RAR5") {
    // Each set's second part starts with the rest of sample.bin, which UnRAR alone calls a checksum
    // error.
    constexpr std::string_view first_missing = "the set's first part is missing";
    for (const auto naming : {rar4::Naming::old, rar4::Naming::part}) {
        CAPTURE(naming_name(naming));
        const auto parts = rar4::write(sample_files(), 2000, naming);
        const Dir dir("rar4-set-no-first");
        auto paths = put_parts(dir, rar4::part_names("show", parts.size(), naming), parts);
        fs::remove(paths.front());
        paths.erase(paths.begin());
        const Read read = read_parts(paths);
        check_part_failure(read, first_missing);
        CHECK(read.entries.empty());
    }
    const Dir dir("rar5-set-no-first");
    auto copies = copy_parts(dir, rar5_stored_set());
    fs::remove(copies.front());
    copies.erase(copies.begin());
    check_part_failure(read_parts(copies), first_missing);
}

TEST_CASE("unpack: a RAR cut short fails in a block's header; a RAR4 cut exactly between two blocks reads clean, naming the part with no end marker unless its .sfv passed") {
    // RAR5: UnRAR's library opens neither cut; the look-ahead past the first file meets the cut and
    // leaves UnRAR's warning state, ERAR_UNKNOWN. RAR4 cut in a header: the first file's checksum
    // check fails. RAR4 cut exactly where a block starts: UnRAR's library sees an archive that ends
    // there, as an archive without its end block does, so grab's own end-block rule names the part
    // with no end marker (AFTER-DOWNLOAD.md 3.24 and section 7's decision: it unpacks, its archives
    // stay), and says nothing when the .sfv proved the bytes. UnRAR.exe 7.20 says "Unexpected end of
    // archive" for every one.
    constexpr std::string_view cut_short = "UnRAR warned about it: it ends early or a header is damaged";
    const std::string rar5 = read_bytes(fixture("rar5-stored.rar"));
    const std::string rar4 = rar4::write(sample_files(), 0).front();
    // notes.txt's block starts 7067 bytes into rar5-stored.rar; its RAR4 header 32 bytes before its
    // name (7 bytes of the block's start, 25 of the file header's fields).
    REQUIRE(rar5.size() == 7488);
    REQUIRE(rar5.find("notes.txt") > 7067);
    const auto rar4_block = rar4.find("notes.txt") - 32;
    REQUIRE(rar4[rar4_block + 2] == '\x74');
    struct Cut {
        std::string_view what;
        std::string bytes;
        std::string_view message; // empty: any reason
    };
    for (const auto& cut : {Cut{.what = "RAR5 in a header", .bytes = rar5.substr(0, rar5.find("notes.txt") + 4), .message = cut_short},
                            Cut{.what = "RAR5 between two blocks", .bytes = rar5.substr(0, 7067), .message = cut_short},
                            Cut{.what = "RAR4 in a header", .bytes = rar4.substr(0, rar4.find("notes.txt") + 4), .message = {}}}) {
        CAPTURE(cut.what);
        const Dir dir("rar-cut");
        const Read read = read_parts(put_parts(dir, {"show.rar"}, {cut.bytes}));
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK_FALSE(read.result.message.empty());
        if (!cut.message.empty()) CHECK(read.result.message == cut.message);
    }
    const Dir dir("rar4-cut-between");
    const auto cut = put_parts(dir, {"show.rar"}, {rar4.substr(0, rar4_block)});
    for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
        const Read read = read_parts(cut, options_of(pass));
        check_no_end(read, "show.rar");
        CHECK(read.entries.size() == 1);
    }
    const Read read = read_parts(cut, options_of(unpack::Pass::data, true));
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.no_end.empty());
    REQUIRE(read.entries.size() == 1);
    CHECK(read.data[0] == sample_bin());
}

TEST_CASE("unpack: a RAR file UnRAR passes over, or whose stored data is shorter than its header's size, fails") {
    namespace d = rar4::detail;
    constexpr std::string_view short_data = "its data ended before the size its header gives";
    const rar4::File sample{.name = "sample.bin", .data = sample_bin()};
    const std::string start = std::string(d::marker) + d::main_header(false, true, rar4::Naming::old);
    SUBCASE("a piece marked as going on from an earlier part, after a whole file (UnRAR doesn't unpack it)") {
        const rar4::File notes{.name = "notes.txt", .data = notes_txt()};
        const std::string bytes = start + d::file_header(notes, notes.data, rar4::crc32(notes.data), false, false) +
                                  d::file_header(sample, sample.data, rar4::crc32(sample.data), true, false) +
                                  d::end_header(false);
        const Dir dir("rar4-split-before");
        const Read read = read_parts(put_parts(dir, {"show.rar"}, {bytes}));
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK(read.result.message == short_data);
        CHECK(read.result.entry == "sample.bin");
        CHECK(read.data.front() == notes_txt());
    }
    SUBCASE("stored data of 100 bytes, with their own checksum, under a header that says 7000") {
        const std::string_view piece = std::string_view(sample.data).substr(0, 100);
        const std::string bytes = start + d::file_header(sample, piece, rar4::crc32(piece), false, false) + d::end_header(false);
        const Dir dir("rar4-short-data");
        const Read read = read_parts(put_parts(dir, {"show.rar"}, {bytes}));
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK(read.result.message == short_data);
        CHECK(read.result.entry == "sample.bin");
    }
}

TEST_CASE("unpack: a RAR set whose first part is given through \\\\?\\ and the others as plain paths reads right") {
    // UnRAR names the next parts from the first one's path, \\?\ and all; grab's list has them plain.
    const Dir dir("rar-first-long");
    const auto parts = rar4::write(sample_files(), 2000, rar4::Naming::part);
    auto paths = put_parts(dir, rar4::part_names("show", parts.size(), rar4::Naming::part), parts);
    for (auto& path : paths) path = fs::absolute(path);
    paths.front() = fs::path(LR"(\\?\)" + paths.front().wstring());
    check_samples(read_parts(paths));
}

namespace {

// A zip of one stored file, written byte by byte: its local header and its central directory entry
// each with their own CRC32 of the data.
std::string stored_zip(std::string_view name, std::string_view data, std::uint32_t local_crc, std::uint32_t central_crc) {
    namespace d = rar4::detail; // the same little-endian writers
    const auto size = static_cast<std::uint32_t>(data.size());
    const auto name_size = static_cast<std::uint32_t>(name.size());
    std::string zip = "PK\x03\x04";
    d::put16(zip, 20); // version needed: 2.0
    d::put16(zip, 0);  // flags
    d::put16(zip, 0);  // method: stored
    d::put32(zip, 0);  // time and date
    d::put32(zip, local_crc);
    d::put32(zip, size);
    d::put32(zip, size);
    d::put16(zip, name_size);
    d::put16(zip, 0); // extra
    zip += name;
    zip += data;
    const auto directory = static_cast<std::uint32_t>(zip.size());
    zip += "PK\x01\x02";
    d::put16(zip, 20); // made by
    d::put16(zip, 20); // needed
    d::put16(zip, 0);
    d::put16(zip, 0);
    d::put32(zip, 0);
    d::put32(zip, central_crc);
    d::put32(zip, size);
    d::put32(zip, size);
    d::put16(zip, name_size);
    d::put16(zip, 0); // extra
    d::put16(zip, 0); // comment
    d::put16(zip, 0); // disk
    d::put16(zip, 0); // internal attributes
    d::put32(zip, 0); // external attributes
    d::put32(zip, 0); // the local header's offset
    zip += name;
    const auto directory_size = static_cast<std::uint32_t>(zip.size()) - directory;
    zip += "PK\x05\x06";
    d::put32(zip, 0); // this disk, the directory's disk
    d::put16(zip, 1);
    d::put16(zip, 1);
    d::put32(zip, directory_size);
    d::put32(zip, directory);
    d::put16(zip, 0); // comment
    return zip;
}

} // namespace

TEST_CASE("unpack: a zip whose local header and central directory disagree on a file's CRC32 fails") {
    // libarchive's zip reader only warns about it, and checks the data against the local header.
    const std::uint32_t crc = rar4::crc32(notes_txt());
    {
        const Dir dir("zip-crc-agree");
        const Read read = read_parts(put_parts(dir, {"notes.zip"}, {stored_zip("notes.txt", notes_txt(), crc, crc)}));
        CHECK(read.result.outcome == unpack::Outcome::clean);
        REQUIRE(read.data.size() == 1);
        CHECK(read.data[0] == notes_txt());
    }
    const Dir dir("zip-crc-disagree");
    const Read read = read_parts(put_parts(dir, {"notes.zip"}, {stored_zip("notes.txt", notes_txt(), crc, crc ^ 1U)}));
    CHECK(read.result.outcome == unpack::Outcome::damaged);
    CHECK(read.result.message == "Inconsistent CRC32 values");
    CHECK(read.data.empty());
}

TEST_CASE("unpack: a zip entry packed with a method this libarchive lacks (9, Deflate64) is unsupported, in libarchive's words") {
    std::string zip = libarchive_written(Written::zip, "store");
    // The method: 8 bytes into the first local header, 10 into its central directory entry.
    const auto directory = zip.find("PK\x01\x02");
    REQUIRE(directory != std::string::npos);
    for (const std::size_t at : {std::size_t{8}, directory + 10}) {
        REQUIRE(zip[at] == '\0');
        zip[at] = '\x09';
    }
    const Dir dir("zip-deflate64");
    const Read read = read_parts(put_parts(dir, {"sample.zip"}, {zip}));
    CHECK(read.result.outcome == unpack::Outcome::unsupported);
    CHECK(read.result.message.starts_with("Unsupported ZIP compression method (9"));
    CHECK(read.result.entry == "sample.bin");
}

TEST_CASE("unpack: a zip protected by a password (ZipCrypto) can't be read") {
    const Dir dir("zip-password");
    const Read read = read_parts(put_parts(dir, {"sample.zip"}, {libarchive_written(Written::zip, "store", {}, "grab")}));
    CHECK(read.result.outcome == unpack::Outcome::unsupported);
    CHECK(read.result.message == password);
    CHECK(read.result.entry == "sample.bin");
    CHECK(read.data.empty());
}

TEST_CASE("unpack: a zip or a 7z cut short, or a zip whose end record is damaged, is damaged") {
    // A partly downloaded archive: no reader of libarchive's takes such a zip, since its central
    // directory can't be found, and libarchive mustn't then be asked about encryption (it reads
    // past its list of readers, which crashed on zips of about a megabyte).
    const std::string zip = libarchive_written(Written::zip, "deflate",
                                               {rar4::File{.name = "big.txt", .data = unpack_sample({.size = 1500000, .seed = 3})}});
    const std::string seven_zip = libarchive_written(Written::seven_zip, "lzma2");
    std::string bad_end = zip;
    const auto end = bad_end.rfind("PK\x05\x06");
    REQUIRE(end != std::string::npos);
    bad_end[end + 3] = '\x07';
    struct Case {
        std::string_view what;
        std::string name;
        std::string bytes;
    };
    for (const auto& c : {Case{.what = "zip at 60%", .name = "sample.zip", .bytes = zip.substr(0, zip.size() * 6 / 10)},
                          Case{.what = "zip without its last byte", .name = "sample.zip", .bytes = zip.substr(0, zip.size() - 1)},
                          Case{.what = "zip, end record's signature", .name = "sample.zip", .bytes = bad_end},
                          Case{.what = "7z at 60%", .name = "sample.7z", .bytes = seven_zip.substr(0, seven_zip.size() * 6 / 10)}}) {
        CAPTURE(c.what);
        const Dir dir("cut-short");
        const Read read = read_parts(put_parts(dir, {c.name}, {c.bytes}));
        CHECK(read.result.outcome == unpack::Outcome::damaged);
        CHECK_FALSE(read.result.message.empty());
    }
    // The same zip split in three by bytes (.zip.001 to .003), given without its middle part.
    const std::size_t third = zip.size() / 3;
    const Dir dir("zip-split-missing");
    const auto paths = put_parts(dir, {"sample.zip.001", "sample.zip.003"}, {zip.substr(0, third), zip.substr(2 * third)});
    const Read read = read_parts(paths);
    CHECK(read.result.outcome == unpack::Outcome::damaged);
    CHECK_FALSE(read.result.message.empty());
}

// --- chunk 1b: grab's own libarchive callbacks, the headers pass, progress, cancel, the RAR4 end-block rule ---

namespace {

// Three files for the bigger cases, 150 000, 90 000 and 60 000 bytes, the second in a folder: `sep`
// between them, '\' as RAR4 has it, '/' for libarchive's writer.
std::vector<rar4::File> three_files(std::string_view sep = "\\") {
    return {rar4::File{.name = "one.bin", .data = unpack_sample({.size = 150000, .seed = 11})},
            rar4::File{.name = std::format("sub{}two.txt", sep), .data = unpack_sample({.size = 90000, .seed = 12})},
            rar4::File{.name = "three.dat", .data = unpack_sample({.size = 60000, .seed = 13})}};
}

// The name a file of three_files() is read back as ('/' between folders).
std::string read_name(const rar4::File& file) {
    std::string name = file.name;
    std::ranges::replace(name, '\\', '/');
    return name;
}

// A stored RAR4 set of `files` in `dir`, at most `volume_data` bytes of data a part (one archive
// when 0), named as `naming` names "show"'s parts.
std::vector<fs::path> rar4_set(const Dir& dir, const std::vector<rar4::File>& files, std::size_t volume_data,
                               rar4::Naming naming = rar4::Naming::old) {
    const auto parts = rar4::write(files, volume_data, naming);
    return put_parts(dir, rar4::part_names("show", parts.size(), naming), parts);
}

// `bytes` cut by bytes into `pieces` parts, as 7-Zip's -v does: <name>.001, <name>.002, ...
std::vector<fs::path> split_by_bytes(const fs::path& folder, std::string_view name, std::size_t pieces, std::string_view bytes) {
    std::vector<std::string> names;
    std::vector<std::string> parts;
    const std::size_t each = (bytes.size() + pieces - 1) / pieces;
    for (std::size_t i = 0; i < pieces; ++i) {
        names.push_back(std::format("{}.{:03}", name, i + 1));
        parts.emplace_back(bytes.substr(std::min(bytes.size(), i * each), each));
    }
    return put_parts(folder, names, parts);
}

// A clean read of `files`, in order; in the headers pass, with no data.
void check_files(const Read& read, const std::vector<rar4::File>& files, unpack::Pass pass = unpack::Pass::data) {
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.message.empty());
    CHECK(read.result.entries == files.size());
    REQUIRE(read.entries.size() == files.size());
    for (std::size_t i = 0; i < files.size(); ++i) {
        CAPTURE(i);
        CHECK(read.entries[i].name == read_name(files[i]));
        CHECK(read.entries[i].kind == unpack::Kind::file);
        CHECK(read.entries[i].size == std::uint64_t{files[i].data.size()});
        CHECK(read.data[i] == (pass == unpack::Pass::data ? files[i].data : std::string()));
    }
}

// The progress of a clean read: up and up, to the parts' total.
void check_progress(const Read& read, const std::vector<fs::path>& parts) {
    std::uint64_t total = 0;
    for (const auto& p : parts) total += fs::file_size(p);
    REQUIRE_FALSE(read.progress.empty());
    CHECK_FALSE(read.total_changed);
    CHECK(read.total == total);
    for (std::size_t i = 1; i < read.progress.size(); ++i) CHECK(read.progress[i] > read.progress[i - 1]);
    CHECK(read.progress.back() == total);
}

bool every_part_opened(const unpack::Result& result) {
    return !result.opened.empty() && std::ranges::all_of(result.opened, [](bool opened) { return opened; });
}

// How rar4_header writes a file's header.
struct HeaderOf {
    std::uint8_t host = 2;           // HOST_OS: 2 Windows, 3 Unix
    std::uint32_t attributes = 0x20; // ATTR: on Unix, the file's mode
    bool large = false;              // LHD_LARGE, with HIGH_PACK_SIZE and HIGH_UNP_SIZE (both 0)
};

// A stored RAR4 file's header and data, written by hand.
std::string rar4_header(const rar4::File& file, const HeaderOf& how) {
    namespace d = rar4::detail;
    std::string body;
    d::put32(body, static_cast<std::uint32_t>(file.data.size())); // PACK_SIZE
    d::put32(body, static_cast<std::uint32_t>(file.data.size())); // UNP_SIZE
    body += static_cast<char>(how.host);
    d::put32(body, rar4::crc32(file.data));
    d::put32(body, d::dos_time);
    body += '\x14'; // UNP_VER: 2.0
    body += '\x30'; // METHOD: stored
    d::put16(body, static_cast<std::uint32_t>(file.name.size()));
    d::put32(body, how.attributes);
    if (how.large) {
        d::put32(body, 0); // HIGH_PACK_SIZE
        d::put32(body, 0); // HIGH_UNP_SIZE
    }
    body += file.name;
    return d::block(d::Block::file, 0x8000U | (how.large ? 0x0100U : 0U), body) + file.data;
}

} // namespace

TEST_CASE("unpack: a 7z cut in three by bytes (.7z.001 to .003) reads right through grab's callbacks, which note every part") {
    for (const std::string_view compression : {"lzma2", "copy"}) {
        CAPTURE(compression);
        const Dir dir("7z-split");
        const auto parts = split_by_bytes(dir.path, "set.7z", 3, libarchive_written(Written::seven_zip, compression, three_files("/")));
        const Read read = read_parts(parts);
        check_files(read, three_files());
        CHECK(read.result.opened == std::vector<bool>{true, true, true});
        check_progress(read, parts);
        const Read headers = read_parts(parts, options_of(unpack::Pass::headers));
        check_files(headers, three_files(), unpack::Pass::headers);
        CHECK(every_part_opened(headers.result));
        check_progress(headers, parts);
    }
}

TEST_CASE("unpack: a whole 7z, or a whole zip, given with a second file that isn't its part doesn't read clean") {
    const Dir dir("whole-and-more");
    const std::string seven_zip = libarchive_written(Written::seven_zip, "lzma2");
    const auto paths = put_parts(dir, {"a.7z", "extra.bin"}, {seven_zip, unpack_sample({.size = 5000, .seed = 9})});
    for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
        CAPTURE(pass == unpack::Pass::data);
        const Read read = read_parts(paths, options_of(pass));
        check_part_failure(read, "a part was never read: extra.bin");
        CHECK(read.result.entries == 2);
        CHECK(read.result.opened == std::vector<bool>{true, false});
    }
    // Two whole zips: the reader goes by the second's directory, at the end, and never reads the
    // first after its opening. (The headers pass, which seeks, reaches both: the data pass decides.)
    const std::string zip = libarchive_written(Written::zip, "store");
    const Read zips = read_parts(put_parts(dir, {"a.zip", "b.zip"}, {zip, zip}));
    CHECK(zips.result.outcome == unpack::Outcome::damaged);
    CHECK(zips.result.message.starts_with("a part was never read: "));
}

TEST_CASE("unpack: a .7z.001 set with its middle part left out, or its parts out of order, doesn't read clean") {
    const Dir dir("7z-split-bad");
    const auto parts = split_by_bytes(dir.path, "set.7z", 3, libarchive_written(Written::seven_zip, "copy", three_files("/")));
    for (const auto& given : {std::vector<fs::path>{parts[0], parts[2]}, std::vector<fs::path>{parts[0], parts[2], parts[1]},
                              std::vector<fs::path>{parts[1], parts[0], parts[2]}}) {
        CAPTURE(given.size());
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            const Read read = read_parts(given, options_of(pass));
            CHECK(read.result.outcome != unpack::Outcome::clean);
            CHECK_FALSE(read.result.message.empty());
        }
    }
    // Without its last part the 7z's header lies past the parts' end: libarchive's "Seek error",
    // in plain words.
    for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
        CAPTURE(pass == unpack::Pass::data);
        check_part_failure(read_parts({parts[0], parts[1]}, options_of(pass)), "it ends early: a part is missing or cut short");
    }
}

TEST_CASE("unpack: the headers pass lists every entry with its size and kind, and hands on no data, for each kind of archive") {
    const auto headers = options_of(unpack::Pass::headers);
    SUBCASE("stored RAR4 sets in both namings, and in one part") {
        for (const auto naming : {rar4::Naming::old, rar4::Naming::part}) {
            const Dir dir("headers-rar4");
            const auto parts = rar4_set(dir, three_files(), 70000, naming);
            REQUIRE(parts.size() == 5);
            const Read read = read_parts(parts, headers);
            check_files(read, three_files(), unpack::Pass::headers);
            CHECK(every_part_opened(read.result));
            check_progress(read, parts);
        }
        const Dir dir("headers-rar4-one");
        check_files(read_parts(rar4_set(dir, three_files(), 0), headers), three_files(), unpack::Pass::headers);
    }
    SUBCASE("the RAR5 fixtures: a stored set, compressed, solid, and compressed RAR4 with a link and folders") {
        const Read set = read_parts(rar5_stored_set(), headers);
        CHECK(set.result.outcome == unpack::Outcome::clean);
        REQUIRE(set.entries.size() == 2);
        CHECK(set.entries[0].size == std::uint64_t{7000});
        CHECK(set.entries[1].size == std::uint64_t{300});
        CHECK(set.data == std::vector<std::string>{"", ""});
        CHECK(every_part_opened(set.result));
        for (const auto* name : {"rar5-compressed.rar", "rar5-solid.rar"}) {
            CAPTURE(name);
            const Read read = read_parts({fixture(name)}, headers);
            CHECK(read.result.outcome == unpack::Outcome::clean);
            CHECK(read.entries.size() == 2);
            CHECK(read.data == std::vector<std::string>{"", ""});
        }
        const Read rar4 = read_parts({fixture("rar4-compressed.rar")}, headers);
        CHECK(rar4.result.outcome == unpack::Outcome::clean);
        REQUIRE(rar4.entries.size() == 6);
        CHECK(rar4.entries[1].kind == unpack::Kind::link);
        CHECK(rar4.entries[4].kind == unpack::Kind::folder);
        CHECK(rar4.entries[0].size == std::uint64_t{20111});
    }
    SUBCASE("zip, stored and deflated, and 7z") {
        const Dir dir("headers-libarchive");
        for (const auto& [written, compression, name] : {std::tuple(Written::zip, "store", "a.zip"), std::tuple(Written::zip, "deflate", "b.zip"),
                                                         std::tuple(Written::seven_zip, "lzma2", "c.7z")}) {
            CAPTURE(name);
            const auto parts = put_parts(dir, {name}, {libarchive_written(written, compression, three_files("/"))});
            const Read read = read_parts(parts, headers);
            check_files(read, three_files(), unpack::Pass::headers);
            check_progress(read, parts);
        }
    }
    SUBCASE("passwords: RAR5 -p and -hp, and ZipCrypto, can't be read in the headers pass either") {
        const Read p = read_parts({fixture("rar5-password-set.part1.rar"), fixture("rar5-password-set.part2.rar")}, headers);
        CHECK(p.result.outcome == unpack::Outcome::unsupported);
        CHECK(p.result.message == password);
        const Read hp = read_parts({fixture("rar5-headers-set.part1.rar"), fixture("rar5-headers-set.part2.rar")}, headers);
        CHECK(hp.result.outcome == unpack::Outcome::unsupported);
        const Dir dir("headers-zipcrypt");
        const Read zip = read_parts(put_parts(dir, {"s.zip"}, {libarchive_written(Written::zip, "store", {}, "grab")}), headers);
        CHECK(zip.result.outcome == unpack::Outcome::unsupported);
        CHECK(zip.result.message == password);
    }
}

TEST_CASE("unpack: the headers pass checks headers, not data: a byte changed in a file's data passes it, one in a header doesn't") {
    const auto headers = options_of(unpack::Pass::headers);
    const Dir dir("headers-flips");
    const auto rar = put_parts(dir, {"show.rar"}, rar4::write(sample_files(), 0));
    flip_at(rar[0], stored_data_at(rar[0], {sample_bin()}));
    CHECK(read_parts(rar, headers).result.outcome == unpack::Outcome::clean);
    CHECK(read_parts(rar).result.outcome == unpack::Outcome::damaged);
    const auto zip = put_parts(dir, {"s.zip"}, {libarchive_written(Written::zip, "store")});
    flip_at(zip[0], stored_data_at(zip[0], {sample_bin()}));
    CHECK(read_parts(zip, headers).result.outcome == unpack::Outcome::clean);
    CHECK(read_parts(zip).result.outcome == unpack::Outcome::damaged);
    const auto header = put_parts(dir, {"h.rar"}, rar4::write(sample_files(), 0));
    flip_at(header[0], read_bytes(header[0]).find("notes.txt") + 2);
    CHECK(read_parts(header, headers).result.outcome == unpack::Outcome::damaged);
}

TEST_CASE("unpack: the headers pass notices a missing last part, a missing first part and a part it never reads, as the data pass does") {
    const auto headers = options_of(unpack::Pass::headers);
    for (const auto naming : {rar4::Naming::old, rar4::Naming::part}) {
        CAPTURE(naming_name(naming));
        const auto bytes = rar4::write(sample_files(), 2000, naming);
        const auto names = rar4::part_names("show", bytes.size(), naming);
        {
            const Dir dir("headers-no-last");
            auto paths = put_parts(dir, names, bytes);
            fs::remove(paths.back());
            paths.pop_back();
            check_part_failure(read_parts(paths, headers), "a part is missing: " + names.back());
        }
        const Dir dir("headers-no-first");
        auto paths = put_parts(dir, names, bytes);
        fs::remove(paths.front());
        paths.erase(paths.begin());
        check_part_failure(read_parts(paths, headers), "the set's first part is missing");
    }
    {
        const Dir dir("headers-rar5-no-last");
        auto copies = copy_parts(dir, rar5_stored_set());
        fs::remove(copies.back());
        copies.pop_back();
        check_part_failure(read_parts(copies, headers), "a part is missing: rar5-stored-set.part4.rar");
    }
    {
        const Dir dir("headers-rar5-unlisted");
        auto copies = copy_parts(dir, rar5_stored_set());
        copies.pop_back();
        check_part_failure(read_parts(copies, headers), "it goes on into a file that isn't one of its parts: rar5-stored-set.part4.rar");
    }
    const Dir dir("headers-two-wholes");
    const auto whole = rar4::write(sample_files(), 0).front();
    check_part_failure(read_parts(put_parts(dir, {"film.part1.rar", "film.part2.rar"}, {whole, whole}), headers),
                       "a part was never read: film.part2.rar");
}

TEST_CASE("unpack: progress goes up to the parts' total for each kind of archive, in both passes") {
    const Dir dir("progress");
    std::vector<std::vector<fs::path>> sets;
    sets.push_back(rar4_set(dir, three_files(), 70000, rar4::Naming::part));
    sets.push_back(rar5_stored_set());
    sets.push_back({fixture("rar4-compressed.rar")});
    sets.push_back({fixture("rar5-solid.rar")});
    sets.push_back(put_parts(dir, {"d.zip"}, {libarchive_written(Written::zip, "deflate", three_files("/"))}));
    sets.push_back(put_parts(dir, {"s.7z"}, {libarchive_written(Written::seven_zip, "lzma2", three_files("/"))}));
    for (const auto& parts : sets) {
        CAPTURE(util::path_to_utf8(parts.front().filename()));
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            CAPTURE(pass == unpack::Pass::data);
            const Read read = read_parts(parts, options_of(pass));
            CHECK(read.result.outcome == unpack::Outcome::clean);
            check_progress(read, parts);
        }
    }
    // A stored RAR4 set reports as it goes, not only at its end.
    const Read read = read_parts(sets.front());
    CHECK(read.progress.size() >= sets.front().size());
}

TEST_CASE("unpack: a cancel stops a read mid-way, quickly, as cancelled and never damaged") {
    using Clock = std::chrono::steady_clock;
    const rar4::File big{.name = "big.bin", .data = unpack_sample({.size = 6000000, .seed = 21})};
    const Dir dir("cancel");
    std::vector<std::vector<fs::path>> sets;
    sets.push_back(rar4_set(dir, {big}, 2000000, rar4::Naming::part));
    sets.push_back(put_parts(dir, {"big.zip"}, {libarchive_written(Written::zip, "store", {big})}));
    sets.push_back(split_by_bytes(dir.path, "big.7z", 3, libarchive_written(Written::seven_zip, "copy", {big})));
    for (const auto& parts : sets) {
        CAPTURE(util::path_to_utf8(parts.front().filename()));
        std::atomic<bool> cancel{false};
        Clock::time_point asked{};
        const Read read = read_parts(parts, options_of(unpack::Pass::data, false, &cancel), [&](const Read&) {
            if (!cancel) asked = Clock::now();
            cancel = true;
        });
        const auto took = Clock::now() - asked;
        CHECK(read.result.outcome == unpack::Outcome::cancelled);
        CHECK(read.result.message == "the read was cancelled");
        REQUIRE(read.data.size() == 1);
        CHECK(read.data[0].size() < big.data.size());
        CHECK(took < std::chrono::seconds(2));
        // Asked before it starts: nothing is read, in either pass.
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            const std::atomic<bool> early{true};
            const Read none = read_parts(parts, options_of(pass, false, &early));
            CHECK(none.result.outcome == unpack::Outcome::cancelled);
            CHECK(none.data.empty());
        }
    }
}

TEST_CASE("unpack: what the sink's progress throws comes out of read_set, for rar and for zip") {
    const Dir dir("progress-throws");
    const unpack::Sink throwing{.entry = {}, .data = {}, .progress = [](std::uint64_t, std::uint64_t) { throw std::runtime_error("no room"); }};
    const auto zip = put_parts(dir, {"s.zip"}, {libarchive_written(Written::zip, "store")});
    for (const auto& parts : {std::vector<fs::path>{fixture("rar5-stored.rar")}, zip}) {
        CHECK_THROWS_WITH_AS(std::ignore = unpack::read_set(parts, throwing), "no room", std::runtime_error);
        check_samples(read_parts(parts));
    }
}

TEST_CASE("unpack: the RAR4 end-block rule: a part with no end marker is named, one whose end block says the wrong thing fails, unless the .sfv passed") {
    namespace d = rar4::detail;
    const auto names = rar4::part_names("show", 4, rar4::Naming::old);
    const auto bytes = rar4::write(sample_files(), 2000, rar4::Naming::old);
    REQUIRE(bytes.size() == 4);
    const std::string end_more = d::end_header(true);
    const std::string end_last = d::end_header(false);
    REQUIRE(bytes[1].ends_with(end_more));
    REQUIRE(bytes[3].ends_with(end_last));
    const auto without_end = [](const std::string& part) { return part.substr(0, part.size() - 7); };
    // Reads `parts` (names[i] for each) in both passes, without and with a passing .sfv: a failure
    // with `message`, or (a message starting with "no end marker: ") a clean read naming that part.
    const auto check_rule = [&](std::string_view what, const std::vector<std::string>& parts, std::string_view message) {
        CAPTURE(what);
        const Dir dir("end-block");
        const std::vector<std::string> given(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(parts.size()));
        const auto paths = put_parts(dir, given, parts);
        constexpr std::string_view no_end = "no end marker: ";
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            CAPTURE(pass == unpack::Pass::data);
            const Read read = read_parts(paths, options_of(pass));
            if (message.starts_with(no_end)) check_no_end(read, message.substr(no_end.size()));
            else check_part_failure(read, message);
            const Read proven = read_parts(paths, options_of(pass, true));
            CHECK(proven.result.outcome == unpack::Outcome::clean);
            CHECK(proven.result.no_end.empty());
            if (pass == unpack::Pass::data) CHECK(proven.data.front() == sample_bin());
        }
    };
    check_rule("a single archive cut where its end block starts", {without_end(rar4::write(sample_files(), 0).front())},
               "no end marker: show.rar");
    check_rule("the last part cut where its end block starts", {bytes[0], bytes[1], bytes[2], without_end(bytes[3])},
               "no end marker: show.r02");
    // notes.txt's block starts 32 bytes before its name: the last part without notes.txt at all.
    const auto notes_at = bytes[3].find("notes.txt") - 32;
    REQUIRE(bytes[3][notes_at + 2] == '\x74');
    check_rule("the last part cut where a file's block starts", {bytes[0], bytes[1], bytes[2], bytes[3].substr(0, notes_at)},
               "no end marker: show.r02");
    check_rule("a middle part without its end block", {bytes[0], without_end(bytes[1]), bytes[2], bytes[3]},
               "no end marker: show.r00");
    // Two parts without one: the first is named, and a part further on that fails the rule still fails it.
    check_rule("two parts without their end blocks", {bytes[0], without_end(bytes[1]), without_end(bytes[2]), bytes[3]},
               "no end marker: show.r00");
    check_rule("a part without its end block before one whose end block says no part follows",
               {bytes[0], without_end(bytes[1]), without_end(bytes[2]) + end_last, bytes[3]},
               "show.r01 is its archive's last part, yet more parts follow it");
    check_rule("a middle part whose end block says no part follows", {bytes[0], without_end(bytes[1]) + end_last, bytes[2], bytes[3]},
               "show.r00 is its archive's last part, yet more parts follow it");
    {
        // The last part's end block says another follows: UnRAR looks for it first.
        const Dir dir("end-block-more");
        const auto paths = put_parts(dir, names, {bytes[0], bytes[1], bytes[2], without_end(bytes[3]) + end_more});
        check_part_failure(read_parts(paths), "a part is missing: show.r03");
    }
    {
        // Blocks the walk passes over by their sizes: an unknown one with LONG_BLOCK and data, and a
        // file header with LHD_LARGE's high sizes.
        const std::string start = std::string(d::marker) + d::main_header(false, true, rar4::Naming::old);
        // Type 0x7C, flags LONG_BLOCK and SKIP_IF_UNKNOWN, HEAD_SIZE 11, ADD_SIZE 5, then 5 bytes.
        std::string unknown_head(1, '\x7C');
        d::put16(unknown_head, 0x8000U | 0x4000U);
        d::put16(unknown_head, 11);
        d::put32(unknown_head, 5);
        std::string unknown;
        d::put16(unknown, rar4::crc32(unknown_head) & 0xFFFFU);
        unknown += unknown_head + "12345";
        const rar4::File notes{.name = "notes.txt", .data = notes_txt()};
        const rar4::File sample{.name = "sample.bin", .data = sample_bin()};
        const std::string bytes_large = start + rar4_header(sample, HeaderOf{.host = 2, .attributes = 0x20, .large = true}) + unknown +
                                        rar4_header(notes, HeaderOf{.host = 2, .attributes = 0x20, .large = false}) + end_last;
        const Dir dir("end-block-walk");
        const Read read = read_parts(put_parts(dir, {"show.rar"}, {bytes_large}));
        check_samples(read);
        CHECK(read.result.opened == std::vector<bool>{true});
    }
}

TEST_CASE("unpack: the end-block rule with RAR 3.x's 20-byte end blocks (flags 0x400F, 0x400E), as WinRAR writes RAR4 volumes") {
    namespace d = rar4::detail;
    const auto names = rar4::part_names("show", 4, rar4::Naming::old);
    const auto bytes = rar4::write(sample_files(), 2000, rar4::Naming::old, rar4::End::rar3);
    REQUIRE(bytes.size() == 4);
    const auto without_end = [](const std::string& part) { return part.substr(0, part.size() - 20); };
    // The middle part's block as the writer wrote it, and the last part's: HEAD_SIZE 20, flags 0x400F and 0x400E.
    REQUIRE(bytes[1].ends_with(d::end_header_rar3(true, without_end(bytes[1]), 1)));
    REQUIRE(bytes[3].ends_with(d::end_header_rar3(false, without_end(bytes[3]), 3)));
    REQUIRE(bytes[1].substr(bytes[1].size() - 20 + 2, 5) == std::string("\x7B\x0F\x40\x14\x00", 5));
    REQUIRE(bytes[3].substr(bytes[3].size() - 20 + 2, 5) == std::string("\x7B\x0E\x40\x14\x00", 5));
    const auto read_both = [&](std::string_view what, const std::vector<std::string>& parts, std::string_view message) {
        CAPTURE(what);
        const Dir dir("end-block-rar3");
        const auto paths = put_parts(dir, names, parts);
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            CAPTURE(pass == unpack::Pass::data);
            const Read read = read_parts(paths, options_of(pass));
            if (message.empty()) {
                CHECK(read.result.outcome == unpack::Outcome::clean);
                CHECK(read.result.message.empty());
                CHECK(read.result.no_end.empty());
            } else if (message.starts_with("no end marker: ")) {
                check_no_end(read, message.substr(std::string_view("no end marker: ").size()));
            } else {
                check_part_failure(read, message);
            }
        }
    };
    read_both("whole", bytes, {});
    read_both("the last part cut where its end block starts", {bytes[0], bytes[1], bytes[2], without_end(bytes[3])},
              "no end marker: show.r02");
    read_both("a middle part whose end block says no part follows",
              {bytes[0], without_end(bytes[1]) + d::end_header_rar3(false, without_end(bytes[1]), 1), bytes[2], bytes[3]},
              "show.r00 is its archive's last part, yet more parts follow it");
}

TEST_CASE("unpack: the end-block rule walks past a file whose packed size needs LHD_LARGE's high half (a sparse 4 GiB file)") {
    // A stored file of 4 GiB and 16 bytes whose data is a hole in a sparse file: its header's
    // PACK_SIZE is 0x10 and HIGH_PACK_SIZE 1. The headers pass seeks past the data, so only the
    // walk's sum with the high half finds the end block; without it the walk lands in the zeros.
    namespace d = rar4::detail;
    constexpr std::uint64_t data_size = (std::uint64_t{1} << 32U) + 16;
    std::string body;
    d::put32(body, 0x10); // PACK_SIZE
    d::put32(body, 0x10); // UNP_SIZE
    body += '\x02';       // HOST_OS: Windows
    d::put32(body, 0);    // FILE_CRC (the headers pass doesn't read the data)
    d::put32(body, d::dos_time);
    body += '\x14'; // UNP_VER
    body += '\x30'; // METHOD: stored
    d::put16(body, 8);
    d::put32(body, 0x20);
    d::put32(body, 1); // HIGH_PACK_SIZE
    d::put32(body, 1); // HIGH_UNP_SIZE
    body += "huge.bin";
    const std::string start = std::string(d::marker) + d::main_header(false, true, rar4::Naming::old) +
                              d::block(d::Block::file, 0x8000U | 0x0100U, body);
    const std::string end = d::end_header(false);
    const Dir dir("end-block-large");
    const fs::path path = dir.path / "huge.rar";
    {
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(file != INVALID_HANDLE_VALUE);
        DWORD returned = 0;
        const bool sparse = DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr) != FALSE;
        DWORD wrote = 0;
        bool ok = sparse && WriteFile(file, start.data(), static_cast<DWORD>(start.size()), &wrote, nullptr) != FALSE;
        LARGE_INTEGER at{};
        at.QuadPart = static_cast<LONGLONG>(start.size() + data_size);
        ok = ok && SetFilePointerEx(file, at, nullptr, FILE_BEGIN) != FALSE &&
             WriteFile(file, end.data(), static_cast<DWORD>(end.size()), &wrote, nullptr) != FALSE;
        CloseHandle(file);
        if (!sparse) {
            MESSAGE("the temp folder's file system has no sparse files: the case is left out");
            return;
        }
        REQUIRE(ok);
    }
    REQUIRE(fs::file_size(path) == start.size() + data_size + end.size());
    const Read read = read_parts({path}, options_of(unpack::Pass::headers));
    CHECK(read.result.outcome == unpack::Outcome::clean);
    CHECK(read.result.message.empty());
    REQUIRE(read.entries.size() == 1);
    CHECK(read.entries[0].size == data_size);
}

TEST_CASE("unpack: the end-block rule for RAR5: a part cut where a block starts reads clean in UnRAR when there is no quick open record, and is named") {
    // rar5-stored.rar's main header has a locator whose quick open offset UnRAR follows and finds
    // cut; with that offset 0 (as WinRAR writes volumes, and as `-qo-` and other packers write),
    // UnRAR takes the cut archive as whole: bytes 0x14 to 0x17 are the offset's vint, and the main
    // header's CRC32 (at 8) covers bytes 0x0C to 0x17.
    std::string rar5 = read_bytes(fixture("rar5-stored.rar"));
    REQUIRE(rar5.substr(0x14, 4) == std::string("\xe9\xb9\x80\x00", 4));
    rar5.replace(0x14, 4, std::string("\x80\x80\x80\x00", 4));
    std::string crc;
    rar4::detail::put32(crc, rar4::crc32(std::string_view(rar5).substr(0x0C, 0x18 - 0x0C)));
    rar5.replace(8, 4, crc);
    const Dir dir("rar5-end-block");
    const auto whole = put_parts(dir, {"whole.rar"}, {rar5});
    check_samples(read_parts(whole));
    // notes.txt's block starts 7067 bytes in.
    const auto cut = put_parts(dir, {"show.rar"}, {rar5.substr(0, 7067)});
    for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
        CAPTURE(pass == unpack::Pass::data);
        const Read read = read_parts(cut, options_of(pass));
        check_no_end(read, "show.rar");
        CHECK(read.entries.size() == 1);
        const Read proven = read_parts(cut, options_of(pass, true));
        CHECK(proven.result.outcome == unpack::Outcome::clean);
        CHECK(proven.entries.size() == 1);
    }

    // The 4-part set (no quick open in its volumes): its end blocks are CRC32, 03 05 04 and the
    // end flags, 01 on every part but the last; then WinRAR's padding of zeros.
    const auto end_block = [](bool more) {
        const std::string fields = std::string("\x03\x05\x04", 3) + (more ? '\x01' : '\x00');
        std::string out;
        rar4::detail::put32(out, rar4::crc32(fields));
        return out + fields;
    };
    const Dir set_dir("rar5-end-block-set");
    const auto parts = copy_parts(set_dir, rar5_stored_set());
    std::vector<std::string> bytes;
    for (const auto& p : parts) bytes.push_back(read_bytes(p));
    REQUIRE(bytes[3].ends_with(end_block(false)));
    const auto middle_end = bytes[1].find(end_block(true));
    REQUIRE(middle_end != std::string::npos);
    const auto check_set = [&](std::string_view what, std::size_t part, const std::string& changed, std::string_view message) {
        CAPTURE(what);
        write_file(parts[part], changed);
        constexpr std::string_view no_end = "no end marker: ";
        for (const auto pass : {unpack::Pass::data, unpack::Pass::headers}) {
            CAPTURE(pass == unpack::Pass::data);
            const Read read = read_parts(parts, options_of(pass));
            if (message.starts_with(no_end)) check_no_end(read, message.substr(no_end.size()));
            else check_part_failure(read, message);
        }
        write_file(parts[part], bytes[part]);
    };
    check_set("the last part cut where its end block starts", 3, bytes[3].substr(0, bytes[3].size() - 8),
              "no end marker: rar5-stored-set.part4.rar");
    check_set("a middle part whose end block says no part follows", 1,
              bytes[1].substr(0, middle_end) + end_block(false) + bytes[1].substr(middle_end + 8),
              "rar5-stored-set.part2.rar is its archive's last part, yet more parts follow it");
    check_set("the last part's end block says another follows", 3, bytes[3].substr(0, bytes[3].size() - 8) + end_block(true),
              "a part is missing: rar5-stored-set.part5.rar");
    const Read clean = read_parts(parts);
    CHECK(clean.result.outcome == unpack::Outcome::clean);
}

TEST_CASE("unpack: the old naming whose base ends in .partN (movie.part1.rar, movie.part1.r00) is found as one set and reads clean") {
    // The main header's MHD_NEWNUMBERING is clear, so UnRAR goes on from movie.part1.rar to
    // movie.part1.r00, as unpack_set gives the set.
    const Dir dir("old-naming-partN");
    std::vector<unpack_set::Listed> listed;
    for (const std::string_view base : {"movie.part1", "movie.part2"}) {
        const auto bytes = rar4::write(sample_files(), 3000, rar4::Naming::old);
        const auto names = rar4::part_names(base, bytes.size(), rar4::Naming::old);
        put_parts(dir, names, bytes);
        for (const auto& n : names) listed.push_back(unpack_set::Listed{.path = n, .sfv_names = {}});
    }
    const auto sets = unpack_set::find(listed);
    REQUIRE(sets.size() == 2);
    for (const auto& set : sets) {
        CAPTURE(set.parts.front().name);
        CHECK(set.naming == unpack_set::Naming::rar);
        CHECK(unpack_set::problem(set).empty());
        std::vector<fs::path> parts;
        for (const auto& p : set.parts) parts.push_back(dir.path / p.name);
        const Read read = read_parts(parts);
        check_samples(read);
        CHECK(every_part_opened(read.result));
    }
}

TEST_CASE("unpack: kinds: a zip's symbolic link, and a RAR4 entry from a Unix host that is a device or a pipe") {
    SUBCASE("zip") {
        const std::unique_ptr<archive, decltype(&archive_write_free)> owner(archive_write_new(), &archive_write_free);
        archive* a = owner.get();
        REQUIRE(archive_write_set_format_zip(a) == ARCHIVE_OK);
        std::string buffer(std::size_t{64} * 1024, '\0');
        std::size_t used = 0;
        REQUIRE(archive_write_open_memory(a, buffer.data(), buffer.size(), &used) == ARCHIVE_OK);
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> e(archive_entry_new(), &archive_entry_free);
        archive_entry_set_pathname(e.get(), "link");
        archive_entry_set_filetype(e.get(), AE_IFLNK);
        archive_entry_set_perm(e.get(), 0777);
        archive_entry_set_symlink(e.get(), "target.txt");
        REQUIRE(archive_write_header(a, e.get()) == ARCHIVE_OK);
        REQUIRE(archive_write_close(a) == ARCHIVE_OK);
        buffer.resize(used);
        const Dir dir("kind-zip-link");
        const Read read = read_parts(put_parts(dir, {"l.zip"}, {buffer}), options_of(unpack::Pass::headers));
        CHECK(read.result.outcome == unpack::Outcome::clean);
        REQUIRE(read.entries.size() == 1);
        CHECK(read.entries[0].kind == unpack::Kind::link);
    }
    SUBCASE("RAR4") {
        namespace d = rar4::detail;
        const rar4::File empty{.name = "dev", .data = {}};
        const rar4::File file{.name = "file.txt", .data = "plain"};
        const std::string bytes = std::string(d::marker) + d::main_header(false, true, rar4::Naming::old) +
                                  rar4_header(empty, HeaderOf{.host = 3, .attributes = 0x21A4, .large = false}) +
                                  rar4_header(empty, HeaderOf{.host = 3, .attributes = 0x11A4, .large = false}) +
                                  rar4_header(file, HeaderOf{.host = 3, .attributes = 0x81A4, .large = false}) + d::end_header(false);
        const Dir dir("kind-rar4-unix");
        const auto paths = put_parts(dir, {"u.rar"}, {bytes});
        for (const auto pass : {unpack::Pass::headers, unpack::Pass::data}) {
            const Read read = read_parts(paths, options_of(pass));
            CHECK(read.result.outcome == unpack::Outcome::clean);
            REQUIRE(read.entries.size() == 3);
            CHECK(read.entries[0].kind == unpack::Kind::other);
            CHECK(read.entries[1].kind == unpack::Kind::other);
            CHECK(read.entries[2].kind == unpack::Kind::file);
        }
    }
}

TEST_CASE("unpack: a zip, and a 7z in three parts, in a folder past 260 characters read right through \\\\?\\ paths") {
    const Dir dir("long-path-libarchive");
    const fs::path base = fs::path(LR"(\\?\)" + fs::absolute(dir.path).wstring());
    fs::path folder = base;
    for (int i = 0; i < 6; ++i) folder /= std::string(50, static_cast<char>('a' + i));
    fs::create_directories(folder);
    REQUIRE(folder.native().size() > 300);
    check_files(read_parts(put_parts(folder, {"s.zip"}, {libarchive_written(Written::zip, "deflate", three_files("/"))})), three_files());
    const auto parts = split_by_bytes(folder, "s.7z", 3, libarchive_written(Written::seven_zip, "lzma2", three_files("/")));
    check_files(read_parts(parts), three_files());
    check_files(read_parts(parts, options_of(unpack::Pass::headers)), three_files(), unpack::Pass::headers);
    std::error_code ec;
    fs::remove_all(base / "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", ec);
    CHECK_FALSE(ec);
}

namespace {

// SHA-256 as data comes, for the oracle (OpenSSL's EVP).
class Sha256 {
public:
    Sha256() : ctx_(EVP_MD_CTX_new(), &EVP_MD_CTX_free) { EVP_DigestInit_ex(ctx_.get(), EVP_sha256(), nullptr); }
    void add(std::span<const std::byte> data) { EVP_DigestUpdate(ctx_.get(), data.data(), data.size()); }
    std::string hex() {
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int size = 0;
        EVP_DigestFinal_ex(ctx_.get(), digest.data(), &size);
        std::string out;
        for (unsigned int i = 0; i < size; ++i) out += std::format("{:02x}", digest[i]);
        EVP_DigestInit_ex(ctx_.get(), EVP_sha256(), nullptr);
        return out;
    }

private:
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx_;
};

// A set's parts in a folder: in name order, except that a .rar goes first beside .r00, .r01, ...
// (the old naming, where name order puts it last).
std::vector<fs::path> parts_in(const fs::path& folder) {
    std::vector<fs::path> parts;
    for (const auto& item : fs::directory_iterator(folder)) {
        if (item.is_regular_file()) parts.push_back(item.path());
    }
    std::ranges::sort(parts, [](const fs::path& a, const fs::path& b) { return a.filename().wstring() < b.filename().wstring(); });
    const auto lower_ext = [](const fs::path& p) {
        std::string ext = util::path_to_utf8(p.extension());
        std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return ext;
    };
    const bool old_naming = std::ranges::any_of(parts, [&](const fs::path& p) {
        const std::string ext = lower_ext(p);
        return ext.size() == 4 && ext[1] >= 'r' && ext[1] <= 'z' && std::isdigit(static_cast<unsigned char>(ext[2])) != 0 &&
               std::isdigit(static_cast<unsigned char>(ext[3])) != 0;
    });
    if (old_naming) std::ranges::stable_partition(parts, [&](const fs::path& p) { return lower_ext(p) == ".rar"; });
    return parts;
}

} // namespace

TEST_CASE("unpack: the oracle: every set in GRAB_TEST_UNPACK_DIR, each entry's name, size, SHA-256 and result") {
    // For an independent checker, who unpacks the same sets with UnRAR and 7-Zip and compares.
    // One set per subfolder, read as grab reads; one tab-separated line per entry on standard output:
    //   unpack-entry <set> <file|folder|link|other> <name> <bytes read> <SHA-256> <ok | the set's result: message>
    // then one per set:
    //   unpack-set <set> <clean|damaged|unsupported> <message> <entries>
    const auto dir = util::getenv_utf8("GRAB_TEST_UNPACK_DIR");
    if (!dir || dir->empty()) {
        MESSAGE("skipped: GRAB_TEST_UNPACK_DIR not set");
        return;
    }
    const fs::path root = util::path_from_utf8(*dir);
    REQUIRE(fs::is_directory(root));
    std::vector<fs::path> sets;
    for (const auto& item : fs::directory_iterator(root)) {
        if (item.is_directory()) sets.push_back(item.path());
    }
    std::ranges::sort(sets);
    REQUIRE_FALSE(sets.empty());
    for (const auto& set : sets) {
        const std::string set_name = util::path_to_utf8(set.filename());
        const auto parts = parts_in(set);
        struct Seen {
            unpack::Entry entry;
            std::uint64_t bytes = 0;
            std::string sha;
        };
        std::vector<Seen> seen;
        Sha256 hash;
        const auto finish = [&] {
            if (!seen.empty() && seen.back().sha.empty()) seen.back().sha = hash.hex();
        };
        const unpack::Sink sink{.entry =
                                    [&](const unpack::Entry& e) {
                                        finish();
                                        seen.push_back(Seen{.entry = e, .bytes = 0, .sha = {}});
                                    },
                                .data =
                                    [&](std::span<const std::byte> block) {
                                        seen.back().bytes += block.size();
                                        hash.add(block);
                                    },
                                .progress = {}};
        const auto result = unpack::read_set(parts, sink);
        finish();
        for (const auto& s : seen) {
            const std::string_view kind = unpack::kind_name(s.entry.kind);
            const bool failed_here = result.outcome != unpack::Outcome::clean && result.entry == s.entry.name;
            std::cout << std::format("unpack-entry\t{}\t{}\t{}\t{}\t{}\t{}\n", set_name, kind, s.entry.name, s.bytes,
                                     s.entry.kind == unpack::Kind::file ? s.sha : "-",
                                     failed_here ? std::format("{}: {}", unpack::outcome_name(result.outcome), result.message) : "ok");
        }
        const std::string message = !result.message.empty() ? result.message
                                    : result.no_end.empty() ? std::string("-")
                                                            : "no end marker: " + result.no_end;
        std::cout << std::format("unpack-set\t{}\t{}\t{}\t{}\n", set_name, unpack::outcome_name(result.outcome), message,
                                 result.entries);
    }
    std::cout.flush();
}

namespace {

// "-" for nothing, so a tab-separated line keeps its columns.
std::string or_dash(std::string_view text) {
    return text.empty() ? "-" : std::string(text);
}

std::string per_second(std::uint64_t bytes, double seconds) {
    return seconds > 0 ? std::format("{:.1f}", static_cast<double>(bytes) / seconds / 1e6) : "-";
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// A result's message for the oracles' lines: its reason, "no end marker: <part>" for a clean RAR read
// whose part has none, or "-".
std::string said(const unpack::Result& result) {
    if (!result.message.empty()) return result.message;
    return result.no_end.empty() ? std::string("-") : "no end marker: " + result.no_end;
}

std::string opened_parts(const unpack::Result& result, const std::vector<fs::path>& parts) {
    std::string out;
    for (std::size_t i = 0; i < parts.size() && i < result.opened.size(); ++i) {
        if (result.opened[i]) out += (out.empty() ? "" : "|") + util::path_to_utf8(parts[i].filename());
    }
    return or_dash(out);
}

} // namespace

TEST_CASE("unpack: the set oracle: the sets in GRAB_TEST_UNPACK_TREE, found, checked by their .sfv, their headers and their read") {
    // For an independent checker: the sets of a folder tree as grab finds them (unpack_set::find,
    // with each .sfv's names from sfv::load), then for each set that can be read its .sfv check
    // (sfv::check), its headers pass and its data read (read_set, sfv_passed when the check passed),
    // each with its time. Tab-separated lines on standard output; <set> is the first part's path in
    // the tree, '/' between folders:
    //   unpack-found <set> <naming> <parts in order, '|' between them, !name for one not there> <its .sfv files, '|' between them, or -> <ok | the problem>
    //   unpack-sfv <set> <part> <ok|differs|missing|not-listed|unreadable> <the .sfv's CRC32 or -> <the part's or -> <error or ->
    //   unpack-sfv-result <set> <passed | failed: the problem | none> <bytes> <seconds> <MB/s>
    //   unpack-header <set> <file|folder|link|other> <name> <size or ->
    //   unpack-headers-result <set> <clean|damaged|unsupported|cancelled> <message or -> <entries> <parts opened, '|' between them> <seconds> <MB/s>
    //   unpack-read-entry <set> <kind> <name> <bytes read> <SHA-256 or ->
    //   unpack-read-result <set> <outcome> <message or -> <entries> <failing entry or -> <parts opened> <seconds> <MB/s>
    // A set with a problem gets its unpack-found line only. GRAB_TEST_UNPACK_TREE_PASSES names the
    // passes to run, "sfv,headers,read" when unset (the read's time includes the SHA-256s).
    const auto dir = util::getenv_utf8("GRAB_TEST_UNPACK_TREE");
    if (!dir || dir->empty()) {
        MESSAGE("skipped: GRAB_TEST_UNPACK_TREE not set");
        return;
    }
    const std::string passes = util::getenv_utf8("GRAB_TEST_UNPACK_TREE_PASSES").value_or("sfv,headers,read");
    const auto runs = [&](std::string_view pass) { return std::ranges::contains(util::split(passes, ','), std::string(pass)); };
    const fs::path root = util::path_from_utf8(*dir);
    REQUIRE(fs::is_directory(root));
    std::vector<unpack_set::Listed> files;
    for (const auto& item : fs::recursive_directory_iterator(root)) {
        if (!item.is_regular_file()) continue;
        std::string path = util::path_to_utf8(fs::relative(item.path(), root));
        std::ranges::replace(path, '\\', '/');
        unpack_set::Listed file{.path = std::move(path), .sfv_names = {}};
        if (util::to_lower(file.path).ends_with(".sfv")) {
            if (const auto parsed = sfv::load(item.path())) {
                for (const auto& line : parsed->lines) file.sfv_names.push_back(line.name);
            }
        }
        files.push_back(std::move(file));
    }
    using Clock = std::chrono::steady_clock;
    for (const auto& set : unpack_set::find(files)) {
        const std::string id = unpack_set::path_of(set, set.parts.front());
        std::string names;
        for (const auto& p : set.parts) names += std::string(names.empty() ? "" : "|") + (p.on_disk ? "" : "!") + p.name;
        std::string sfvs;
        for (const auto& s : set.sfv) sfvs += (sfvs.empty() ? "" : "|") + s;
        const std::string problem = unpack_set::problem(set);
        std::cout << std::format("unpack-found\t{}\t{}\t{}\t{}\t{}\n", id, unpack_set::naming_name(set.naming), names, or_dash(sfvs),
                                 problem.empty() ? "ok" : problem);
        if (!problem.empty()) continue;
        const fs::path folder = root / util::path_from_utf8(set.folder);
        std::vector<fs::path> parts;
        std::uint64_t total = 0;
        for (const auto& p : set.parts) {
            parts.push_back(folder / util::path_from_utf8(p.name));
            total += fs::file_size(parts.back());
        }

        bool sfv_passed = false;
        if (runs("sfv") && set.sfv.empty()) std::cout << std::format("unpack-sfv-result\t{}\tnone\t0\t-\t-\n", id);
        if (runs("sfv") && !set.sfv.empty()) {
            std::vector<sfv::Line> lines;
            for (const auto& s : set.sfv) {
                if (auto parsed = sfv::load(folder / util::path_from_utf8(s))) lines.insert(lines.end(), parsed->lines.begin(), parsed->lines.end());
            }
            std::uint64_t bytes = 0;
            const auto start = Clock::now();
            const auto check = sfv::check(folder, set.parts, lines,
                                          sfv::Options{.cancel = nullptr, .progress = [&](std::uint64_t done, std::uint64_t) { bytes = done; }});
            const double took = seconds_since(start);
            for (const auto& p : check.parts) {
                std::cout << std::format("unpack-sfv\t{}\t{}\t{}\t{}\t{}\t{}\n", id, p.name, sfv::state_name(p.state),
                                         p.expected ? std::format("{:08x}", *p.expected) : "-", p.got ? std::format("{:08x}", *p.got) : "-",
                                         or_dash(p.error));
            }
            sfv_passed = sfv::passed(check);
            std::cout << std::format("unpack-sfv-result\t{}\t{}\t{}\t{:.3f}\t{}\n", id, sfv_passed ? "passed" : "failed: " + sfv::problem(check),
                                     bytes, took, per_second(bytes, took));
        }

        if (runs("headers")) {
            const unpack::Sink sink{.entry =
                                        [&](const unpack::Entry& e) {
                                            std::cout << std::format("unpack-header\t{}\t{}\t{}\t{}\n", id, unpack::kind_name(e.kind), e.name,
                                                                     e.size ? std::to_string(*e.size) : "-");
                                        },
                                    .data = {},
                                    .progress = {}};
            const auto start = Clock::now();
            const auto result = unpack::read_set(parts, sink, options_of(unpack::Pass::headers, sfv_passed));
            const double took = seconds_since(start);
            std::cout << std::format("unpack-headers-result\t{}\t{}\t{}\t{}\t{}\t{:.3f}\t{}\n", id, unpack::outcome_name(result.outcome),
                                     said(result), result.entries, opened_parts(result, parts), took, per_second(total, took));
        }

        if (runs("read")) {
            struct Seen {
                unpack::Entry entry;
                std::uint64_t bytes = 0;
                std::string sha;
            };
            std::vector<Seen> seen;
            Sha256 hash;
            const auto finish = [&] {
                if (!seen.empty() && seen.back().sha.empty()) seen.back().sha = hash.hex();
            };
            const unpack::Sink sink{.entry =
                                        [&](const unpack::Entry& e) {
                                            finish();
                                            seen.push_back(Seen{.entry = e, .bytes = 0, .sha = {}});
                                        },
                                    .data =
                                        [&](std::span<const std::byte> block) {
                                            seen.back().bytes += block.size();
                                            hash.add(block);
                                        },
                                    .progress = {}};
            const auto start = Clock::now();
            const auto result = unpack::read_set(parts, sink, options_of(unpack::Pass::data, sfv_passed));
            const double took = seconds_since(start);
            finish();
            for (const auto& s : seen) {
                std::cout << std::format("unpack-read-entry\t{}\t{}\t{}\t{}\t{}\n", id, unpack::kind_name(s.entry.kind), s.entry.name, s.bytes,
                                         s.entry.kind == unpack::Kind::file ? s.sha : "-");
            }
            std::cout << std::format("unpack-read-result\t{}\t{}\t{}\t{}\t{}\t{}\t{:.3f}\t{}\n", id, unpack::outcome_name(result.outcome),
                                     said(result), result.entries, or_dash(result.entry), opened_parts(result, parts), took,
                                     per_second(total, took));
        }
    }
    std::cout.flush();
}
