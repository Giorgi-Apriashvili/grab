// The unpacking child (src/unpack_child.cpp; AFTER-DOWNLOAD.md 3.4): its command line, its request
// and lines as JSON, the parent's reading of what a child left (a crash, garbage, a cut line,
// silence, the memory limit), and grab.exe itself run as the child (this build's, GRAB_EXE_PATH) on
// sets the tests make: a clean set, a clash and its answer, a bad request, and a child stopped
// after it made its work folder, which the next run removes.

#include "cli.hpp"
#include "existing.hpp"
#include "process.hpp"
#include "rar4_writer.hpp"
#include "unpack_child.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace grab;
namespace fs = std::filesystem;
namespace rar4 = grab::test::rar4;

namespace {

// A folder of its own in the temp folder, removed afterwards.
struct Dir {
    fs::path path;
    explicit Dir(std::string_view name) : path(fs::temp_directory_path() / "grab-test-unpack-child" / name) {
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

// A stored zip of one file, by libarchive's writer.
struct OneFile {
    std::string_view name;
    std::string_view data;
};
std::string zip_of(const OneFile& file) {
    const std::string_view name = file.name;
    const std::string_view data = file.data;
    const std::unique_ptr<archive, decltype(&archive_write_free)> owner(archive_write_new(), &archive_write_free);
    archive* a = owner.get();
    REQUIRE(archive_write_set_format_zip(a) == ARCHIVE_OK);
    REQUIRE(archive_write_set_format_option(a, "zip", "compression", "store") == ARCHIVE_OK);
    std::string buffer(data.size() + std::size_t{64} * 1024, '\0');
    std::size_t used = 0;
    REQUIRE(archive_write_open_memory(a, buffer.data(), buffer.size(), &used) == ARCHIVE_OK);
    const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> e(archive_entry_new(), &archive_entry_free);
    archive_entry_set_pathname(e.get(), std::string(name).c_str());
    archive_entry_set_filetype(e.get(), AE_IFREG);
    archive_entry_set_perm(e.get(), 0644);
    archive_entry_set_size(e.get(), static_cast<la_int64_t>(data.size()));
    archive_entry_set_mtime(e.get(), 1767312246, 0);
    REQUIRE(archive_write_header(a, e.get()) == ARCHIVE_OK);
    REQUIRE(archive_write_data(a, data.data(), data.size()) == static_cast<la_ssize_t>(data.size()));
    REQUIRE(archive_write_close(a) == ARCHIVE_OK);
    buffer.resize(used);
    return buffer;
}

unpack::Request request_of(const std::vector<fs::path>& parts, const fs::path& target) {
    unpack::Request r{.parts = {},
                      .sfv = {},
                      .sfv_passed = false,
                      .target = target,
                      .placement = unpack::Placement::folder,
                      .mapping = {},
                      .existing = existing::Choice::ask,
                      .fate = unpack::Fate::keep};
    for (const auto& p : parts) r.parts.push_back(unpack::Source{.path = p, .own = true});
    return r;
}

fs::path grab_exe() {
    return util::path_from_utf8(GRAB_EXE_PATH);
}

// The events a child run hands on, in order.
struct Heard {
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

unpack::ChildRun child_run(Heard& heard, std::stop_token stop = {}) {
    return unpack::ChildRun{.grab_exe = grab_exe(),
                            .stop = std::move(stop),
                            .event = [&heard](const unpack::Event& e) { heard.events.push_back(e); },
                            .memory = unpack::child_memory,
                            .silence = unpack::child_silence};
}

unpack::Unpacked result_with(std::string_view message) {
    return unpack::Unpacked{.end = unpack::End::done,
                            .message = std::string(message),
                            .good = true,
                            .entry = "e/ü.txt",
                            .files = 3,
                            .bytes = 4'000'000'000,
                            .into = fs::path(L"E:\\Series\\Show"),
                            .single = {},
                            .already = 1,
                            .skipped = 2,
                            .links = 3,
                            .other = 4,
                            .removed = 5,
                            .kept = 6,
                            .damaged = {"show.r03"},
                            .missing = {"show.r07", "show.r08"}};
}

unpack::Ran ran_with(std::string out, int exit_code) {
    return unpack::Ran{.out = std::move(out),
                       .exit_code = exit_code,
                       .memory_hit = false,
                       .memory = unpack::child_memory,
                       .stopped = false,
                       .silent = false,
                       .start_error = {}};
}

} // namespace

TEST_CASE("unpack child: only `unpack --for-window` is the child; `grab unpack` alone still searches for \"unpack\"") {
    using Args = std::vector<std::string>;
    CHECK(unpack::is_child_command(Args{"unpack", "--for-window"}));
    CHECK_FALSE(unpack::is_child_command(Args{"unpack"}));
    CHECK_FALSE(unpack::is_child_command(Args{"unpack", "--for-window", "x"}));
    CHECK_FALSE(unpack::is_child_command(Args{"--for-window", "unpack"}));
    CHECK_FALSE(unpack::is_child_command(Args{"Unpack", "--for-window"}));
    CHECK_FALSE(unpack::is_child_command(Args{}));
    const auto alone = parse_args(Args{"unpack"});
    REQUIRE(alone.has_value());
    CHECK(alone->action == CliAction::run);
    CHECK(alone->opts.target == "unpack");
    // Not in the help.
    CHECK(usage().find("--for-window") == std::string::npos);
}

TEST_CASE("unpack child: the request round-trips through JSON; a request missing what it needs is refused") {
    unpack::Request r{.parts = {unpack::Source{.path = fs::path(L"E:\\D\\Shöw.rar"), .own = true},
                                unpack::Source{.path = fs::path(L"E:\\D\\Shöw.r00"), .own = false}},
                      .sfv = {unpack::Source{.path = fs::path(L"E:\\D\\shöw.sfv"), .own = true}},
                      .sfv_passed = true,
                      .target = fs::path(L"E:\\D"),
                      .placement = unpack::Placement::rule_folder,
                      .mapping = local::Mapping{.replace = "_"},
                      .existing = existing::Choice::keep_both,
                      .fate = unpack::Fate::recycle};
    const auto back = unpack::parse_request(unpack::request_json(r));
    REQUIRE_MESSAGE(back.has_value(), back.error_or(""));
    REQUIRE(back->parts.size() == 2);
    CHECK(back->parts[0].path == r.parts[0].path);
    CHECK(back->parts[0].own);
    CHECK_FALSE(back->parts[1].own);
    REQUIRE(back->sfv.size() == 1);
    CHECK(back->sfv[0].path == r.sfv[0].path);
    CHECK(back->sfv_passed);
    CHECK(back->target == r.target);
    CHECK(back->placement == unpack::Placement::rule_folder);
    CHECK(back->mapping.replace == "_");
    CHECK(back->existing == existing::Choice::keep_both);
    CHECK(back->fate == unpack::Fate::recycle);
    // The fewest fields: parts and target; the rest default.
    const auto least = unpack::parse_request(R"({"parts":[{"path":"E:\\D\\a.zip"}],"target":"E:\\D"})");
    REQUIRE(least.has_value());
    CHECK_FALSE(least->parts[0].own);
    CHECK(least->sfv.empty());
    CHECK_FALSE(least->sfv_passed);
    CHECK(least->placement == unpack::Placement::folder);
    CHECK(least->mapping.replace.empty());
    CHECK(least->existing == existing::Choice::ask);
    CHECK(least->fate == unpack::Fate::keep);
    for (const std::string_view bad :
         {R"(not json)", R"([1,2])", R"({"target":"E:\\D"})", R"({"parts":[],"target":"E:\\D"})", R"({"parts":[{"own":true}],"target":"E:\\D"})",
          R"({"parts":[{"path":"E:\\a.zip"}]})", R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","placement":"beside"})",
          R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","mapping":"ab"})", R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","mapping":":"})",
          R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","existing":"overwrite"})",
          R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","afterUnpack":"shred"})", R"({"parts":"E:\\a.zip","target":"E:\\"})",
          // A true or false of the wrong kind is never read as false.
          R"({"parts":[{"path":"E:\\a.zip","own":"yes"}],"target":"E:\\"})", R"({"parts":[{"path":"E:\\a.zip","own":1}],"target":"E:\\"})",
          R"({"parts":[{"path":"E:\\a.zip","own":[true]}],"target":"E:\\"})", R"({"parts":[{"path":"E:\\a.zip"}],"target":"E:\\","sfvPassed":"true"})",
          R"({"parts":[{"path":"E:\\a.zip"}],"sfv":[{"path":"E:\\a.sfv","own":0}],"target":"E:\\"})",
          // Paths that aren't UTF-8.
          "{\"parts\":[{\"path\":\"E:\\\\a\xff.zip\"}],\"target\":\"E:\\\\\"}", "{\"parts\":[{\"path\":\"E:\\\\a.zip\"}],\"target\":\"E:\\\\\xc3\"}"}) {
        CAPTURE(bad);
        const auto refused = unpack::parse_request(bad);
        CHECK_FALSE(refused.has_value());
        CHECK_FALSE(refused.error_or("").empty());
    }
}

TEST_CASE("unpack child: every event line and the result line read back as they were; anything else isn't a line") {
    const std::vector<unpack::Event> events{
        unpack::Progress{.stage = unpack::Stage::sfv, .done = 10, .total = 4'000'000'000},
        unpack::Headers{.entries = 5, .files = 3, .folders = 1, .links = 1, .other = 0, .bytes = 123, .into = fs::path(L"E:\\Söries"), .own_folder = true},
        unpack::Work{.path = fs::path(L"E:\\D\\show.grabunpack")},
        unpack::Clashes{.files = {unpack::Clash{.entry = "a.txt",
                                                .path = fs::path(L"E:\\D\\a.txt"),
                                                .size = 9,
                                                .modified = 1767312246,
                                                .folder = false,
                                                .there_size = 8,
                                                .there_modified = std::nullopt}},
                        .more = 7},
        unpack::Placed{.path = fs::path(L"E:\\D\\a.txt"), .size = 9},
        unpack::Archive{.path = fs::path(L"E:\\D\\show.rar"), .gone = unpack::Gone::kept, .why = "E: has no Recycle Bin"}};
    for (const auto& e : events) {
        const std::string line = unpack::event_line(e);
        CAPTURE(line);
        CHECK(line.find('\n') == std::string::npos);
        const auto back = unpack::parse_line(line);
        REQUIRE(back.has_value());
        REQUIRE(std::holds_alternative<unpack::Event>(*back));
        const auto& got = std::get<unpack::Event>(*back);
        CHECK(got.index() == e.index());
        CHECK(unpack::event_line(got) == line);
    }
    const auto clashes = std::get<unpack::Event>(*unpack::parse_line(unpack::event_line(events[3])));
    const auto& c = std::get<unpack::Clashes>(clashes);
    REQUIRE(c.files.size() == 1);
    CHECK(c.files[0].modified == 1767312246);
    CHECK_FALSE(c.files[0].there_modified.has_value());
    CHECK(c.more == 7);
    const auto result = result_with("Unpacked show (21 parts): 1 file, 2.0 GiB, into E:\\Series.");
    const std::string line = unpack::result_line(result);
    const auto back = unpack::parse_line(line);
    REQUIRE(back.has_value());
    REQUIRE(std::holds_alternative<unpack::Unpacked>(*back));
    const auto& r = std::get<unpack::Unpacked>(*back);
    CHECK(unpack::result_line(r) == line);
    CHECK(r.bytes == 4'000'000'000);
    CHECK(r.entry == "e/ü.txt");
    CHECK(r.missing == std::vector<std::string>{"show.r07", "show.r08"});
    for (const std::string_view bad : {"", "garbage", "{}", R"({"event":"nope"})", R"({"event":"placed"})", R"({"event":"progress","stage":"x","done":1,"total":2})",
                                       R"({"event":"result","end":"maybe","message":"x"})", R"({"event":"progress","stage":"sfv","done":-1,"total":2})",
                                       R"({"event":"archive","path":"x","gone":"lost"})"}) {
        CAPTURE(bad);
        CHECK_FALSE(unpack::parse_line(bad).has_value());
    }
    CHECK(unpack::child_exit_code(unpack::End::done) == 0);
    CHECK(unpack::child_exit_code(unpack::End::clash) == 3);
    CHECK(unpack::child_exit_code(unpack::End::failed) == 4);
    CHECK(unpack::child_exit_code(unpack::End::cannot) == 5);
}

TEST_CASE("unpack child: the parent's result: the child's last result line, else why there is none") {
    const std::string result = unpack::result_line(result_with("Unpacked."));
    const std::string progress = unpack::event_line(unpack::Progress{.stage = unpack::Stage::unpack, .done = 1, .total = 2});
    CHECK(unpack::child_result(ran_with(progress + "\n" + result + "\n", 0)).message == "Unpacked.");
    CHECK(unpack::child_result(ran_with(progress + "\r\n" + result + "\r\n", 0)).message == "Unpacked.");
    // No whole result line: a crash, garbage, a line cut off.
    for (const auto& out : {std::string(), progress + "\n", std::string("garbage\n"), progress + "\n" + result.substr(0, result.size() / 2),
                            progress + "\n" + result}) {
        CAPTURE(out);
        const auto r = unpack::child_result(ran_with(out, -1073741819));
        CHECK(r.end == unpack::End::failed);
        CHECK(r.message == "Unpack failed: grab.exe stopped (exit code 0xC0000005).");
    }
    CHECK(unpack::child_result(ran_with("", 4)).message == "Unpack failed: grab.exe stopped (exit code 4).");
    auto memory = ran_with(progress + "\n", 5);
    memory.memory_hit = true;
    CHECK(unpack::child_result(memory).end == unpack::End::cannot);
    CHECK(unpack::child_result(memory).message == "Can't unpack: it needs more memory than grab allows (2 GB).");
    auto silent = ran_with(progress + "\n", 130);
    silent.silent = true;
    CHECK(unpack::child_result(silent).message == "Unpack failed: it stopped answering.");
    auto stopped = ran_with(progress + "\n", 130);
    stopped.stopped = true;
    CHECK(unpack::child_result(stopped).end == unpack::End::cancelled);
    // A child that ended by itself with its result said: that result, though a Cancel came as it
    // ended, or the job saw an allocation past its limit that the child lived through.
    auto late_cancel = ran_with(progress + "\n" + result + "\n", 0);
    late_cancel.stopped = true;
    CHECK(unpack::child_result(late_cancel).end == unpack::End::done);
    CHECK(unpack::child_result(late_cancel).message == "Unpacked.");
    auto survived = ran_with(progress + "\n" + result + "\n", 0);
    survived.memory_hit = true;
    CHECK(unpack::child_result(survived).end == unpack::End::done);
    // A failed unpack that hit the limit: the limit is why.
    auto failed = result_with("Unpack failed: the archive is damaged (Lzma library error: Cannot allocate memory), in a.txt.");
    failed.end = unpack::End::failed;
    auto hit = ran_with(unpack::result_line(failed) + "\n", 4);
    hit.memory_hit = true;
    CHECK(unpack::child_result(hit).message == "Can't unpack: it needs more memory than grab allows (2 GB).");
    // A result line, then the child stopped by its parent (exit 130): stopped.
    auto killed = ran_with(result + "\n", 130);
    killed.stopped = true;
    CHECK(unpack::child_result(killed).message == "The unpack was stopped.");
    auto start = ran_with("", 0);
    start.start_error = "cannot find grab.exe";
    CHECK(unpack::child_result(start).message == "Can't unpack: grab.exe couldn't be started: cannot find grab.exe.");
}

TEST_CASE("unpack child: silence: a child that says nothing for 5 minutes is over, by the clock it is given") {
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::time_point(1h);
    unpack::Silence silence(unpack::child_silence);
    silence.heard(t0);
    CHECK_FALSE(silence.over(t0 + 4min + 59s));
    CHECK(silence.over(t0 + 5min));
    silence.heard(t0 + 3min);
    CHECK_FALSE(silence.over(t0 + 5min));
    CHECK(silence.over(t0 + 8min));
    CHECK(silence.deadline() == t0 + 8min);
    CHECK(unpack::child_memory == std::uint64_t{2} << 30U);
}

TEST_CASE("unpack child: (a helper the memory-limit case runs in a child) allocates GRAB_TEST_ALLOCATE_MIB MiB") {
    // Nothing without the variable: the memory-limit case sets it for its own child only.
    const auto mib = util::getenv_utf8("GRAB_TEST_ALLOCATE_MIB");
    if (!mib) return;
    std::vector<char> block(static_cast<std::size_t>(std::stoull(*mib)) << 20U, 'x');
    CHECK(block.back() == 'x');
}

TEST_CASE("unpack child: the job's memory limit: an allocation past it fails in the child, and the run says it hit the limit") {
    const std::vector<std::string> argv{util::path_to_utf8(util::self_exe_path()),
                                        "-tc=unpack child: (a helper the memory-limit case runs in a child)*", "-nv", "-ni"};
    const auto run = [&](std::optional<std::uint64_t> limit) {
        return proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                        .detached = true,
                                                        .input = std::nullopt,
                                                        .on_output = {},
                                                        .environment = proc::Environment{.set = {{"GRAB_TEST_ALLOCATE_MIB", "512"}}, .without_prefix = {}},
                                                        .memory_limit = limit});
    };
    const auto capped = run(std::uint64_t{256} << 20U);
    REQUIRE_MESSAGE(capped.has_value(), capped.error_or(""));
    CHECK(capped->memory_limit_hit);
    CHECK(capped->exit_code != 0);
    const auto free = run(std::nullopt);
    REQUIRE(free.has_value());
    CHECK_FALSE(free->memory_limit_hit);
    CHECK(free->exit_code == 0);
    const auto roomy = run(std::uint64_t{2} << 30U);
    REQUIRE(roomy.has_value());
    CHECK_FALSE(roomy->memory_limit_hit);
    CHECK(roomy->exit_code == 0);
}

TEST_CASE("unpack child: grab.exe unpacks a RAR4 set checked against its .sfv, and its lines come as they go") {
    const Dir dir("set");
    const fs::path source = dir.path / "Show.S01E01-GRP";
    const std::string data(300000, 'q');
    const std::vector<rar4::File> files{rar4::File{.name = "show.mkv", .data = data}, rar4::File{.name = "Sample\\s.mkv", .data = "sample"}};
    const auto bytes = rar4::write(files, 100000);
    REQUIRE(bytes.size() == 4);
    const auto names = rar4::part_names("show", bytes.size(), rar4::Naming::old);
    std::vector<fs::path> parts;
    std::string sfv;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        parts.push_back(source / names[i]);
        write_file(parts.back(), bytes[i]);
        sfv += std::format("{} {:08x}\n", names[i], rar4::crc32(bytes[i]));
    }
    write_file(source / "show.sfv", sfv);
    write_file(source / "show.nfo", "nfo");
    auto request = request_of(parts, source);
    request.sfv.push_back(unpack::Source{.path = source / "show.sfv", .own = true});
    request.fate = unpack::Fate::remove;
    Heard heard;
    const auto r = unpack::run_child(request, child_run(heard));
    CAPTURE(r.message);
    CHECK(r.end == unpack::End::done);
    CHECK(r.good);
    CHECK(r.files == 2);
    CHECK(r.message ==
          std::format("Unpacked show (4 parts, checked against its .sfv): 2 files, 293.0 KiB, into {}. The 4 archives and the .sfv were deleted.",
                      util::path_to_utf8(source)));
    CHECK(read_bytes(source / "show.mkv") == data);
    CHECK(read_bytes(source / "Sample" / "s.mkv") == "sample");
    for (const auto& p : parts) CHECK_FALSE(fs::exists(p));
    CHECK_FALSE(fs::exists(source / "show.sfv"));
    CHECK(fs::exists(source / "show.nfo"));
    CHECK_FALSE(fs::exists(source / "show.grabunpack"));
    // The lines, in their order: the .sfv's progress, the headers, the work folder, the data's
    // progress, each file placed, each archive's fate.
    REQUIRE_FALSE(heard.events.empty());
    CHECK(std::get<unpack::Progress>(heard.events.front()).stage == unpack::Stage::sfv);
    CHECK(heard.all<unpack::Headers>().size() == 1);
    CHECK(heard.all<unpack::Work>().size() == 1);
    CHECK(heard.all<unpack::Placed>().size() == 2);
    const auto archives = heard.all<unpack::Archive>();
    REQUIRE(archives.size() == 5);
    for (const auto& a : archives) CHECK(a.gone == unpack::Gone::deleted);
    const auto progress = heard.all<unpack::Progress>();
    REQUIRE_FALSE(progress.empty());
    // The data pass's last line says its whole; the move's last says every file.
    const auto last_unpack = std::ranges::find_if(progress.rbegin(), progress.rend(), [](const unpack::Progress& p) { return p.stage == unpack::Stage::unpack; });
    REQUIRE(last_unpack != progress.rend());
    CHECK(last_unpack->done == last_unpack->total);
    CHECK(progress.back().stage == unpack::Stage::move);
    CHECK(progress.back().done == 2);
    CHECK(progress.back().total == 2);
}

TEST_CASE("unpack child: grab.exe ends at a clash with its list (exit 3), and the answer comes in the next request") {
    const Dir dir("clash");
    const auto parts = std::vector<fs::path>{dir.path / "c.zip"};
    write_file(parts[0], zip_of({.name = "a.txt", .data = "archive"}));
    write_file(dir.path / "a.txt", "yours");
    auto request = request_of(parts, dir.path);
    {
        Heard heard;
        const auto r = unpack::run_child(request, child_run(heard));
        CHECK(r.end == unpack::End::clash);
        CHECK(r.message == "1 file from the archive is already there, and it differs.");
        const auto clashes = heard.all<unpack::Clashes>();
        REQUIRE(clashes.size() == 1);
        REQUIRE(clashes[0].files.size() == 1);
        CHECK(clashes[0].files[0].path == dir.path / "a.txt");
        CHECK(read_bytes(dir.path / "a.txt") == "yours");
    }
    // Run by hand: its exit code.
    const std::vector<std::string> argv{util::path_to_utf8(grab_exe()), "unpack", "--for-window"};
    const auto by_hand = proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                                  .detached = true,
                                                                  .input = unpack::request_json(request),
                                                                  .on_output = {},
                                                                  .environment = {},
                                                                  .memory_limit = unpack::child_memory});
    REQUIRE(by_hand.has_value());
    CHECK(by_hand->exit_code == unpack::child_clash);
    request.existing = existing::Choice::keep_both;
    Heard heard;
    const auto r = unpack::run_child(request, child_run(heard));
    CHECK(r.end == unpack::End::done);
    CHECK(read_bytes(dir.path / "a.txt") == "yours");
    CHECK(read_bytes(dir.path / "a (2).txt") == "archive");
}

TEST_CASE("unpack child: grab.exe given a request it can't read says so in its result line (exit 2); one argument more isn't the child") {
    const std::vector<std::string> argv{util::path_to_utf8(grab_exe()), "unpack", "--for-window"};
    const auto r = proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                            .detached = true,
                                                            .input = std::string("not json"),
                                                            .on_output = {},
                                                            .environment = {},
                                                            .memory_limit = std::nullopt});
    REQUIRE(r.has_value());
    CHECK(r->exit_code == unpack::child_bad_request);
    const auto result = unpack::child_result(ran_with(r->out, r->exit_code));
    CHECK(result.end == unpack::End::failed);
    CHECK(result.message.starts_with("Unpack failed: the request couldn't be read: it isn't JSON"));
    const auto empty = proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                                .detached = true,
                                                                .input = std::string(),
                                                                .on_output = {},
                                                                .environment = {},
                                                                .memory_limit = std::nullopt});
    REQUIRE(empty.has_value());
    CHECK(empty->exit_code == unpack::child_bad_request);
    // A path that isn't UTF-8: refused, never a crash.
    const auto bytes = proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                                .detached = true,
                                                                .input = std::string("{\"parts\":[{\"path\":\"C:\\\\a\xff.zip\"}],\"target\":\"C:\\\\\"}"),
                                                                .on_output = {},
                                                                .environment = {},
                                                                .memory_limit = std::nullopt});
    REQUIRE(bytes.has_value());
    CHECK(bytes->exit_code == unpack::child_bad_request);
    CHECK(unpack::child_result(ran_with(bytes->out, bytes->exit_code)).message ==
          "Unpack failed: the request couldn't be read: \"parts\" isn't UTF-8.");
    // `unpack --for-window x` is a search command with an unknown option: a usage error, no result line.
    const std::vector<std::string> more{util::path_to_utf8(grab_exe()), "unpack", "--for-window", "x"};
    const auto usage_error = proc::run_capture(more, proc::RunOptions{.stop = {},
                                                                      .detached = true,
                                                                      .input = std::nullopt,
                                                                      .on_output = {},
                                                                      .environment = {},
                                                                      .memory_limit = std::nullopt});
    REQUIRE(usage_error.has_value());
    CHECK(usage_error->exit_code == 1);
    CHECK(usage_error->out.find("\"event\"") == std::string::npos);
}

TEST_CASE("unpack child: a child stopped after it made its work folder leaves it; the next run, or the parent, removes it") {
    const Dir dir("stopped");
    const auto parts = std::vector<fs::path>{dir.path / "big.zip"};
    write_file(parts[0], zip_of({.name = "big.bin", .data = std::string(std::size_t{32} << 20U, 'b')}));
    const auto request = request_of(parts, dir.path);
    const fs::path work = dir.path / "big.grabunpack";
    const auto stop_at_work = [&] {
        std::stop_source stop;
        Heard heard;
        auto run = child_run(heard, stop.get_token());
        run.event = [&](const unpack::Event& e) {
            heard.events.push_back(e);
            if (std::holds_alternative<unpack::Work>(e)) stop.request_stop();
        };
        const auto r = unpack::run_child(request, run);
        CHECK(r.end == unpack::End::cancelled);
        CHECK(r.message == "The unpack was stopped.");
        REQUIRE(heard.all<unpack::Work>().size() == 1);
        CHECK(heard.all<unpack::Work>()[0].path == work);
    };
    stop_at_work();
    REQUIRE(fs::is_directory(work));
    CHECK(unpack::is_work_folder(work));
    CHECK_FALSE(fs::exists(dir.path / "big.bin"));
    write_file(work / "files" / "leftover.txt", "left behind");
    // A junction inside it, to a folder with a file: removed itself, never followed.
    const fs::path elsewhere = dir.path / "elsewhere";
    write_file(elsewhere / "keep.txt", "keep");
    {
        const std::vector<std::string> mklink{"cmd.exe", "/d", "/c", "mklink", "/J", util::path_to_utf8(work / "files" / "j"), util::path_to_utf8(elsewhere)};
        const auto made = proc::run_capture(mklink, proc::RunOptions{.stop = {},
                                                                     .detached = true,
                                                                     .input = std::nullopt,
                                                                     .on_output = {},
                                                                     .environment = {},
                                                                     .memory_limit = std::nullopt});
        REQUIRE(made.has_value());
        REQUIRE(made->exit_code == 0);
    }
    // The next run of the set removes it, proven grab's by its marker, and unpacks.
    Heard heard;
    const auto r = unpack::run_child(request, child_run(heard));
    CHECK(r.end == unpack::End::done);
    CHECK(fs::file_size(dir.path / "big.bin") == std::uint64_t{32} << 20U);
    CHECK_FALSE(fs::exists(work));
    CHECK(read_bytes(elsewhere / "keep.txt") == "keep");
    // Or the parent, after a Cancel.
    fs::remove(dir.path / "big.bin");
    stop_at_work();
    REQUIRE(fs::is_directory(work));
    CHECK(unpack::remove_work_folder(work).empty());
    CHECK_FALSE(fs::exists(work));
    CHECK(unpack::remove_work_folder(work).empty());
}

TEST_CASE("unpack child: a decoder that wants more memory than the job allows: the child says it can't, the parent names the limit") {
    // tests/data/unpack/7z-big-dictionary.7z: 460 bytes behind a 1 GiB LZMA2 dictionary.
    const Dir dir("memory");
    const fs::path archive = dir.path / "big.7z";
    fs::copy_file(util::path_from_utf8(GRAB_SOURCE_DIR) / "tests" / "data" / "unpack" / "7z-big-dictionary.7z", archive);
    const auto request = request_of({archive}, dir.path);
    constexpr std::uint64_t small = std::uint64_t{64} << 20U;
    // By hand in such a job: the child's own words, exit 5.
    const std::vector<std::string> argv{util::path_to_utf8(grab_exe()), "unpack", "--for-window"};
    const auto by_hand = proc::run_capture(argv, proc::RunOptions{.stop = {},
                                                                  .detached = true,
                                                                  .input = unpack::request_json(request),
                                                                  .on_output = {},
                                                                  .environment = {},
                                                                  .memory_limit = small});
    REQUIRE(by_hand.has_value());
    CHECK(by_hand->memory_limit_hit);
    CHECK(by_hand->exit_code == unpack::child_cannot);
    const auto own = unpack::child_result(ran_with(by_hand->out, by_hand->exit_code));
    CHECK(own.end == unpack::End::cannot);
    CHECK(own.message == "Can't unpack: it needs more memory than grab could get. The archives are kept.");
    // Through run_child: the limit itself is named.
    Heard heard;
    auto run = child_run(heard);
    run.memory = small;
    const auto r = unpack::run_child(request, run);
    CHECK(r.end == unpack::End::cannot);
    CHECK(r.message == "Can't unpack: it needs more memory than grab allows (64.0 MiB).");
    CHECK_FALSE(fs::exists(dir.path / "a.txt"));
    CHECK_FALSE(fs::exists(dir.path / "big.grabunpack"));
    // With the child's own limit it unpacks.
    const auto roomy = unpack::run_child(request, child_run(heard));
    CHECK(roomy.end == unpack::End::done);
    CHECK(fs::file_size(dir.path / "a.txt") == 460);
}

#ifndef NDEBUG
TEST_CASE("unpack child: GRAB_TEST_UNPACK_HOLD holds a debug child at a stage, saying how far it is, until its file appears") {
    const Dir dir("hold");
    const fs::path go = dir.path / "go";
    std::mutex m;
    std::condition_variable heard;
    std::vector<unpack::Event> said;
    const std::function<void(const unpack::Event&)> say = [&](const unpack::Event& e) {
        const std::scoped_lock lock(m);
        said.push_back(e);
        heard.notify_all();
    };
    const auto progress = [](unpack::Stage stage, std::uint64_t done, std::uint64_t total) {
        return unpack::Event{unpack::Progress{.stage = stage, .done = done, .total = total}};
    };
    const auto at = [&](std::size_t k) {
        const std::scoped_lock lock(m);
        const auto& p = std::get<unpack::Progress>(said.at(k));
        return std::format("{} {}/{}", unpack::stage_name(p.stage), p.done, p.total);
    };
    const auto held = unpack::hold_events(std::format("unpack:45:{}", util::path_to_utf8(go)), say, std::chrono::milliseconds(1));
    // Another stage, and events that aren't progress, go through at once.
    held(progress(unpack::Stage::sfv, 10, 100));
    held(unpack::Event{unpack::Work{.path = dir.path / "w"}});
    // The stage's first progress waits for the file, saying 45% of its total meanwhile.
    std::jthread run([&] { held(progress(unpack::Stage::unpack, 3, 1000)); });
    {
        std::unique_lock lock(m);
        REQUIRE(heard.wait_for(lock, std::chrono::seconds(30), [&] { return said.size() >= 4; })); // said twice: it waits
    }
    CHECK(at(2) == "unpack 450/1000");
    CHECK(at(3) == "unpack 450/1000");
    std::ofstream(go).put('x');
    run.join();
    CHECK(at(0) == "sfv 10/100");
    CHECK(at(said.size() - 1) == "unpack 3/1000"); // then the real one, and the unpack goes on
    // Held once only.
    held(progress(unpack::Stage::unpack, 500, 1000));
    CHECK(at(said.size() - 1) == "unpack 500/1000");
    // Anything not of the form "<stage>:<percent>:<file>" is `say` itself.
    for (const std::string_view bad : {"", "unpack", "unpack:45", "unpack:45:", "files:45:C:/x", "unpack:101:C:/x", "unpack:4x:C:/x",
                                       "unpack:-1:C:/x"}) {
        CAPTURE(bad);
        CHECK(unpack::hold_events(bad, say, std::chrono::milliseconds(1)).target_type() == say.target_type());
    }
    CHECK(unpack::hold_events("move:0:C:/x", say, std::chrono::milliseconds(1)).target_type() != say.target_type());
}
#endif
