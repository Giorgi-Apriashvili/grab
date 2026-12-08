// The read (src/unpack.cpp; AFTER-DOWNLOAD.md 3.4): rar through RARLAB's UnRAR library, zip and 7z
// through libarchive. For each kind of archive grab unpacks, a clean read gives the right bytes, and
// one byte changed in the data makes the read fail; a set with a part missing, a part too many or a
// password fails too, each with its reason. Stored RAR4 comes from tests/rar4_writer.hpp, zip and 7z
// from libarchive's own writer, the rest from tests/data/unpack (its README.md says how each was
// made).
//
// The oracle case, for an independent check of grab's read against UnRAR and 7-Zip: with
// GRAB_TEST_UNPACK_DIR set, it reads every set in that folder, one set per subfolder, and prints a
// line per entry (the last case below).

#include "rar4_writer.hpp"
#include "unpack.hpp"
#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <doctest/doctest.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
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
#include <vector>

using namespace grab;
namespace fs = std::filesystem;
namespace rar4 = grab::test::rar4;

namespace {

// The words a read fails with (src/unpack.cpp).
constexpr std::string_view bad_checksum = "a checksum doesn't match: its data is damaged";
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

// What a read handed on: each entry, and each file's bytes.
struct Read {
    unpack::Result result;
    std::vector<unpack::Entry> entries;
    std::vector<std::string> data; // one per entry, empty for folders and links
};

Read read_parts(const std::vector<fs::path>& parts) {
    Read read;
    const unpack::Sink sink{.entry =
                                [&read](const unpack::Entry& e) {
                                    read.entries.push_back(e);
                                    read.data.emplace_back();
                                },
                            .data =
                                [&read](std::span<const std::byte> block) {
                                    read.data.back().append(reinterpret_cast<const char*>(block.data()), block.size());
                                }};
    read.result = unpack::read_set(parts, sink);
    return read;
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
    CHECK(read.entries[1].kind == unpack::Kind::other);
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
            CHECK(read.result.message == "UnRAR found nothing in it: its headers are damaged");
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
    const unpack::Sink throwing{.entry = {}, .data = [](std::span<const std::byte>) { throw std::runtime_error("sink full"); }};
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
    const unpack::Sink nothing{.entry = {}, .data = {}};
    CHECK(unpack::read_set({}, nothing).outcome == unpack::Outcome::damaged);
    const Dir dir("missing");
    const auto r = unpack::read_set(std::vector<fs::path>{dir.path / "gone.rar"}, nothing);
    CHECK(r.outcome == unpack::Outcome::damaged);
    CHECK(r.message == "a part is missing: gone.rar");
    CHECK(unpack::outcome_name(unpack::Outcome::clean) == "clean");
    CHECK(unpack::outcome_name(unpack::Outcome::damaged) == "damaged");
    CHECK(unpack::outcome_name(unpack::Outcome::unsupported) == "unsupported");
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

TEST_CASE("unpack: a RAR cut short fails, in a block's header, or in RAR5 exactly between two blocks; a RAR4 cut between two blocks reads clean") {
    // RAR5: UnRAR's library opens neither cut; the look-ahead past the first file meets the cut and
    // leaves UnRAR's warning state, ERAR_UNKNOWN. RAR4 cut in a header: the first file's checksum
    // check fails. RAR4 cut exactly where a block starts: UnRAR's library sees an archive that ends
    // there, as an archive without its end block does, so only the .sfv and Verify can catch it
    // (AFTER-DOWNLOAD.md 3.24). UnRAR.exe 7.20 says "Unexpected end of archive" for every one.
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
    const Read read = read_parts(put_parts(dir, {"show.rar"}, {rar4.substr(0, rar4_block)}));
    CHECK(read.result.outcome == unpack::Outcome::clean);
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
    //   unpack-entry <set> <file|folder|other> <name> <bytes read> <SHA-256> <ok | the set's result: message>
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
                                    }};
        const auto result = unpack::read_set(parts, sink);
        finish();
        for (const auto& s : seen) {
            const std::string_view kind = s.entry.kind == unpack::Kind::file ? "file" : s.entry.kind == unpack::Kind::folder ? "folder" : "other";
            const bool failed_here = result.outcome != unpack::Outcome::clean && result.entry == s.entry.name;
            std::cout << std::format("unpack-entry\t{}\t{}\t{}\t{}\t{}\t{}\n", set_name, kind, s.entry.name, s.bytes,
                                     s.entry.kind == unpack::Kind::file ? s.sha : "-",
                                     failed_here ? std::format("{}: {}", unpack::outcome_name(result.outcome), result.message) : "ok");
        }
        std::cout << std::format("unpack-set\t{}\t{}\t{}\t{}\n", set_name, unpack::outcome_name(result.outcome),
                                 result.message.empty() ? "-" : result.message, result.entries);
    }
    std::cout.flush();
}
