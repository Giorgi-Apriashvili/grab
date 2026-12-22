#include "file_list.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (SetEnvironmentVariableW, GetDateFormatEx)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace grab;

#ifdef _WIN32
TEST_CASE("a profile folder with non-ASCII letters stays itself (G140)") {
    const auto saved = util::getenv_utf8("LOCALAPPDATA");
    const std::wstring local = L"C:\\Users\\\u10D2\u10D8\u10DD\u10E0\u10D2\u10D8\\AppData\\Local"; // გიორგი
    SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str());
    // Not C:\Users\áƒ’áƒ˜... (the UTF-8 bytes read as Windows-1252), where the window's browser
    // profile couldn't be created.
    CHECK(util::local_data_home() == std::filesystem::path(local));
    CHECK(file_list::default_dir() == std::filesystem::path(local) / L"grab" / L"lists");
    SetEnvironmentVariableW(L"LOCALAPPDATA", saved ? util::to_wide(*saved).c_str() : nullptr);
}
#endif

TEST_CASE("what a person typed is trimmed of every white space a page or a document gives along (ADD-SERVER.md 5.2)") {
    CHECK(util::trim_typed("  box \t\r\n") == "box");
    CHECK(util::trim_typed("\u00A0 box.example\u00A0\t") == "box.example");
    CHECK(util::trim_typed("\uFEFF\u2003\u3000u1\u2028\u202F") == "u1");
    CHECK(util::trim_typed("a\u00A0b") == "a\u00A0b"); // inside: named, never dropped
    CHECK(util::trim_typed("\u200Bbox") == "\u200Bbox"); // not a space
    CHECK(util::trim_typed("\u00E9") == "\u00E9");
    CHECK(util::trim_typed("\u00A0\u00A0").empty());
    CHECK(util::trim_typed("").empty());
}

TEST_CASE("trim strips spaces, tabs and CR") {
    CHECK(util::trim("  abc \t\r\n") == "abc");
    CHECK(util::trim("") == "");
    CHECK(util::trim("   ") == "");
    CHECK(util::trim("x") == "x");
}

TEST_CASE("split trims items and drops empties") {
    const auto v = util::split(" /home/alice , /srv,, /opt ", ',');
    REQUIRE(v.size() == 3);
    CHECK(v[0] == "/home/alice");
    CHECK(v[1] == "/srv");
    CHECK(v[2] == "/opt");
    CHECK(util::split("", ',').empty());
    CHECK(util::split("   ", ',').empty());
}

TEST_CASE("split_args behaves like a shell for flag strings") {
    const auto v = util::split_args("-P  --sftp-chunk-size 255Ki   --exclude \"a b\" --x='c d'");
    REQUIRE(v.size() == 6);
    CHECK(v[0] == "-P");
    CHECK(v[1] == "--sftp-chunk-size");
    CHECK(v[2] == "255Ki");
    CHECK(v[3] == "--exclude");
    CHECK(v[4] == "a b");
    CHECK(v[5] == "--x=c d");
    CHECK(util::split_args("").empty());
    CHECK(util::split_args("   ").empty());
    CHECK(util::split_args("''").size() == 1);
}

TEST_CASE("join") {
    CHECK(util::join({}, ", ").empty());
    CHECK(util::join({"a"}, ", ") == "a");
    CHECK(util::join({"a", "b", "c"}, ", ") == "a, b, c");
}

TEST_CASE("Unix times as find and rclone print them") {
    CHECK(util::parse_unix_time("1697354553") == 1697354553);
    CHECK(util::parse_unix_time("1697354553.1234567000") == 1697354553); // find's %T@
    CHECK(util::parse_unix_time("0") == 0);
    CHECK(util::parse_unix_time("0.5") == 0);
    CHECK(util::parse_unix_time("-62135596800") == -62135596800); // rclone's unknown time
    CHECK(util::parse_unix_time("-1.5") == -1);
    constexpr const char* bad[] = {"",   "-",  ".5",  "5.",  "1.2.3", "+5",    " 5",
                                   "5 ", "12a", "1e9", "0x10", "7.5x", "99999999999999999999"};
    for (const char* text : bad) {
        CAPTURE(text);
        CHECK_FALSE(util::parse_unix_time(text).has_value());
    }
    // A listed time of 0 or before is unknown.
    CHECK(util::known_time(1) == 1);
    CHECK_FALSE(util::known_time(0).has_value());
    CHECK_FALSE(util::known_time(-62135596800).has_value());
    CHECK_FALSE(util::known_time(std::nullopt).has_value());
}

TEST_CASE("RFC 3339 times") {
    constexpr std::int64_t sec = 1'000'000'000;
    CHECK(util::parse_rfc3339("1970-01-01T00:00:00Z") == 0);
    CHECK(util::parse_rfc3339("2000-01-01T00:00:00Z") == std::int64_t{946684800} * sec);
    CHECK(util::parse_rfc3339("2000-01-01T01:00:00+01:00") == std::int64_t{946684800} * sec);
    CHECK(util::parse_rfc3339("2000-01-01T00:00:00.5Z") == std::int64_t{946684800} * sec + 500'000'000);
    CHECK_FALSE(util::parse_rfc3339("2000-01-01 garbage").has_value());
    CHECK_FALSE(util::parse_rfc3339("2000-01-01T00:00:00").has_value()); // no zone
    CHECK_FALSE(util::parse_rfc3339("2000-13-01T00:00:00Z").has_value());

    // 64 bits of nanoseconds reach from 1677 to 2262: the whole years between, any offset.
    CHECK(util::parse_rfc3339("1678-01-01T00:00:00Z") == std::int64_t{-9214560000} * sec);
    CHECK(util::parse_rfc3339("1678-01-01T00:00:00+23:59").has_value());
    CHECK(util::parse_rfc3339("2261-12-31T23:59:59.999999999-23:59").has_value());
    CHECK_FALSE(util::parse_rfc3339("1677-12-31T23:59:59Z").has_value());
    CHECK_FALSE(util::parse_rfc3339("2262-01-01T00:00:00Z").has_value());
    CHECK_FALSE(util::parse_rfc3339("0001-01-01T00:00:00Z").has_value());
    CHECK_FALSE(util::parse_rfc3339("9999-12-31T23:59:59Z").has_value());

    // In seconds, any year; the fraction is dropped.
    CHECK(util::parse_rfc3339_seconds("2023-10-15T11:22:33.987654321+02:00") == 1697361753);
    CHECK(util::parse_rfc3339_seconds("2023-10-15T09:22:33Z") == 1697361753);
    CHECK(util::parse_rfc3339_seconds("0001-01-01T00:00:00Z") == -62135596800);
    CHECK(util::parse_rfc3339_seconds("9999-12-31T23:59:59Z") == 253402300799);
    CHECK_FALSE(util::parse_rfc3339_seconds("yesterday").has_value());
    CHECK_FALSE(util::parse_rfc3339_seconds("").has_value());
}

TEST_CASE("a date in local time") {
    // 2023-10-15 05:00 UTC is the 14th or the 15th in every time zone (UTC-12 to UTC+14).
    const auto date = util::local_date(1697346000);
    CAPTURE(date);
    CHECK((date == "2023-10-14" || date == "2023-10-15"));
}

namespace {

// The process's size and date styles put back after a test: the others read grab's own.
struct StylesKept {
    util::SizeStyle size = util::size_style();
    util::DateStyle date = util::date_style();
    StylesKept() = default;
    StylesKept(const StylesKept&) = delete;
    StylesKept& operator=(const StylesKept&) = delete;
    ~StylesKept() {
        util::set_size_style(size);
        util::set_date_style(date);
    }
};

} // namespace

TEST_CASE("sizes in KiB (grab's own), KB like File Explorer, or decimal kB; the window's style for the process") {
    using util::SizeStyle;
    const StylesKept kept;
    // Never set: grab's own, which the grab command keeps.
    CHECK(util::size_style() == SizeStyle::iec);
    CHECK(util::format_size(1572864) == "1.5 MiB");
    struct Case {
        std::uint64_t bytes;
        const char* iec;
        const char* explorer;
        const char* si;
    };
    for (const auto& c : std::array<Case, 14>{{
             {.bytes = 0, .iec = "0 B", .explorer = "0 B", .si = "0 B"},
             {.bytes = 999, .iec = "999 B", .explorer = "999 B", .si = "999 B"},
             {.bytes = 1000, .iec = "1000 B", .explorer = "1000 B", .si = "1.0 kB"},
             {.bytes = 1023, .iec = "1023 B", .explorer = "1023 B", .si = "1.0 kB"},
             {.bytes = 1024, .iec = "1.0 KiB", .explorer = "1.0 KB", .si = "1.0 kB"},
             {.bytes = 1536, .iec = "1.5 KiB", .explorer = "1.5 KB", .si = "1.5 kB"},
             {.bytes = 999949, .iec = "976.5 KiB", .explorer = "976.5 KB", .si = "999.9 kB"},
             {.bytes = 999999, .iec = "976.6 KiB", .explorer = "976.6 KB", .si = "1.0 MB"},       // 999.999 kB would read "1000.0 kB"
             {.bytes = 1048575, .iec = "1.0 MiB", .explorer = "1.0 MB", .si = "1.0 MB"},          // not "1024.0 KiB"
             {.bytes = 1572864, .iec = "1.5 MiB", .explorer = "1.5 MB", .si = "1.6 MB"},          // 1.5 MiB, Settings' example
             {.bytes = 1048523571, .iec = "999.9 MiB", .explorer = "999.9 MB", .si = "1.0 GB"},  // 999.95 MiB
             {.bytes = 1073636966, .iec = "1023.9 MiB", .explorer = "1023.9 MB", .si = "1.1 GB"},
             {.bytes = 1073741823, .iec = "1.0 GiB", .explorer = "1.0 GB", .si = "1.1 GB"},       // 1 GiB less a byte
             {.bytes = 13367823676ULL, .iec = "12.4 GiB", .explorer = "12.4 GB", .si = "13.4 GB"},
         }}) {
        CAPTURE(c.bytes);
        CHECK(util::format_size(c.bytes, SizeStyle::iec) == c.iec);
        CHECK(util::format_size(c.bytes, SizeStyle::explorer) == c.explorer);
        CHECK(util::format_size(c.bytes, SizeStyle::si) == c.si);
    }
    // The largest unit holds whatever is past it.
    CHECK(util::format_size(1ULL << 60, SizeStyle::iec) == "1024.0 PiB");
    CHECK(util::format_size(2000000000000000000ULL, SizeStyle::si) == "2000.0 PB");
    // The window sets the process's style: every host text it shows follows.
    util::set_size_style(SizeStyle::si);
    CHECK(util::size_style() == SizeStyle::si);
    CHECK(util::format_size(1572864) == "1.6 MB");
    util::set_size_style(SizeStyle::explorer);
    CHECK(util::format_size(1572864) == "1.5 MB");
}

TEST_CASE("a day in ISO (grab's own) or in the user's short date from Windows' regional format") {
    using util::DateStyle;
    const StylesKept kept;
    const std::int64_t t = 1697346000;
    const auto t_t = static_cast<std::time_t>(t);
    std::tm tm{};
#ifdef _WIN32
    REQUIRE(localtime_s(&tm, &t_t) == 0);
#else
    REQUIRE(localtime_r(&t_t, &tm) != nullptr);
#endif
    const auto iso = std::format("{:04}-{:02}-{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    CHECK(util::date_style() == DateStyle::iso);
    CHECK(util::local_date(t) == iso);
    CHECK(util::local_date(t, DateStyle::iso) == iso);
#ifdef _WIN32
    // What Windows writes for the same day with the user's short date, whatever it is here.
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(tm.tm_year + 1900);
    st.wMonth = static_cast<WORD>(tm.tm_mon + 1);
    st.wDayOfWeek = static_cast<WORD>(tm.tm_wday);
    st.wDay = static_cast<WORD>(tm.tm_mday);
    std::array<wchar_t, 128> text{};
    REQUIRE(GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, text.data(),
                            static_cast<int>(text.size()), nullptr) > 0);
    const auto windows = util::to_utf8(text.data());
    CAPTURE(windows);
    CHECK(util::local_date(t, DateStyle::windows) == windows);
    util::set_date_style(DateStyle::windows);
    CHECK(util::local_date(t) == windows);
#else
    CHECK(util::local_date(t, DateStyle::windows) == iso); // Windows' format only
#endif
    CHECK(util::local_date(t, DateStyle::iso) == iso);
}

TEST_CASE("path round-trips through UTF-8") {
    const std::string s = "E:/Backup/Ünïcödé";
    CHECK(util::path_to_utf8(util::path_from_utf8(s)) == s);
}

TEST_CASE("data protected for the current user comes back only with the same purpose") {
    const std::string secret = "names of private files";
    const auto sealed = util::protect_for_user(secret, "grab test");
    REQUIRE(sealed.has_value());
    CHECK(util::unprotect_for_user(*sealed, "grab test") == secret);
#ifdef _WIN32
    CHECK(sealed->find("private") == std::string::npos);
    CHECK_FALSE(util::unprotect_for_user(*sealed, "something else").has_value());
    CHECK_FALSE(util::unprotect_for_user("not protected at all", "grab test").has_value());
    CHECK(util::unprotect_for_user(*util::protect_for_user("", "p"), "p") == std::string{});
#endif
}

TEST_CASE("a new file is written only where nothing is") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-new-file";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "sub");
    CHECK(util::write_new_file(dir / "a.txt", "one"));
    CHECK(util::read_file(dir / "a.txt").value_or("") == "one");
    CHECK_FALSE(util::write_new_file(dir / "a.txt", "two")); // there already: left alone
    CHECK(util::read_file(dir / "a.txt").value_or("") == "one");
    CHECK_FALSE(util::write_new_file(dir / "sub", "x")); // a folder
    CHECK(util::write_new_file(dir / "empty.txt", ""));
    CHECK(std::filesystem::file_size(dir / "empty.txt") == 0);
    std::filesystem::remove_all(dir);
}

#ifdef _WIN32
TEST_CASE("a log still open (its writer still runs) isn't deleted; a closed one is") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-remove-if-unused";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto log = dir / "grab-update-1234.log";
    REQUIRE(util::write_new_file(log, "running the installer silently...\n"));
    // Open as `grab update`'s stdout is: written, shared with readers, writers and deleters.
    HANDLE writer = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(writer != INVALID_HANDLE_VALUE);
    CHECK_FALSE(util::remove_if_unused(log));
    CHECK(std::filesystem::exists(log));
    // Only read (the window following it) holds it too.
    CloseHandle(writer);
    HANDLE reader = CreateFileW(log.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(reader != INVALID_HANDLE_VALUE);
    CHECK_FALSE(util::remove_if_unused(log));
    CloseHandle(reader);
    CHECK(util::remove_if_unused(log));
    CHECK_FALSE(std::filesystem::exists(log));
    CHECK_FALSE(util::remove_if_unused(log)); // gone already
    std::filesystem::remove_all(dir);
}
#endif

namespace {

std::filesystem::path fresh_dir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

// The files in `dir` (names only), to see that nothing was left beside the target.
std::vector<std::string> names_in(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    for (const auto& e : std::filesystem::directory_iterator(dir)) out.push_back(util::path_to_utf8(e.path().filename()));
    std::ranges::sort(out);
    return out;
}

} // namespace

TEST_CASE("two writers of one file never mix, and leave nothing beside it (G11)") {
    const auto dir = fresh_dir("grab-test-atomic");
    const auto file = dir / "grab.conf";
    const std::string a(3000, 'a');
    const std::string b(2000, 'b');
    int mixed = 0;
    int failed = 0;
    for (int round = 0; round < 100; ++round) {
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        bool wrote_a = false;
        bool wrote_b = false;
        auto writer = [&](const std::string& text, bool& wrote) {
            ++ready;
            while (!go) {
            }
            wrote = util::write_file_atomic(file, text).has_value();
        };
        std::thread one(writer, std::cref(a), std::ref(wrote_a));
        std::thread two(writer, std::cref(b), std::ref(wrote_b));
        while (ready < 2) {
        }
        go = true;
        one.join();
        two.join();
        const auto got = util::read_file(file).value_or("");
        if (got != a && got != b) ++mixed;
        if (!wrote_a || !wrote_b) ++failed;
    }
    CHECK(mixed == 0);
    CHECK(failed == 0);
    CHECK(names_in(dir) == std::vector<std::string>{"grab.conf"});
    std::filesystem::remove_all(dir);
}

TEST_CASE("a failed write says why and leaves the file as it was") {
    const auto dir = fresh_dir("grab-test-atomic-fail");
    REQUIRE(util::write_file_atomic(dir / "blocker", "a file where a folder should be"));
    const auto written = util::write_file_atomic(dir / "blocker" / "grab.conf", "x");
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().starts_with("cannot write "));
    CHECK(written.error().size() > std::string("cannot write ").size() + util::path_to_utf8(dir).size() + 20);
    CHECK(names_in(dir) == std::vector<std::string>{"blocker"});
    std::filesystem::remove_all(dir);
}

TEST_CASE("missing, unreadable and readable files are told apart") {
    const auto dir = fresh_dir("grab-test-read");
    const auto missing = util::read_file_if_exists(dir / "none");
    REQUIRE(missing.has_value());
    CHECK_FALSE(missing->has_value());
    CHECK_FALSE(util::read_file(dir / "none").has_value());
    const auto no_folder = util::read_file_if_exists(dir / "no-folder" / "none");
    CHECK((no_folder.has_value() && !no_folder->has_value()));
    REQUIRE(util::write_file_atomic(dir / "empty", ""));
    const auto empty = util::read_file_if_exists(dir / "empty");
    CHECK((empty.has_value() && *empty == std::optional<std::string>("")));
    CHECK_FALSE(util::read_file_if_exists(dir).has_value()); // a folder: unreadable, not missing
    std::filesystem::remove_all(dir);
}

#ifdef _WIN32
TEST_CASE("a read that fails part-way is an error, not a shorter file (G216)") {
    const auto dir = fresh_dir("grab-test-read-tail");
    const auto file = dir / "known_hosts";
    REQUIRE(util::write_file_atomic(file, std::string(10000, 'k')));
    // Another program holds a lock on the tail.
    const HANDLE other = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(other != INVALID_HANDLE_VALUE);
    OVERLAPPED at{};
    at.Offset = 6000;
    REQUIRE(LockFileEx(other, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 100000, 0, &at));
    const auto read = util::read_file(file);
    CHECK_FALSE(read.has_value());
    if (!read) CHECK(read.error().starts_with("cannot read "));
    UnlockFileEx(other, 0, 100000, 0, &at);
    CloseHandle(other);
    CHECK(util::read_file(file).value_or("").size() == 10000);
    std::filesystem::remove_all(dir);
}

TEST_CASE("a file being read can still be replaced, and another program's hold is waited out (G216)") {
    const auto dir = fresh_dir("grab-test-replace-open");
    const auto file = dir / "grab.conf";
    REQUIRE(util::write_file_atomic(file, "old"));
    // A reader that shares delete, as read_file opens files: the replace goes ahead at once.
    HANDLE reader = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(reader != INVALID_HANDLE_VALUE);
    CHECK(util::write_file_atomic(file, "new").has_value());
    CloseHandle(reader);
    CHECK(util::read_file(file).value_or("") == "new");

    // Another program that doesn't share delete, and lets go a moment later.
    reader = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(reader != INVALID_HANDLE_VALUE);
    std::thread let_go([reader] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CloseHandle(reader);
    });
    CHECK(util::write_file_atomic(file, "newer").has_value());
    let_go.join();
    CHECK(util::read_file(file).value_or("") == "newer");

    // One that never lets go: the write fails, the file stays as it was, nothing is left beside it.
    reader = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(reader != INVALID_HANDLE_VALUE);
    CHECK_FALSE(util::write_file_atomic(file, "lost").has_value());
    CloseHandle(reader);
    CHECK(util::read_file(file).value_or("") == "newer");
    CHECK(names_in(dir) == std::vector<std::string>{"grab.conf"});
    std::filesystem::remove_all(dir);
}
#endif

TEST_CASE("a file being replaced is never held against who reads it: the old text or the new one") {
    // Two grabs saving servers at once: one reads the passwords for its login while the other writes them.
    const auto dir = fresh_dir("grab-test-replace-read");
    const auto file = dir / "passwords";
    const std::string old_text(500, 'o');
    const std::string new_text(700, 'n');
    REQUIRE(util::write_file_atomic(file, old_text));
    std::atomic<bool> done{false};
    int wrong = 0;
    std::string why;
    std::thread reader([&] {
        while (!done) {
            const auto got = util::read_file_if_exists(file);
            // (Once in tens of thousands of replaces Windows itself finds neither file: not counted.)
            if (got && (!*got || **got == old_text || **got == new_text)) continue;
            ++wrong;
            why = got ? "a mix" : got.error();
        }
    });
    int written = 0;
    for (int i = 0; i < 1500; ++i) written += util::write_file_atomic(file, i % 2 == 0 ? new_text : old_text) ? 1 : 0;
    done = true;
    reader.join();
    CHECK(written == 1500);
    CHECK_MESSAGE(wrong == 0, why);
    std::filesystem::remove_all(dir);
}

TEST_CASE("a file moved aside keeps its text and never replaces another") {
    const auto dir = fresh_dir("grab-test-aside");
    const auto file = dir / "queue.json";
    REQUIRE(util::write_file_atomic(file, "one"));
    const auto first = util::move_aside(file, "bad");
    REQUIRE(first.has_value());
    CHECK(util::path_to_utf8(first->filename()).starts_with("queue.json.bad-"));
    CHECK_FALSE(std::filesystem::exists(file));
    REQUIRE(util::write_file_atomic(file, "two"));
    const auto second = util::move_aside(file, "bad"); // most likely the same second
    REQUIRE(second.has_value());
    CHECK(*second != *first);
    CHECK(util::read_file(*first).value_or("") == "one");
    CHECK(util::read_file(*second).value_or("") == "two");
    CHECK_FALSE(util::move_aside(file, "bad").has_value()); // gone already
    std::filesystem::remove_all(dir);
}

TEST_CASE("a file lock has one holder at a time") {
    const auto dir = fresh_dir("grab-test-lock");
    const auto at = dir / "settings.lock";
    auto held = util::lock_file(at, std::chrono::milliseconds(0));
    REQUIRE(held.has_value());
    bool second = true;
    std::thread other([&] { second = util::lock_file(at, std::chrono::milliseconds(100)).has_value(); });
    other.join();
    CHECK_FALSE(second);
    std::thread waiter([&] { second = util::lock_file(at, std::chrono::seconds(5)).has_value(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    *held = util::FileLock{}; // let go: the waiter gets it
    waiter.join();
    CHECK(second);
    std::filesystem::remove_all(dir);
}

TEST_CASE("a local path too long while Windows' long paths are off (G19)") {
    const auto dir = util::path_from_utf8("C:\\" + std::string(200, 'd'));
    const auto file = dir / std::string(50, 'f'); // 254 characters
    CHECK_FALSE(util::too_long(file, 0, false).has_value());
    CHECK_FALSE(util::too_long(file, 5, false).has_value()); // 259: still fits
    const std::string why = util::too_long(file, 16, false).value_or(""); // with ".2.grabpart.json"
    CHECK(why.find("270 characters") != std::string::npos);
    CHECK(why.find("long paths") != std::string::npos);
    CHECK_FALSE(util::too_long(file, 16, true).has_value());
    CHECK(util::long_paths() == util::long_paths()); // asked once
}

#ifdef _WIN32
TEST_CASE("a replaced file's temp name is short, whatever its own (G70)") {
    if (!util::long_paths()) return; // the path below is past 260 characters
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-long-name";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    // 248 characters, as a 234-character file's record: its name plus ".<8 hex>.tmp" would pass
    // Windows' 255 for one name.
    const auto record = dir / (std::string(234, 'n') + ".grabpart.json");
    REQUIRE(util::write_file_atomic(record, "one").has_value());
    REQUIRE(util::write_file_atomic(record, "two").has_value());
    CHECK(util::read_file(record).value_or("") == "two");
    CHECK(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator()) == 1);
    std::filesystem::remove_all(dir);
}
#endif

TEST_CASE("place_file: a download put in place with the server's time, replacing what was there") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-tests-place" / "sub";
    std::filesystem::remove_all(dir.parent_path());
    const auto p = dir / "f.bin";
    const std::int64_t when = 1'700'000'000LL * 1'000'000'000LL; // 2023-11-14T22:13:20Z
    REQUIRE(util::place_file(p, "first", when));
    CHECK(util::read_file(p) == "first");
    const auto written = std::filesystem::last_write_time(p);
    const auto since_1970 = std::chrono::clock_cast<std::chrono::system_clock>(written).time_since_epoch();
    CHECK(std::chrono::duration_cast<std::chrono::seconds>(since_1970).count() == 1'700'000'000);
    REQUIRE(util::place_file(p, "second", std::nullopt));
    CHECK(util::read_file(p) == "second");
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++files;
    CHECK(files == 1); // no temporary file left
    std::filesystem::remove_all(dir.parent_path());
}
TEST_CASE("md5_file: RFC 1321's vectors, progress in 1 MiB reads, a stop, a missing file") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-tests-md5";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "f.bin";
    const auto sum_of = [&](const std::string& text) {
        REQUIRE(util::write_file_atomic(file, text));
        return util::md5_file(file).value_or("failed");
    };
    CHECK(sum_of("") == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(sum_of("a") == "0cc175b9c0f1b6a831c399e269772661");
    CHECK(sum_of("abc") == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(sum_of("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");
    CHECK(sum_of("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b");
    CHECK(sum_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") == "d174ab98d277d9f5a5611c2c9f419d9f");
    CHECK(sum_of(std::string(1'000'000, 'a')) == "7707d6ae4e027c70eea2a935c2296f21");

    // Past 1 MiB: progress after each read, the same sum as in one piece.
    std::string big(std::size_t{3} << 20, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 131 + i / 977) & 0xFF);
    big += "tail!";
    const std::string whole = sum_of(big);
    std::vector<std::uint64_t> seen;
    util::FileHashOptions o;
    o.progress = [&](std::uint64_t done) { seen.push_back(done); };
    CHECK(util::md5_file(file, o) == whole);
    CHECK(seen == std::vector<std::uint64_t>{std::uint64_t{1} << 20, std::uint64_t{2} << 20, std::uint64_t{3} << 20,
                                             (std::uint64_t{3} << 20) + 5});

    // Stopped before it starts, or between reads.
    std::stop_source stop;
    o.stop = stop.get_token();
    o.progress = [&](std::uint64_t) { stop.request_stop(); };
    CHECK(util::md5_file(file, o).error_or("") == "stopped");
    CHECK(util::md5_file(file, o).error_or("") == "stopped");

    const auto missing = util::md5_file(dir / "none.bin");
    REQUIRE_FALSE(missing);
    CHECK(missing.error().starts_with("cannot open"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("md5_file: at most local_hashes_at_once at a time in a program") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-tests-md5-cap";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    constexpr int n = util::local_hashes_at_once + 1;
    for (int i = 0; i < n; ++i) REQUIRE(util::write_file_atomic(dir / std::to_string(i), std::string(std::size_t{2} << 20, 'x')));
    std::atomic<int> inside{0}, most{0};
    std::atomic<bool> go{false};
    std::vector<std::string> sums(n);
    {
        std::vector<std::jthread> threads;
        for (int i = 0; i < n; ++i) {
            threads.emplace_back([&, i] {
                bool first = true;
                util::FileHashOptions o;
                // Each holds its turn after its first read until let go.
                o.progress = [&](std::uint64_t) {
                    if (!std::exchange(first, false)) return;
                    const int now = ++inside;
                    for (int seen = most; now > seen && !most.compare_exchange_weak(seen, now);) {
                    }
                    while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    --inside;
                };
                sums[static_cast<std::size_t>(i)] = util::md5_file(dir / std::to_string(i), o).value_or("failed");
            });
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (inside < util::local_hashes_at_once && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(inside == util::local_hashes_at_once); // the last one waits for a turn
        go = true;
    }
    CHECK(most == util::local_hashes_at_once);
    for (const auto& s : sums) CHECK(s == sums.front());
    CHECK(sums.front() != "failed");
    std::filesystem::remove_all(dir);
}
