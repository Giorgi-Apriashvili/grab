// The command's downloads against a server that refuses the login (ADD-SERVER.md 5.9, chunk 1b): the
// first pick's failed login ends the run, and the other picks aren't tried. The test rclone's `serve
// sftp` counts the logins; the run's words are read back from stderr. Nothing leaves 127.0.0.1.

#include <doctest/doctest.h>

#ifdef _WIN32
#include "cli.hpp"
#include "cli_dest.hpp"
#include "cli_download.hpp"
#include "config.hpp"
#include "engine.hpp"
#include "gui_state.hpp"
#include "login_turn.hpp"
#include "passwords.hpp"
#include "rclone_serve.hpp"
#include "ssh_pool.hpp"
#include "test_tools.hpp"
#include "util.hpp"

#include <io.h> // IWYU pragma: keep (_dup, _dup2, _close)
#include <processthreadsapi.h> // GetCurrentProcessId

#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace grab;
namespace fs = std::filesystem;

namespace {

// NOLINTBEGIN(misc-include-cleaner): _dup, _fileno and the like, which <io.h> and <cstdio> bring.
// What stderr gets while it lives, in a file read back.
class Stderr {
public:
    explicit Stderr(fs::path file) : file_(std::move(file)) {
        std::fflush(stderr);
        was_ = _dup(_fileno(stderr));
        std::FILE* out = nullptr;
        REQUIRE(_wfopen_s(&out, file_.c_str(), L"wb") == 0);
        _dup2(_fileno(out), _fileno(stderr));
        std::fclose(out);
    }
    ~Stderr() { back(); }
    Stderr(const Stderr&) = delete;
    Stderr& operator=(const Stderr&) = delete;
    Stderr(Stderr&&) = delete;
    Stderr& operator=(Stderr&&) = delete;
    // stderr as it was, and what it got.
    std::string got() {
        back();
        return util::read_file(file_).value_or("");
    }

private:
    void back() noexcept {
        if (was_ == -1) return;
        std::fflush(stderr);
        _dup2(was_, _fileno(stderr));
        _close(was_);
        was_ = -1;
    }
    fs::path file_;
    int was_ = -1;
};
// NOLINTEND(misc-include-cleaner)

// A grab.conf of one server, [Box], a fake's with `password` saved for it, and its pin.
struct Configured {
    fs::path dir = fs::temp_directory_path() / "grab-test-cli-download";
    fs::path conf = dir / "grab.conf";
    // `port`: another one than the fake's, pinned too, with no tries again (0: the fake's).
    Configured(const test::SftpServe& serve, std::string_view password, int port = 0) {
        REQUIRE(util::path_to_utf8(grab_known_hosts_path()).find("grab-tests-home") != std::string::npos);
        clean();
        fs::create_directories(dir / "to");
        auto t = serve.target();
        if (port != 0) t.port = port;
        REQUIRE(util::write_file_atomic(
            conf, std::format("[grab]\ndefault_remote = Box\n{}\n[Box]\nhost = 127.0.0.1\nport = {}\nuser = {}\nauth = password\n",
                              port == 0 ? "" : "retries = 0\n", t.port, t.user)));
        fs::create_directories(grab_known_hosts_path().parent_path());
        const std::string pins = port == 0 ? util::read_file(t.known_hosts).value_or("")
                                           : std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsft"
                                                         "TM6N3ppyaddx/DT22OmQ7A6jE8Tq\n",
                                                         port);
        REQUIRE(util::write_file_atomic(grab_known_hosts_path(), pins));
        fs::create_directories(state_dir(conf));
        REQUIRE(util::write_file_atomic(state_dir(conf) / "gui.json", R"({"keepAwake":false})"));
        const passwords::Store store{
            {"Box",
             {{std::string(passwords::password),
               passwords::Secret{.binding = {.user = t.user, .host = "127.0.0.1", .port = t.port}, .value = std::string(password)}}}}};
        REQUIRE(passwords::save(passwords::path_in(state_dir(conf)), store));
    }
    ~Configured() {
        try {
            clean();
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("a test folder wasn't removed\n", stderr);
        }
    }
    Configured(const Configured&) = delete;
    Configured& operator=(const Configured&) = delete;
    Configured(Configured&&) = delete;
    Configured& operator=(Configured&&) = delete;
    void clean() const {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::remove_all(state_dir(conf), ec);
        fs::remove(grab_known_hosts_path(), ec);
    }
};

// One run of `paths` (files, or folders with `folders`): its tally and what stderr said.
struct Ran {
    DownloadTally tally;
    std::string said;
};
Ran run(const Configured& c, const std::vector<std::string>& paths, bool folders = false) {
    const auto ctx = engine::load_context(c.conf, std::string("Box"), false);
    REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
    Options opts;
    opts.config = c.conf;
    opts.mode = folders ? Mode::folder : Mode::file;
    ssh::Pools pools;
    const std::vector<PickDest> into(paths.size(), PickDest{.folder = (c.dir / "to").lexically_normal()});
    Ran ran;
    Stderr err(c.dir / "stderr.txt");
    ran.tally = download_with_grab(*ctx, opts, paths, {}, {}, into, pools,
                                   std::format(L"Local\\grab-busy-test-download-{}", GetCurrentProcessId()));
    ran.said = err.got();
    return ran;
}

// Another run of the command is another process: nothing of a login refused in the last one.
void next_run(const test::SftpServe& serve, const std::string& password) {
    auto target = serve.target();
    target.password = password;
    ssh::forget_refusal(target);
}

} // namespace

TEST_CASE("grab: a refused login ends the run's other picks: 8 files are one failed login, one error, and 7 not tried (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-cli-download-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    std::vector<std::string> files;
    for (int i = 0; i < 8; ++i) {
        files.push_back(std::format("f{}.bin", i));
        REQUIRE(util::write_file_atomic(serve.served() / files.back(), std::string(100, 'x')));
    }
    const std::string refused = std::format("grab: error: Box (tester@127.0.0.1:{}) didn't accept this user name and password",
                                            serve.target().port);
    {
        const Configured wrong(serve, "fake-wrong-pw");
        const auto r = run(wrong, files);
        CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
        CHECK_MESSAGE(r.said.contains(refused + "; the other 7 files were not tried\n"), r.said);
        // Only the first pick was announced, and its exit code is a failed download's, as before.
        CHECK(r.said.contains("grab: file 1/8 "));
        CHECK_FALSE(r.said.contains("grab: file 2/8 "));
        CHECK(r.tally.code == 6);
        CHECK(r.tally.failed == std::vector<std::string>{"f0.bin"});
        CHECK(r.tally.not_started == 7);
        CHECK(r.tally.done == 0);
        CHECK_FALSE(r.tally.stopped);
        // Folders: the walk stops at the first refusal, and the picks after it.
        for (const char* d : {"d1", "d2", "d3"}) {
            fs::create_directories(serve.served() / d / "sub");
            REQUIRE(util::write_file_atomic(serve.served() / d / "sub" / "a.bin", "a"));
        }
        const int before = serve.password_attempts();
        next_run(serve, "fake-wrong-pw");
        const auto folders = run(wrong, {"d1", "d2", "d3"}, true);
        CHECK_MESSAGE(serve.password_attempts() == before + 1, serve.log());
        CHECK_MESSAGE(folders.said.contains("grab: error: cannot list the folder: " + refused.substr(refused.find("Box")) +
                                            "; the other 2 folders were not tried\n"),
                      folders.said);
        CHECK(folders.tally.not_started == 2);
        CHECK(folders.tally.code == 6);
        // One pick: nothing to add.
        next_run(serve, "fake-wrong-pw");
        const auto alone = run(wrong, {"f0.bin"});
        CHECK_MESSAGE(alone.said.contains(refused + "\n"), alone.said);
        CHECK(alone.tally.not_started == 0);
    }
    {
        // A server that can't be reached: every pick is tried and says so, naming the server; what to
        // check is said once, under the first (ADD-SERVER.md 5.6).
        const Configured closed(serve, "fake-right-pw", 1);
        const auto r = run(closed, {"f0.bin", "f1.bin"});
        const std::string error = "grab: error: Box (tester@127.0.0.1:1) refused the connection on port 1\n";
        const auto first = r.said.find(error + "hint: Check the port your provider gives");
        CHECK_MESSAGE(first != std::string::npos, r.said);
        CHECK_MESSAGE(r.said.find(error, first + 1) != std::string::npos, r.said);
        CHECK(r.said.find("hint: ") == r.said.rfind("hint: "));
        CHECK(r.tally.failed.size() == 2);
    }
    // A file that isn't there fails alone; the picks after it still go.
    const Configured right(serve, "fake-right-pw");
    const auto r = run(right, {"gone.bin", "f1.bin", "f2.bin"});
    CHECK_FALSE(r.said.contains("not tried"));
    CHECK(r.tally.done == 2);
    CHECK(r.tally.failed == std::vector<std::string>{"gone.bin"});
    CHECK(r.tally.not_started == 0);
}
#endif
