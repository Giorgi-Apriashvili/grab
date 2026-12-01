#pragma once

// A real SSH server on this PC for the tests: the test rclone's `serve sftp` (test_ssh_keys.cpp,
// test_jump.cpp), with throwaway keys made by Windows' ssh-keygen. Nothing leaves 127.0.0.1.

#ifdef _WIN32
#include "process.hpp"
#include "quote.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <winsock2.h> // IWYU pragma: keep (the socket API)

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace grab::test {

inline std::optional<std::filesystem::path> ssh_keygen() {
    const std::filesystem::path keygen = R"(C:\Windows\System32\OpenSSH\ssh-keygen.exe)";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(keygen, ec)) return std::nullopt;
    return keygen;
}

// A port on 127.0.0.1 nothing listens on now.
inline int free_port() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(at);
    int port = 0;
    if (::bind(s, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0 &&
        ::getsockname(s, reinterpret_cast<sockaddr*>(&at), &length) == 0) {
        port = ntohs(at.sin_port);
    }
    closesocket(s);
    return port;
}

inline bool answers(int port) {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    at.sin_port = htons(static_cast<u_short>(port));
    const bool ok = ::connect(s, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0;
    closesocket(s);
    return ok;
}

// `rclone serve sftp`, ended with the object.
class RcloneServe {
public:
    RcloneServe(const std::filesystem::path& rclone, const std::vector<std::string>& args,
                const std::filesystem::path& scratch) {
        std::vector<std::string> argv{util::path_to_utf8(rclone)};
        argv.insert(argv.end(), args.begin(), args.end());
        std::wstring cmdline = util::to_wide(quote::windows_cmdline(argv));
        // grab's environment without RCLONE_*, and rclone's cache in the scratch folder.
        std::wstring env = proc::environment_without_rclone();
        while (!env.empty() && env.back() == L'\0') env.pop_back();
        if (!env.empty()) env.push_back(L'\0');
        env += util::to_wide("RCLONE_CACHE_DIR=" + util::path_to_utf8(scratch / "cache"));
        env.push_back(L'\0');
        env.push_back(L'\0');
        SECURITY_ATTRIBUTES inherit{
            .nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
        log_ = CreateFileW((scratch / "serve.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = log_;
        si.hStdError = log_;
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(rclone.c_str(), cmdline.data(), nullptr, nullptr, TRUE,
                           CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, env.data(), nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            process_ = pi.hProcess;
        }
    }
    ~RcloneServe() {
        if (process_ != nullptr) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, 10000);
            CloseHandle(process_);
        }
        if (log_ != INVALID_HANDLE_VALUE) CloseHandle(log_);
    }
    RcloneServe(const RcloneServe&) = delete;
    RcloneServe& operator=(const RcloneServe&) = delete;
    [[nodiscard]] bool started() const { return process_ != nullptr; }

private:
    HANDLE process_ = nullptr;
    HANDLE log_ = INVALID_HANDLE_VALUE;
};

// A key made by ssh-keygen: `extra` (a type, -m PEM) and its passphrase ("" for none).
inline void make_key(const std::filesystem::path& keygen, const std::filesystem::path& file,
                     const std::vector<std::string>& extra, const std::string& passphrase) {
    std::vector<std::string> argv{util::path_to_utf8(keygen), "-q"};
    argv.insert(argv.end(), extra.begin(), extra.end());
    argv.insert(argv.end(), {"-N", passphrase, "-C", "grab-test", "-f", util::path_to_utf8(file)});
    proc::RunOptions quiet;
    quiet.detached = true;
    const auto ran = proc::run_capture(argv, quiet);
    REQUIRE_MESSAGE(ran, ran.error_or(""));
    REQUIRE_MESSAGE(ran->exit_code == 0, ran->err);
}

} // namespace grab::test
#endif
