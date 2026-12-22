#include <doctest/doctest.h>

#include "conn_budget.hpp"
#include "fake_proxy.hpp"
#include "limit_mark.hpp"
#include "one_shot_server.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

using namespace grab;
using namespace std::chrono_literals;

namespace {

// The lock file beside a limits.json in a folder of its own.
struct Folder {
    std::filesystem::path dir;
    std::filesystem::path file;
    explicit Folder(const char* name)
        : dir(std::filesystem::temp_directory_path() / name), file(limit_mark::file_for(dir / "limits.json")) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
    }
    ~Folder() {
        try {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
};

limit_mark::Place place(std::string address, std::string server) {
    return limit_mark::Place{.address = std::move(address), .server = std::move(server)};
}

// Whether `done` holds within `most`, looked at every 10 ms.
bool soon(const std::function<bool()>& done, std::chrono::milliseconds most = 10s) {
    const auto until = std::chrono::steady_clock::now() + most;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

} // namespace

TEST_CASE("the two programs' mark: an address is host:port, a Storage Box's sub-accounts under their account (LIMITS.md 3.8)") {
    CHECK(limit_mark::address("65.21.224.123", 39909) == "65.21.224.123:39909");
    CHECK(limit_mark::address(" Main.Example.COM ", 22) == "main.example.com:22");
    CHECK(limit_mark::address("main.example.com", 23) != limit_mark::address("main.example.com", 22));
    // One account's cap, whatever the sub-account and the port.
    CHECK(limit_mark::address("u123-sub1.your-storagebox.de", 23) == "u123.your-storagebox.de");
    CHECK(limit_mark::address("U123.your-storagebox.de", 22) == "u123.your-storagebox.de");
    CHECK(limit_mark::address("u123-sub12.your-storagebox.de", 22) == "u123.your-storagebox.de");
    CHECK(limit_mark::address("u123-subway.your-storagebox.de", 23) == "u123-subway.your-storagebox.de");
    CHECK(limit_mark::file_for(std::filesystem::path("C:/x") / "limits.json") ==
          std::filesystem::path("C:/x") / "limits.lock");
}

TEST_CASE("the two programs' mark: another program's is seen while it is connected, never one's own; Box and Box.Guest are one address") {
    Folder f("grab-test-marks-two");
    limit_mark::Marks window(f.file);
    limit_mark::Marks command(f.file);
    const std::string main = limit_mark::address("65.21.224.123", 39909);
    CHECK_FALSE(window.others(place(main, "Main")));
    window.connected(place(main, "Main"), true);
    CHECK(window.holds(main));
    CHECK_FALSE(window.others(place(main, "Main"))); // its own mark is no other's
    CHECK(command.others(place(main, "Main")));
    CHECK(command.others(place(main, "Capped"))); // any server there
    CHECK_FALSE(command.others(place("other.example:22", "Other")));
    // Two pools of one server (a login changed: the old one's transfers keep theirs): held while
    // either has connections.
    window.connected(place(main, "Main"), true);
    window.connected(place(main, "Main"), false);
    CHECK(command.others(place(main, "Main")));
    window.connected(place(main, "Main"), false);
    CHECK_FALSE(window.holds(main));
    CHECK_FALSE(command.others(place(main, "Main")));
    // Both connected: each sees the other, and the one left once the other is gone.
    window.connected(place(main, "Main"), true);
    command.connected(place(main, "Main"), true);
    CHECK(window.others(place(main, "Main")));
    CHECK(command.others(place(main, "Main")));
    command.connected(place(main, "Main"), false);
    CHECK_FALSE(window.others(place(main, "Main")));
    // A program that ends drops its marks with its lock file, however it ends.
    {
        limit_mark::Marks ending(f.file);
        ending.connected(place(main, "Main"), true);
        CHECK(command.others(place(main, "Main")));
        window.connected(place(main, "Main"), false);
        CHECK(command.others(place(main, "Main")));
    }
    CHECK_FALSE(command.others(place(main, "Main")));
    // One program with two saved servers on one Storage Box account at once.
    const auto box = limit_mark::address("u123.your-storagebox.de", 23);
    const auto guest = limit_mark::address("u123-sub1.your-storagebox.de", 23);
    REQUIRE(box == guest);
    window.connected(place(box, "Box"), true);
    CHECK_FALSE(window.others(place(box, "Box")));
    window.connected(place(guest, "Box.Guest"), true);
    CHECK(window.others(place(box, "Box")));
    CHECK(window.others(place(guest, "Box.Guest")));
    window.connected(place(guest, "Box.Guest"), false);
    CHECK_FALSE(window.others(place(box, "Box")));
    CHECK(command.others(place(guest, "Box.Guest"))); // the window's mark for the account
}

#ifdef _WIN32
TEST_CASE("the two programs' mark: one held by a program that was killed isn't counted") {
    Folder f("grab-test-marks-killed");
    const std::string main = limit_mark::address("65.21.224.123", 39909);
    // A child of the tests holds it, as a grab connected there would (test_main.cpp), until killed.
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
    REQUIRE_FALSE(exe.empty());
    std::wstring command_line = L"\"" + exe + L"\"";
    const std::wstring hold = f.file.wstring() + L"|" + util::to_wide(main);
    SetEnvironmentVariableW(L"GRAB_TEST_HOLD_MARK", hold.c_str());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const bool started = CreateProcessW(exe.c_str(), command_line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &si, &pi) != 0;
    SetEnvironmentVariableW(L"GRAB_TEST_HOLD_MARK", nullptr);
    REQUIRE(started);
    limit_mark::Marks window(f.file);
    const bool seen = soon([&] { return window.others(place(main, "Main")); });
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 10'000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CHECK(seen);
    // Windows dropped it with the process: no save held back by a holder that is gone.
    CHECK(soon([&] { return !window.others(place(main, "Main")); }));
}

TEST_CASE("the two programs' mark: a pool Pools made holds it from its first login until its last connection is gone") {
    Folder f("grab-test-marks-pools");
    const auto marks = std::make_shared<limit_mark::Marks>(f.file);
    limit_mark::Marks other(f.file);
    ssh::Pools pools;
    pools.mark(marks);
    CHECK(pools.marks() == marks);
    // A server that takes the connection and says nothing: the login waits, connected meanwhile.
    auto server = std::make_unique<test::OneShotServer>("", test::Shot::silent);
    ssh::Target t;
    t.host = "127.0.0.1";
    t.port = server->port;
    t.user = "u";
    t.password = "fake-pw"; // a login way that can work here: else nothing is dialled at all
    t.known_hosts = f.dir / "known_hosts";
    t.connect_timeout = 10s;
    t.timeout = 10s;
    // Pinned (a made-up key): a server grab would refuse isn't dialled at all.
    REQUIRE(util::write_file_atomic(
        t.known_hosts, std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n",
                                   t.port)));
    const std::string address = limit_mark::address(t.host, t.port);
    auto pool = pools.get("Silent", t, 2);
    CHECK_FALSE(marks->holds(address));
    std::atomic<bool> failed{false};
    {
        std::jthread login([&pool, &failed] {
            try {
                (void)pool->acquire();
            } catch (const ssh::Error&) {
                failed = true; // the server went away
            }
        });
        CHECK(soon([&] { return marks->holds(address); }));
        CHECK(other.others(place(address, "Silent")));
        server.reset(); // it hangs up: the login fails, nothing else open there
    }
    CHECK(failed);
    CHECK(soon([&] { return !marks->holds(address); }));
    CHECK_FALSE(other.others(place(address, "Silent")));
    CHECK(pools.current("Silent") == pool);
    CHECK(pools.current("Nothing") == nullptr);
}

TEST_CASE("the two programs' mark: a proxy that turns a Pools pool away with nothing open fails it at once, saying so when another grab holds connections there") {
    Folder f("grab-test-marks-proxy");
    const auto marks = std::make_shared<limit_mark::Marks>(f.file);
    limit_mark::Marks other(f.file);
    ssh::Pools pools;
    pools.mark(marks);
    test::ProxyScript script;
    script.rep = 0x02; // SOCKS5: "not allowed", as a proxy that caps its connections answers too
    test::FakeProxy proxy(script);
    ssh::Target t;
    t.host = "capped.invalid";
    t.port = 2222;
    t.user = "u";
    t.password = "fake-pw"; // a login way that can work here: else nothing is dialled at all
    t.known_hosts = f.dir / "known_hosts";
    t.connect_timeout = 10s;
    t.timeout = 10s;
    t.proxy = proxy.proxy();
    REQUIRE(util::write_file_atomic(
        t.known_hosts, "[capped.invalid]:2222 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"));
    const auto failure = [&] {
        try {
            (void)pools.get("Capped", t, 2)->acquire();
            return std::string("logged in");
        } catch (const ssh::Error& e) {
            CHECK(e.kind == budget::Failure::fatal); // at once, not tried again (PROXIES.md 3.4)
            return std::string(e.what());
        }
    };
    const std::string alone =
        "the proxy doesn't allow connections to capped.invalid:2222 (company proxies often allow only port 443)";
    CHECK(failure() == alone);
    // Another grab connected to that address holds the proxy's connections there.
    const auto there = place(limit_mark::address(t.host, t.port), "Capped");
    other.connected(there, true);
    CHECK(failure() == "the proxy turned the connection away while another grab is connected to this server and holds its "
                       "connections (the proxy may let no more through): try again once that grab is done");
    other.connected(there, false);
    CHECK(failure() == alone);
    CHECK(proxy.connections() == 3);
}
#endif
