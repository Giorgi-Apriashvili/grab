#pragma once

// A real SSH server on this PC for the tests: the test rclone's `serve sftp` (test_ssh_keys.cpp,
// test_ssh_login.cpp, test_jump.cpp), with throwaway keys made by Windows' ssh-keygen. Nothing leaves 127.0.0.1.

#ifdef _WIN32
#include "process.hpp"
#include "quote.hpp"
#include "ssh.hpp"
#include "test_tools.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <winsock2.h> // IWYU pragma: keep (the socket API)

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace grab::test {

inline std::optional<std::filesystem::path> ssh_keygen() {
    const std::filesystem::path keygen = R"(C:\Windows\System32\OpenSSH\ssh-keygen.exe)";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(keygen, ec)) return std::nullopt;
    return keygen;
}

// The port `rclone serve sftp --addr 127.0.0.1:0` listens on, from its log's line once it does
// ("SFTP server listening on 127.0.0.1:PORT"); 0 when 15 s go by without it. The listener's own
// bind picks the port, so no other process (another grab_tests beside this one, as
// tests/run_shards.ps1 runs them) can take it between a pick and the bind.
inline int listening_port(const std::filesystem::path& log) {
    constexpr std::string_view said = "SFTP server listening on 127.0.0.1:";
    for (int i = 0; i < 150; ++i) {
        const std::string text = util::read_file(log).value_or("");
        if (const auto at = text.find(said); at != std::string::npos) {
            const char* begin = text.data() + at + said.size();
            const char* end = text.data() + text.size();
            int port = 0;
            const auto [stop, ec] = std::from_chars(begin, end, port);
            // The whole line: a read while rclone writes it may end inside the number.
            if (ec == std::errc{} && stop != begin && stop != end && (*stop == '\r' || *stop == '\n') && port > 0) {
                return port;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}

inline bool answers(int port) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa); // counted: this case may be the process's first to use sockets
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

// How often rclone's log names `line` (each of its debug lines once).
inline int count_lines(const std::filesystem::path& log, std::string_view line) {
    const std::string text = util::read_file(log).value_or("");
    int n = 0;
    for (std::size_t at = text.find(line); at != std::string::npos; at = text.find(line, at + line.size())) ++n;
    return n;
}

// `rclone serve sftp` on 127.0.0.1 with a throwaway host key, pinned as Trust would pin it, and a
// login (ADD-SERVER.md 9): a user with a password, and user keys (authorized_keys text; an empty file
// for none, so rclone never reads this PC's own ~/.ssh one). With -vv: its debug lines name every
// login attempt ("Password login attempt for tester"), where -v names none, only each connection's
// end. here() is false without the test rclone or ssh-keygen (the case says so and skips).
class SftpServe {
public:
    struct Login {
        std::string user = "tester";
        std::string password;   // "": no password login
        std::string authorized; // authorized_keys text
        bool no_auth = false;   // whoever connects is let in, and asked for nothing
    };
    SftpServe(const std::string& name, const Login& login) : user_(login.user) {
        const auto rclone = test_rclone();
        const auto keygen = ssh_keygen();
        if (!rclone || !keygen) return;
        dir_ = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
        std::filesystem::create_directories(dir_ / "served");
        make_key(*keygen, dir_ / "host", {"-t", "ed25519"}, "");
        REQUIRE(util::write_file_atomic(dir_ / "authorized_keys", login.authorized));
        std::vector<std::string> args{"serve", "sftp", util::path_to_utf8(dir_ / "served"), "--addr", "127.0.0.1:0",
                                      "--key", util::path_to_utf8(dir_ / "host"), "--authorized-keys",
                                      util::path_to_utf8(dir_ / "authorized_keys"), "--config", "NUL", "-vv"};
        if (login.no_auth) args.emplace_back("--no-auth");
        if (!login.password.empty()) args.insert(args.end(), {"--user", login.user, "--pass", login.password});
        server_.emplace(*rclone, args, dir_);
        REQUIRE(server_->started());
        port_ = listening_port(log_path());
        REQUIRE_MESSAGE(port_ > 0, log());
        REQUIRE_MESSAGE(answers(port_), log());
        const auto pub = util::split(util::trim(util::read_file(dir_ / "host.pub").value_or("")), ' ');
        REQUIRE(pub.size() >= 2);
        REQUIRE(util::write_file_atomic(dir_ / "known_hosts", std::format("[127.0.0.1]:{} {} {}\n", port_, pub[0], pub[1])));
    }
    ~SftpServe() {
        try {
            server_.reset(); // before the folder: it holds its log open
            std::error_code ec;
            if (!dir_.empty()) std::filesystem::remove_all(dir_, ec);
        } catch (...) {
            std::fputs("rclone serve sftp's folder wasn't removed\n", stderr);
        }
    }
    SftpServe(const SftpServe&) = delete;
    SftpServe& operator=(const SftpServe&) = delete;
    SftpServe(SftpServe&&) = delete;
    SftpServe& operator=(SftpServe&&) = delete;

    [[nodiscard]] bool here() const { return server_.has_value(); }
    [[nodiscard]] std::filesystem::path dir() const { return dir_; }
    [[nodiscard]] std::filesystem::path served() const { return dir_ / "served"; }
    [[nodiscard]] std::string log() const { return util::read_file(log_path()).value_or(""); }
    // The password logins it was asked for so far, and the public keys offered to it.
    [[nodiscard]] int password_attempts() const { return count_lines(log_path(), "Password login attempt for "); }
    [[nodiscard]] int key_attempts() const { return count_lines(log_path(), "Public key login attempt for "); }
    // Its address, user and pinned key, with short waits; no way to log in yet.
    [[nodiscard]] ssh::Target target() const {
        ssh::Target t;
        t.host = "127.0.0.1";
        t.port = port_;
        t.user = user_;
        t.known_hosts = dir_ / "known_hosts";
        t.connect_timeout = std::chrono::seconds(10);
        t.timeout = std::chrono::seconds(10);
        return t;
    }

private:
    [[nodiscard]] std::filesystem::path log_path() const { return dir_ / "serve.log"; }
    std::string user_;
    std::filesystem::path dir_;
    int port_ = 0;
    std::optional<RcloneServe> server_;
};

} // namespace grab::test
#endif
