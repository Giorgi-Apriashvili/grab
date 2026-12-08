#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <filesystem>
#include <ios>
#include <iostream>
#include <string>

#ifdef _WIN32
#include "limit_mark.hpp"
#include "util.hpp"

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#else
#include <cstdlib>
#include <unistd.h>
#endif

// The tests never touch the real %APPDATA%\grab or %LOCALAPPDATA%\grab (servers, passwords, host
// keys, file lists), the user's home (a key_file's ~) or the user's own rclone.conf
// ($RCLONE_CONFIG): every place grab looks for its settings points at a fresh scratch folder of
// this run before any test starts, and grab's own variables that pick a configuration or change
// what it says (GRAB_ENGINE's notice) are cleared (test_config.cpp checks the defaults land there). A test that needs the real thing names it
// itself (the live cases' GRAB_TEST_* variables).
int main(int argc, char** argv) {
#ifdef _WIN32
    // A child of test_limit_mark.cpp, GRAB_TEST_HOLD_MARK="<lock file>|<address>": it holds the
    // two programs' mark there as a connected grab would, until it is killed (2 minutes at most).
    if (std::wstring hold(1024, L'\0'); GetEnvironmentVariableW(L"GRAB_TEST_HOLD_MARK", hold.data(), 1024) > 0) {
        hold.resize(hold.find(L'\0'));
        const auto bar = hold.find(L'|');
        if (bar == std::wstring::npos) return 2;
        grab::limit_mark::Marks marks{std::filesystem::path(hold.substr(0, bar))};
        marks.connected(grab::limit_mark::Place{.address = grab::util::to_utf8(hold.substr(bar + 1)), .server = "child"}, true);
        Sleep(120'000);
        return 0;
    }
    const auto pid = std::to_string(GetCurrentProcessId());
#else
    const auto pid = std::to_string(getpid());
#endif
    const auto home = std::filesystem::temp_directory_path() / ("grab-tests-home-" + pid);
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
    for (const char* dir : {"Roaming", "Local", "Home"}) std::filesystem::create_directories(home / dir, ec);
#ifdef _WIN32
    SetEnvironmentVariableW(L"APPDATA", (home / "Roaming").c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (home / "Local").c_str());
    SetEnvironmentVariableW(L"HOME", (home / "Home").c_str());
    SetEnvironmentVariableW(L"USERPROFILE", (home / "Home").c_str());
    for (const wchar_t* name : {L"HOMEDRIVE", L"HOMEPATH", L"RCLONE_CONFIG", L"GRAB_CONFIG", L"GRAB_ENGINE"}) {
        SetEnvironmentVariableW(name, nullptr);
    }
    // The guard's inherited variables: one set in the developer's shell would refuse every server.
    for (const wchar_t* name : {L"RCLONE_SFTP_SOCKS_PROXY", L"RCLONE_SFTP_HTTP_PROXY", L"RCLONE_SFTP_SUBSYSTEM",
                                L"RCLONE_SFTP_SERVER_COMMAND", L"RCLONE_SFTP_USE_INSECURE_CIPHER", L"RCLONE_SFTP_CIPHERS",
                                L"RCLONE_SFTP_KEY_EXCHANGE", L"RCLONE_SFTP_MACS", L"RCLONE_SFTP_HOST_KEY_ALGORITHMS",
                                L"RCLONE_SFTP_DISABLE_CONCURRENT_READS", L"RCLONE_SFTP_USE_FSTAT"}) {
        SetEnvironmentVariableW(name, nullptr);
    }
#else
    setenv("XDG_CONFIG_HOME", (home / "Roaming").c_str(), 1);
    setenv("XDG_CACHE_HOME", (home / "Local").c_str(), 1);
    setenv("HOME", (home / "Home").c_str(), 1);
    unsetenv("RCLONE_CONFIG");
    unsetenv("GRAB_CONFIG");
    unsetenv("GRAB_ENGINE");
#endif
    // doctest's lines go out as they are written: a run whose output goes to a file and is killed
    // for hanging (tests/run_shards.ps1) still shows every case that ended, so the next one hung.
    std::cout << std::unitbuf;
    doctest::Context context(argc, argv);
    const int result = context.run();
    std::filesystem::remove_all(home, ec);
    return result;
}
