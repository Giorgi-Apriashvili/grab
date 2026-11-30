// grab's log (log.hpp, SETTINGS.md 3.9): the line and its escaping, the default file, rotation
// at the cap with the older files kept (-1, 0, 1, 2), two writers at once (a thread, and another
// process) with no line lost or split, Clear deleting grab's own files only, a log that can't be
// written said once, and the secrets test: a login with a password, a passphrase and a proxy
// password, a server saved with a password, then the log searched for each (and its base64).
// Every file here is made up, in the test runner's scratch folders (test_main.cpp); every secret is
// an obviously fake one.

#include "config.hpp"
#include "gui_state.hpp"
#include "log.hpp"
#include "passwords.hpp"
#include "process.hpp"
#include "proxy.hpp"
#include "scoped_env.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (GetCurrentProcessId)
#endif

using namespace grab;

namespace {

// A scratch folder, removed afterwards; the log is turned off and its cap put back as it goes.
struct Scratch {
    std::filesystem::path dir;
    std::filesystem::path conf;
    std::filesystem::path file;
    explicit Scratch(const std::string& name = "grab-test-log") {
        dir = std::filesystem::temp_directory_path() / name;
        conf = dir / "grab.conf";
        file = dir / "logs" / "grab.log";
        REQUIRE(util::path_to_utf8(util::local_data_home()).find("grab-tests-home") != std::string::npos);
        clean();
        std::filesystem::create_directories(dir);
    }
    ~Scratch() {
        log::configure(log::Settings{}, conf);
        log::on_failure({});
        log::set_cap(0);
        log::set_retry_pause(std::chrono::seconds(30));
        try {
            clean();
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    void clean() const {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::remove_all(log::default_file(conf).parent_path(), ec);
    }
    // Logging on into `file`, keeping `keep` older files.
    void on(int keep = log::default_keep) const { log::configure(log::Settings{.on = true, .file = file, .keep = keep}, conf); }
    [[nodiscard]] static std::string read(const std::filesystem::path& p) { return util::read_file(p).value_or(""); }
    [[nodiscard]] std::string read() const { return read(file); }
    // The lines of a text, without the final line break.
    [[nodiscard]] static std::vector<std::string> lines(std::string text) {
        std::vector<std::string> out;
        std::size_t at = 0;
        while (at < text.size()) {
            const auto nl = text.find('\n', at);
            out.push_back(text.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
            if (nl == std::string::npos) break;
            at = nl + 1;
        }
        return out;
    }
    static void touch(const std::filesystem::path& p, const std::string& text = "x\n") {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << text;
    }
};

// A line as the log writes it: the time with its offset, the program and pid, the event, fields.
const std::regex& line_shape() {
    static const std::regex shape(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} [+-]\d\d:\d\d\t[^\t]+ \d+\t[^\t]+(\t[^\t]*)*$)");
    return shape;
}

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const auto tab = line.find('\t', at);
        out.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos) return out;
        at = tab + 1;
    }
}

constexpr const char* grab_conf_text = "[grab]\ndefault_remote = box\n\n[box]\nhost = box.example.com\nport = 23\nuser = u1\nauth = agent\n";

} // namespace

TEST_CASE("log: a line is the time with its UTC offset, the program and pid, the event and its fields, tab-separated") {
    Scratch s;
    s.on();
    log::set_program("cli");
    CHECK(log::on());
    CHECK(log::file() == s.file);
    log::write("login", {"Main", "u@h:22", "ok in 1.3 s"});
    const auto lines = Scratch::lines(s.read());
    REQUIRE(lines.size() == 1);
    CHECK_MESSAGE(std::regex_match(lines[0], line_shape()), lines[0]);
    const auto f = fields(lines[0]);
    REQUIRE(f.size() == 6);
    CHECK(f[1].starts_with("cli "));
#ifdef _WIN32
    CHECK(f[1] == std::format("cli {}", GetCurrentProcessId()));
#endif
    CHECK(f[2] == "login");
    CHECK(f[3] == "Main");
    CHECK(f[4] == "u@h:22");
    CHECK(f[5] == "ok in 1.3 s");
    // The time text: ISO with milliseconds and the offset, whatever Interface's date format.
    CHECK(std::regex_match(log::time_text(1'764'500'000'345), std::regex(R"(^20\d\d-\d\d-\d\d \d\d:\d\d:\d\d\.345 [+-]\d\d:\d\d$)")));
    CHECK(log::time_text(1'764'500'000'345).substr(0, 8) != log::time_text(1'764'500'000'345 + 366LL * 86'400'000).substr(0, 8));
    // Off: nothing is written, nothing made.
    log::configure(log::Settings{}, s.conf);
    std::filesystem::remove(s.file);
    log::write("login", {"Main"});
    CHECK_FALSE(std::filesystem::exists(s.file));
    CHECK_FALSE(log::on());
}

TEST_CASE("log: escaping, so a server's name with line breaks or control characters can't forge a line") {
    CHECK(log::escape("a\tb\nc\r\\d") == "a\\tb\\nc\\r\\\\d");
    CHECK(log::escape(std::string("x\x1b[31m\x7f\x01")) == "x\\x1b[31m\\x7f\\x01");
    CHECK(log::escape("e\u202Evil") == "e⟨U+202E⟩vil"); // a bidi control shown, as the window shows it
    CHECK(log::escape("plain name.txt") == "plain name.txt");
    CHECK(log::escape("ünïcödé 😀") == "ünïcödé 😀");
    // What many readers break a line at past ASCII (NEL and the other C1 controls, the line and the
    // paragraph separator) is shown like the bidi controls; a byte that isn't UTF-8 is written
    // \xNN, so the file stays UTF-8 and Notepad doesn't read the whole log as ANSI.
    CHECK(log::escape("a b c") == "a⟨U+2028⟩b⟨U+2029⟩c");
    CHECK(log::escape("a\xC2\x85" "b\xC2\x9F") == "a⟨U+0085⟩b⟨U+009F⟩");
    CHECK(log::escape("caf\xE9") == "caf\\xe9");
    CHECK(log::escape("\xC2") == "\\xc2");
    CHECK(log::escape("a\xA0\\") == "a\\xa0\\\\");
    CHECK(log::escape("a b") == "a b"); // a no-break space is a character like another
    Scratch s;
    s.on();
    log::set_program("gui");
    // A file named to look like another line: still one line, its break escaped.
    const std::string forged = "x\n2026-11-29 14:05:12.345 +04:00\tgui 1\tlogin\tMain\tok";
    log::write("download", {"done", "Main", forged});
    const auto lines = Scratch::lines(s.read());
    REQUIRE(lines.size() == 1);
    CHECK(std::regex_match(lines[0], line_shape()));
    const auto f = fields(lines[0]);
    REQUIRE(f.size() == 6);
    CHECK(f[5] == "x\\n2026-11-29 14:05:12.345 +04:00\\tgui 1\\tlogin\\tMain\\tok");
    // The vector form, and an empty field kept in its place.
    log::write("upload", std::vector<std::string>{"failed", "", "why"});
    const auto f2 = fields(Scratch::lines(s.read()).at(1));
    REQUIRE(f2.size() == 6);
    CHECK(f2[4].empty());
    CHECK(f2[5] == "why");
}

TEST_CASE("log: the default file is in %LOCALAPPDATA%\\grab\\logs, another configuration's in its own folder there") {
    const auto home = util::local_data_home() / "grab" / "logs";
    CHECK(log::default_file(util::config_home() / "grab" / "grab.conf") == home / "grab.log");
    const auto other = std::filesystem::temp_directory_path() / "grab-test-log-other" / "grab.conf";
    const auto own = log::default_file(other);
    CHECK(own.parent_path().parent_path() == home);
    CHECK(own.filename() == "grab.log");
    CHECK(util::path_to_utf8(own.parent_path().filename()).starts_with("grab-test-log-other-"));
    CHECK(log::file_for(log::Settings{}, other) == own);
    CHECK(log::file_for(log::Settings{.on = true, .file = "D:\\x\\mine.txt", .keep = 1}, other) == "D:\\x\\mine.txt");
    // The settings as [grab] holds them.
    GrabDefaults d;
    CHECK(log::settings_of(d) == log::Settings{.on = false, .file = {}, .keep = log::default_keep});
    d.log = true;
    d.log_file = "D:\\x\\mine.txt";
    d.log_keep = -1;
    CHECK(log::settings_of(d) == log::Settings{.on = true, .file = "D:\\x\\mine.txt", .keep = -1});
    // apply reads grab.conf quietly: a file that can't be parsed leaves it off.
    Scratch s;
    Scratch::touch(s.conf, "[grab]\nlog = on\nlog_keep = 3\n");
    log::apply(s.conf);
    CHECK(log::settings() == log::Settings{.on = true, .file = {}, .keep = 3});
    CHECK(log::file() == log::default_file(s.conf));
    Scratch::touch(s.conf, "[grab]\nlog = maybe\n");
    log::apply(s.conf);
    CHECK(log::settings() == log::Settings{});
    Scratch::touch(s.conf, "[grab]\nlog = on\nlog_file = " + util::path_to_utf8(s.file) + "\n");
    log::apply(s.conf);
    CHECK(log::settings() == log::Settings{.on = true, .file = s.file, .keep = 1});
    log::write("start", {"grab 0.0.0"});
    CHECK(Scratch::lines(s.read()).size() == 1);
    const auto status = log::status();
    CHECK(status.path == s.file);
    CHECK(status.bytes == std::filesystem::file_size(s.file));
    CHECK(status.error.empty());
}

TEST_CASE("log: rotation at the cap: grab.log becomes grab.1.log, the older files move up and the ones past log_keep go") {
    Scratch s;
    log::set_program("cli");
    log::set_cap(400); // about three lines
    CHECK(log::cap() == 400);
    CHECK(log::rotated(s.file, 1) == s.dir / "logs" / "grab.1.log");
    CHECK(log::rotated(s.dir / "notes.txt", 12) == s.dir / "notes.12.txt");
    CHECK(log::rotated(s.dir / "grablog", 2) == s.dir / "grablog.2");
    auto index_of = [](const std::string& line) { return std::stoi(fields(line).back()); };
    auto write_n = [](int from, int n) {
        for (int i = from; i < from + n; ++i) log::write("event", {"filler so that a line is about a hundred bytes long", std::to_string(i)});
    };

    SUBCASE("keep 1 (the default): one older file, replaced at the next rotation") {
        s.on(1);
        write_n(0, 12);
        REQUIRE(std::filesystem::exists(s.file));
        REQUIRE(std::filesystem::exists(log::rotated(s.file, 1)));
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 2)));
        CHECK(std::filesystem::file_size(s.file) <= 400 + 150);
        const auto newest = Scratch::lines(s.read());
        const auto older = Scratch::lines(Scratch::read(log::rotated(s.file, 1)));
        REQUIRE_FALSE(newest.empty());
        REQUIRE_FALSE(older.empty());
        CHECK(index_of(newest.back()) == 11);
        CHECK(index_of(older.back()) < index_of(newest.front()));
        CHECK(log::own_files(s.file).size() == 2);
    }
    SUBCASE("keep 2: grab.1.log and grab.2.log, the older content in the higher number, never a grab.3.log") {
        s.on(2);
        write_n(0, 20);
        REQUIRE(std::filesystem::exists(log::rotated(s.file, 1)));
        REQUIRE(std::filesystem::exists(log::rotated(s.file, 2)));
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 3)));
        const auto one = Scratch::lines(Scratch::read(log::rotated(s.file, 1)));
        const auto two = Scratch::lines(Scratch::read(log::rotated(s.file, 2)));
        CHECK(index_of(two.back()) < index_of(one.front()));
        CHECK(index_of(one.back()) < index_of(Scratch::lines(s.read()).front()));
        // A larger keep's leftovers go when the count is lowered: .2 is deleted at the next rotation.
        s.on(1);
        write_n(20, 4);
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 2)));
        CHECK(std::filesystem::exists(log::rotated(s.file, 1)));
    }
    SUBCASE("keep 0: nothing older is kept; the file starts again at the cap") {
        s.on(0);
        write_n(0, 12);
        CHECK(std::filesystem::exists(s.file));
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 1)));
        CHECK(std::filesystem::file_size(s.file) <= 400 + 150);
        CHECK(index_of(Scratch::lines(s.read()).back()) == 11);
        CHECK(log::own_files(s.file).size() == 1);
    }
    SUBCASE("keep -1: every older file stays, numbered up") {
        s.on(-1);
        write_n(0, 30);
        std::vector<std::string> all;
        const auto own = log::own_files(s.file);
        CHECK(own.size() >= 6);
        CHECK(own.front() == s.file);
        // own_files lists the file first, then .1, .2, ... in order; every line is there once.
        std::set<int> seen;
        for (const auto& p : own) {
            for (const auto& l : Scratch::lines(Scratch::read(p))) seen.insert(index_of(l));
        }
        CHECK(seen.size() == 30);
        CHECK(*seen.begin() == 0);
        CHECK(*seen.rbegin() == 29);
        for (std::size_t k = 1; k < own.size(); ++k) CHECK(own[k] == log::rotated(s.file, static_cast<int>(k)));
    }
    SUBCASE("keep 0 after a larger keep: the older files of before go at the next rotation") {
        s.on(-1);
        write_n(0, 20);
        REQUIRE(log::own_files(s.file).size() >= 5);
        s.on(0);
        write_n(20, 8);
        CHECK(log::own_files(s.file) == std::vector<std::filesystem::path>{s.file});
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 1)));
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 4)));
        CHECK(index_of(Scratch::lines(s.read()).back()) == 27);
    }
    SUBCASE("a file with another number beside the log isn't grab's: it stays as it is, and rotation doesn't count up to it") {
        const auto dated = s.dir / "logs" / "grab.20261130.log"; // somebody's dated copy
        const auto far_off = s.dir / "logs" / "grab.2147483647.log";
        const auto past_a_gap = log::rotated(s.file, 9);
        int from = 0;
        for (const int keep : {1, -1, 0}) {
            CAPTURE(keep);
            Scratch::touch(dated, "mine\n");
            Scratch::touch(far_off, "far_off\n");
            Scratch::touch(past_a_gap, "nine\n");
            s.on(keep);
            const auto started = std::chrono::steady_clock::now();
            write_n(from, 12);
            from += 12;
            CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
            CHECK(Scratch::read(dated) == "mine\n");
            CHECK(Scratch::read(far_off) == "far_off\n");
            CHECK(Scratch::read(past_a_gap) == "nine\n");
            CHECK_FALSE(std::filesystem::exists(s.dir / "logs" / "grab.20261131.log"));
            CHECK(std::filesystem::exists(log::rotated(s.file, 1)) == (keep != 0));
            CHECK(index_of(Scratch::lines(s.read()).back()) == from - 1);
        }
    }
    SUBCASE("a folder named like the next older file stops the row: nothing is renamed onto it and no line is lost") {
        std::filesystem::create_directories(log::rotated(s.file, 2));
        s.on(-1);
        write_n(0, 12);
        CHECK(std::filesystem::is_directory(log::rotated(s.file, 2)));
        CHECK(std::filesystem::is_empty(log::rotated(s.file, 2)));
        std::set<int> seen;
        for (const auto& p : log::own_files(s.file)) {
            for (const auto& l : Scratch::lines(Scratch::read(p))) seen.insert(index_of(l));
        }
        CHECK(seen.size() == 12);
    }
#ifdef _WIN32
    SUBCASE("a log held open by a viewer that doesn't share deleting: nothing older is touched until it can rotate") {
        log::set_cap(350); // three lines a file whatever the pid's length (a line is 98 to 103 bytes)
        s.on(2);
        write_n(0, 8); // .2 holds 0-2, .1 holds 3-5, the file 6-7
        REQUIRE(std::filesystem::exists(log::rotated(s.file, 2)));
        const std::string one = Scratch::read(log::rotated(s.file, 1));
        const std::string two = Scratch::read(log::rotated(s.file, 2));
        const HANDLE viewer = CreateFileW(s.file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                          FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(viewer != INVALID_HANDLE_VALUE);
        write_n(8, 9); // past the cap three times over
        CHECK(Scratch::read(log::rotated(s.file, 1)) == one);
        CHECK(Scratch::read(log::rotated(s.file, 2)) == two);
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 3)));
        CHECK(Scratch::lines(s.read()).size() == 11); // every line went on into the file
        CHECK(log::status().error.empty());
        CloseHandle(viewer);
        write_n(17, 1);
        CHECK(Scratch::lines(s.read()).size() == 1);
        CHECK(Scratch::lines(Scratch::read(log::rotated(s.file, 1))).size() == 11);
        CHECK(Scratch::read(log::rotated(s.file, 2)) == one);
        CHECK_FALSE(std::filesystem::exists(log::rotated(s.file, 3)));
    }
#endif
    SUBCASE("another name rotates by its own stem and extension") {
        log::configure(log::Settings{.on = true, .file = s.dir / "notes.txt", .keep = 1}, s.conf);
        write_n(0, 12);
        CHECK(std::filesystem::exists(s.dir / "notes.txt"));
        CHECK(std::filesystem::exists(s.dir / "notes.1.txt"));
        CHECK_FALSE(std::filesystem::exists(s.dir / "notes.2.txt"));
    }
}

TEST_CASE("log: own_files and Clear take grab's log and its rotated files only, nothing else beside them") {
    Scratch s;
    s.on(3);
    log::write("start", {"x"});
    for (const int k : {1, 2, 10}) Scratch::touch(log::rotated(s.file, k));
    // Strangers beside them, with names close to grab's.
    const auto folder = s.file.parent_path();
    for (const char* name : {"grab.log.bak", "other.log", "grab.x.log", "grab.01.log", "grab.1.log.txt", "notes.txt", "grab.1log", "grab..log"}) {
        Scratch::touch(folder / name);
    }
    std::filesystem::create_directories(folder / "grab.3.log"); // a folder of that name isn't a file of grab's
    const auto own = log::own_files(s.file);
    std::vector<std::string> names;
    for (const auto& p : own) names.push_back(util::path_to_utf8(p.filename()));
    // The file and the row .1, .2: grab.10.log is past a gap (and the folder grab.3.log), so it is
    // somebody else's, like a dated grab.20261130.log would be.
    CHECK(names == std::vector<std::string>{"grab.log", "grab.1.log", "grab.2.log"});
    const auto cleared = log::clear();
    REQUIRE_MESSAGE(cleared.has_value(), cleared.error_or(""));
    CHECK(*cleared == 3);
    CHECK(log::own_files(s.file).empty());
    std::set<std::string> left;
    for (const auto& e : std::filesystem::directory_iterator(folder)) left.insert(util::path_to_utf8(e.path().filename()));
    CHECK(left == std::set<std::string>{"grab.log.bak", "other.log", "grab.x.log", "grab.01.log", "grab.1.log.txt", "notes.txt", "grab.1log",
                                        "grab..log", "grab.3.log", "grab.10.log"});
    // Nothing to clear is 0, not an error; the log goes on into a new file.
    CHECK(log::clear().value_or(-1) == 0);
    log::write("start", {"again"});
    CHECK(Scratch::lines(s.read()).size() == 1);
    // A custom file: its own stem and extension, and a stranger with the same start survives.
    log::configure(log::Settings{.on = true, .file = s.dir / "mine.txt", .keep = 1}, s.conf);
    log::write("start", {"mine"});
    Scratch::touch(s.dir / "mine.1.txt");
    Scratch::touch(s.dir / "mine.txt.old");
    Scratch::touch(s.dir / "mine.1.log");
    Scratch::touch(s.dir / "mine.2024.txt"); // the user's own notes of a year
    CHECK(log::clear().value_or(-1) == 2);
    CHECK_FALSE(std::filesystem::exists(s.dir / "mine.txt"));
    CHECK_FALSE(std::filesystem::exists(s.dir / "mine.1.txt"));
    CHECK(std::filesystem::exists(s.dir / "mine.2024.txt"));
    CHECK(std::filesystem::exists(s.dir / "mine.txt.old"));
    CHECK(std::filesystem::exists(s.dir / "mine.1.log"));
    CHECK(std::filesystem::exists(s.conf.parent_path() / "logs" / "grab.log")); // the other log's file untouched
}

TEST_CASE("log: a file that can't be written is said once, never breaks the caller, and is said again after it worked") {
    Scratch s;
    Scratch::touch(s.dir / "afile"); // a file where the log's folder would be
    std::vector<std::string> said;
    log::on_failure([&](const std::string& why) { said.push_back(why); });
    log::configure(log::Settings{.on = true, .file = s.dir / "afile" / "grab.log", .keep = 1}, s.conf);
    for (int i = 0; i < 3; ++i) log::write("event", {"x"});
    CHECK(said.size() == 1);
    CHECK_FALSE(log::status().error.empty());
    CHECK(log::status().bytes == 0);
    // Another file that works: the error clears; the bad one again is said again.
    s.on();
    log::write("event", {"y"});
    CHECK(log::status().error.empty());
    CHECK(Scratch::lines(s.read()).size() == 1);
    log::configure(log::Settings{.on = true, .file = s.dir / "afile" / "grab.log", .keep = 1}, s.conf);
    log::write("event", {"z"});
    log::write("event", {"z"});
    CHECK(said.size() == 2);
    CHECK_FALSE(said.back().empty());
    // While it fails the lines are dropped without a try (the pause: half a minute, none here from
    // now on). When the file can be written again the next line goes in, says before itself how
    // many weren't written, the error clears and the handler hears it with an empty why.
    std::filesystem::remove(s.dir / "afile");
    log::write("event", {"still within the pause"});
    CHECK_FALSE(std::filesystem::exists(s.dir / "afile" / "grab.log"));
    CHECK_FALSE(log::status().error.empty());
    CHECK(said.size() == 2);
    log::set_retry_pause(std::chrono::milliseconds(0));
    log::write("event", {"back"});
    REQUIRE(said.size() == 3);
    CHECK(said.back().empty());
    CHECK(log::status().error.empty());
    const auto back = Scratch::lines(Scratch::read(s.dir / "afile" / "grab.log"));
    REQUIRE(back.size() == 2);
    CHECK(std::regex_match(back[0], line_shape()));
    CHECK(fields(back[0])[2] == "log");
    CHECK(fields(back[0])[3] == "3 lines not written: the log couldn't be written");
    CHECK(fields(back[1])[3] == "back");
    log::write("event", {"and on"});
    CHECK(Scratch::lines(Scratch::read(s.dir / "afile" / "grab.log")).size() == 3); // the gap is said once
    CHECK(said.size() == 3);
    std::filesystem::remove_all(s.dir / "afile");
    Scratch::touch(s.dir / "afile");
    // probe: a good place (its folder made, no empty file left), a bad one with its reason.
    CHECK(log::probe(s.dir / "new" / "deep" / "grab.log").has_value());
    CHECK(std::filesystem::is_directory(s.dir / "new" / "deep"));
    CHECK_FALSE(std::filesystem::exists(s.dir / "new" / "deep" / "grab.log"));
    const auto bad = log::probe(s.dir / "afile" / "grab.log");
    REQUIRE_FALSE(bad.has_value());
    CHECK_FALSE(bad.error().empty());
    CHECK(log::probe(s.dir / "afile").has_value()); // a file that is there is fine to append to
    CHECK(std::filesystem::exists(s.dir / "afile")); // not removed: it was there before
}

// The other process of the two-writers case: grab_tests.exe -tc="log: writer process" with
// GRAB_TEST_LOG_WRITER=<file>|<tag>|<count> set by the parent; without it, nothing.
TEST_CASE("log: writer process") {
    const auto env = util::getenv_utf8("GRAB_TEST_LOG_WRITER");
    if (!env) return;
    const auto first = env->find('|');
    const auto second = env->find('|', first + 1);
    REQUIRE(first != std::string::npos);
    REQUIRE(second != std::string::npos);
    const auto file = util::path_from_utf8(env->substr(0, first));
    const std::string tag = env->substr(first + 1, second - first - 1);
    const int count = std::stoi(env->substr(second + 1));
    log::set_program(tag);
    log::configure(log::Settings{.on = true, .file = file, .keep = -1}, file.parent_path() / "grab.conf");
    for (int i = 0; i < count; ++i) log::write("writer", {tag, std::to_string(i)});
}

TEST_CASE("log: two writers at once, a thread and another process, lose no line and split none, rotations included") {
    Scratch s;
    constexpr int count = 400;
    log::set_program("p");
    const std::string file = util::path_to_utf8(s.file);
    test::ScopedEnv writer("GRAB_TEST_LOG_WRITER", std::format("{}|c|{}", file, count).c_str());
    test::ScopedEnv cap("GRAB_TEST_LOG_CAP", "2000"); // the child's cap, from its environment
    log::set_cap(2000);
    s.on(-1);
    std::atomic<bool> child_ok{false};
    std::string child_said;
    std::thread child([&] {
        proc::RunOptions run;
        run.detached = true;
        const std::vector<std::string> argv{util::path_to_utf8(util::self_exe_path()), "-tc=log: writer process"};
        const auto result = proc::run_capture(argv, run);
        child_ok = result && result->exit_code == 0;
        if (!result) child_said = result.error();
        else if (result->exit_code != 0) child_said = result->out + result->err;
    });
    std::thread sibling([&] {
        for (int i = 0; i < count; ++i) log::write("writer", {"t", std::to_string(i)});
    });
    for (int i = 0; i < count; ++i) log::write("writer", {"p", std::to_string(i)});
    sibling.join();
    child.join();
    REQUIRE_MESSAGE(child_ok.load(), child_said);
    // Every line of the three, whole, exactly once, over the file and its rotated ones.
    std::map<std::string, std::set<int>> seen;
    std::size_t lines = 0;
    const auto own = log::own_files(s.file);
    CHECK(own.size() >= 10); // 1200 lines of ~70 bytes at a 2000-byte cap
    for (const auto& p : own) {
        const auto text = Scratch::read(p);
        REQUIRE(text.ends_with('\n'));
        for (const auto& l : Scratch::lines(text)) {
            ++lines;
            REQUIRE_MESSAGE(std::regex_match(l, line_shape()), l);
            const auto f = fields(l);
            REQUIRE(f.size() == 5);
            CHECK(f[2] == "writer");
            // The program's tag: this process's ("p", its thread's lines too) or the child's ("c").
            CHECK(f[1].starts_with(f[3] == "c" ? "c " : "p "));
            seen[f[3]].insert(std::stoi(f[4]));
        }
    }
    CHECK(lines == 3 * count);
    for (const char* tag : {"p", "t", "c"}) {
        CAPTURE(tag);
        CHECK(seen[tag].size() == count);
        CHECK(*seen[tag].rbegin() == count - 1);
    }
    CHECK(log::status().error.empty());
}

TEST_CASE("log: never a password, a passphrase, a proxy password or the store's content, whatever is logged") {
    Scratch s;
    s.on();
    log::set_program("cli");
    const std::string password = "FAKE-PASSWORD-7731-zq";
    const std::string passphrase = "FAKE-PASSPHRASE-8842-rw";
    const std::string proxy_password = "FAKE-PROXYPW-9953-kt";
    // A login through a proxy that isn't there, with every secret set: its failure is logged.
    ssh::Target t;
    t.host = "server.example.invalid";
    t.port = 22;
    t.user = "fakeuser";
    t.known_hosts = s.dir / "known_hosts";
    t.password = password;
    t.key_passphrase = passphrase;
    t.key_pem = "-----BEGIN OPENSSH PRIVATE KEY-----\nFAKEKEYBYTES\n-----END OPENSSH PRIVATE KEY-----\n";
    t.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 1, .user = "pxuser", .password = proxy_password};
    t.connect_timeout = std::chrono::milliseconds(2000);
    t.timeout = std::chrono::milliseconds(2000);
    CHECK_THROWS_AS((void)ssh::open_session(t, "Fake"), ssh::Error);
    // A server saved with a password and a proxy with a password, then edited: both go to the store.
    Scratch::touch(s.conf, grab_conf_text);
    auto env = server_ops::load_env(s.conf);
    REQUIRE_MESSAGE(env.has_value(), env.error_or(""));
    servers::NewServer n;
    n.name = "Fake";
    n.host = "server.example.invalid";
    n.port = 22;
    n.user = "fakeuser";
    n.auth = servers::Auth::password;
    n.proxy = t.proxy;
    const server_ops::HostKeys keys{.lines = {"[server.example.invalid]:22 ssh-ed25519 FAKE"}, .fingerprints = {}};
    auto added = server_ops::add_server(*env, n, password, keys);
    REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
    env = server_ops::load_env(s.conf);
    REQUIRE(env.has_value());
    // Edited with another password (the passphrase's text stands in: it goes the same way).
    auto edited = server_ops::update_server(*env, n, passphrase, std::nullopt);
    REQUIRE_MESSAGE(edited.has_value(), edited.error_or(""));
    env = server_ops::load_env(s.conf);
    REQUIRE(env.has_value());
    REQUIRE(server_ops::set_default(*env, "Fake").has_value());
    REQUIRE(server_ops::set_grab_default(s.conf, "retries", "3").has_value());
    env = server_ops::load_env(s.conf);
    REQUIRE(env.has_value());
    REQUIRE(server_ops::remove_server(*env, "Fake").has_value());

    const std::string text = s.read();
    const auto lines = Scratch::lines(text);
    REQUIRE(lines.size() >= 6);
    CHECK(fields(lines[0])[2] == "login");
    CHECK(fields(lines[0])[3] == "Fake");
    CHECK(fields(lines[0])[4] == "fakeuser@server.example.invalid:22");
    CHECK(fields(lines[0])[5] == "through the SOCKS5 proxy pxuser@127.0.0.1:1");
    CHECK(fields(lines[0])[6].starts_with("failed ("));
    std::vector<std::string> events;
    for (const auto& l : lines) events.push_back(fields(l)[2] + " " + fields(l)[3]);
    auto has = [&](const char* event) { return std::ranges::contains(events, std::string(event)); };
    CHECK(has("server added"));
    CHECK(has("server edited"));
    CHECK(has("server default"));
    CHECK(has("setting [grab] retries"));
    CHECK(has("server removed"));
    // A server line ends with how it logs in, the kind only.
    for (const auto& l : lines) {
        const auto f = fields(l);
        if (f[2] != "server" || (f[3] != "added" && f[3] != "edited")) continue;
        REQUIRE(f.size() == 7);
        CHECK(f[4] == "Fake");
        CHECK(f[5] == "fakeuser@server.example.invalid:22");
        CHECK(f[6] == "password");
    }
    for (const std::string& secret : {password, passphrase, proxy_password, std::string("FAKEKEYBYTES")}) {
        CAPTURE(secret);
        CHECK(text.find(secret) == std::string::npos);
        CHECK(text.find(util::base64_encode(secret)) == std::string::npos);
        CHECK(text.find(util::to_lower(secret)) == std::string::npos);
    }
    // Nor the store's sealed bytes (the first ones, as a base64 text or raw).
    const auto store = util::read_file(passwords::path_in(state_dir(s.conf)));
    if (store && store->size() >= 48) {
        const std::string head = store->substr(0, 48);
        CHECK(text.find(head) == std::string::npos);
        CHECK(text.find(util::base64_encode(head)) == std::string::npos);
    }
    std::error_code ec;
    std::filesystem::remove_all(state_dir(s.conf), ec);
    std::filesystem::remove(grab_known_hosts_path(), ec);
}
