#include "space.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#else
#include <cstdlib>
#endif

using namespace grab;

#ifndef NDEBUG
namespace {

void set_env(const char* name, const char* value) {
#ifdef _WIN32
    SetEnvironmentVariableA(name, value);
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

} // namespace
#endif

TEST_CASE("whether a download fits, with what is queued on the drive") {
    CHECK(space::fits(10, 0, 10));
    CHECK(space::fits(4, 6, 10));
    CHECK_FALSE(space::fits(4, 7, 10));
    CHECK_FALSE(space::fits(11, 0, 10));
    CHECK(space::fits(0, 0, 0));
    CHECK_FALSE(space::fits(UINT64_MAX, 1, UINT64_MAX)); // no overflow
    CHECK(space::shortage("E:", 48ULL << 30, 31ULL << 30) == "not enough free space on E: (48.0 GiB needed, 31.0 GiB free)");
}

TEST_CASE("the drive of a folder that may not exist yet") {
    const auto base = std::filesystem::temp_directory_path() / "grab-test-space";
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const auto missing = base / "not" / "made" / "yet";
    CHECK(space::drive_of(missing) == space::drive_of(base)); // from the nearest folder there is
    CHECK(space::free_bytes(missing).has_value());
    // Anything else writing to the drive (other test processes, a build) changes its free space
    // between two reads: the same drive's numbers agree on some pair of reads close together.
    bool same = false;
    for (int i = 0; i < 1000 && !same; ++i) same = space::free_bytes(missing) == space::free_bytes(base);
    CHECK(same);
#ifdef _WIN32
    CHECK(space::drive_of(std::filesystem::path(L"C:\\Windows\\no\\such\\folder")) == "C:");
#endif
#ifndef NDEBUG
    // Debug builds: a full drive to test against, without filling one.
    set_env("GRAB_TEST_FREE_BYTES", "1234");
    CHECK(space::free_bytes(base) == 1234);
    set_env("GRAB_TEST_FREE_BYTES", "lots");
    CHECK(space::free_bytes(base) != 1234); // not a number: ignored
    set_env("GRAB_TEST_FREE_BYTES", nullptr);
#endif
    std::filesystem::remove_all(base);
}

TEST_CASE("what a file still needs on disk") {
    const auto base = std::filesystem::temp_directory_path() / "grab-test-space-needed";
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const auto target = base / "a.mkv";
    CHECK(space::still_needed(target, "/a.mkv", 100) == 100); // nothing there
    {
        std::ofstream out(target, std::ios::binary);
        out << std::string(100, 'x');
    }
    CHECK(space::still_needed(target, "/a.mkv", 100) == 0);   // a complete copy
    CHECK(space::still_needed(target, "/a.mkv", 500) == 500); // another file of that name: fetched again
    std::filesystem::remove_all(base);
}

TEST_CASE("free space per drive: a Download's picks summed on each drive they go to, with what is queued there; only short drives") {
    // Two drives of a made-up disk (SAVETO.md 3.7: with save-to rules one Download can go to
    // several), told by the folder's first letter; F: can't be asked. Each folder's drive is asked once.
    int asked = 0;
    const space::Disk disk{.drive_of =
                               [&](const std::filesystem::path& p) {
                                   ++asked;
                                   return std::string(1, static_cast<char>(p.native()[0])) + ":";
                               },
                           .free_bytes = [](const std::filesystem::path& p) -> std::optional<std::uint64_t> {
                               switch (p.native()[0]) {
                               case 'E':
                               case 'e': return 100;
                               case 'D': return 1000;
                               default: return std::nullopt;
                               }
                           }};
    using Need = space::Need;
    // E: 60 + 30 needed, 20 queued there: 110 > 100, short. D: 500 + 400 queued fits in 1000.
    const std::vector<Need> needs{Need{.folder = "E:\\Series\\S03", .bytes = 60, .partial = false},
                                  Need{.folder = "D:\\Downloads", .bytes = 500, .partial = false},
                                  Need{.folder = "e:\\series\\s03", .bytes = 30, .partial = true}};
    const std::vector<Need> queued{Need{.folder = "E:\\Other", .bytes = 20, .partial = false},
                                   Need{.folder = "D:\\x", .bytes = 400, .partial = false},
                                   Need{.folder = "C:\\x", .bytes = 1'000'000, .partial = false}};
    const auto with_queued = [&](const std::vector<Need>& picks) { return space::short_drives({.picks = picks, .queued = queued}, disk); };
    auto shorts = with_queued(needs);
    CHECK(shorts == std::vector<space::Short>{{.drive = "E:", .need = 90, .queued = 20, .free = 100, .partial = true}});
    CHECK(asked == 5); // E:\Series\S03 asked once for both spellings, then D:, and the queued folders
    // Both short: each reported, in the order first needed.
    std::vector<Need> all = needs;
    all.push_back(Need{.folder = "D:\\x", .bytes = 700, .partial = false});
    shorts = with_queued(all);
    REQUIRE(shorts.size() == 2);
    CHECK(shorts[0].drive == "E:");
    CHECK(shorts[1] == space::Short{.drive = "D:", .need = 1200, .queued = 400, .free = 1000, .partial = false});
    // Nothing needed on a drive, or its free space unknown: not short.
    CHECK(with_queued({Need{.folder = "E:\\x", .bytes = 0, .partial = true}}).empty());
    CHECK(with_queued({Need{.folder = "F:\\x", .bytes = 1'000'000'000, .partial = false}}).empty());
    CHECK(with_queued({Need{.folder = "E:\\x", .bytes = 80, .partial = false}}).empty());
    CHECK(with_queued({Need{.folder = "E:\\x", .bytes = 81, .partial = false}}).size() == 1);
    // Nothing queued: what the picks need alone.
    CHECK(space::short_drives({.picks = all, .queued = {}}, disk).size() == 1);
}

#ifndef NDEBUG
TEST_CASE("debug builds: GRAB_TEST_FREE_BYTES caps one drive's free space, or every drive's") {
    const auto base = std::filesystem::temp_directory_path() / "grab-test-space-caps";
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base);
    const std::string drive = space::drive_of(base);
    set_env("GRAB_TEST_FREE_BYTES", std::format("Q:=5; {} = 777", util::to_lower(drive)).c_str());
    CHECK(space::free_bytes(base) == 777);
    set_env("GRAB_TEST_FREE_BYTES", "Q:=5");
    CHECK(space::free_bytes(base) != 5); // another drive's cap
    set_env("GRAB_TEST_FREE_BYTES", std::format("{}=lots", drive).c_str());
    CHECK(space::free_bytes(base) > 0); // not a number: ignored
    set_env("GRAB_TEST_FREE_BYTES", "4321");
    CHECK(space::free_bytes(base) == 4321);
    set_env("GRAB_TEST_FREE_BYTES", nullptr);
    std::filesystem::remove_all(base);
}
#endif
