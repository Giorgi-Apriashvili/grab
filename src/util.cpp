#include "util.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <bcrypt.h>
#include <dpapi.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#endif

namespace grab::util {

std::string_view trim(std::string_view s) {
    constexpr std::string_view ws = " \t\r\n\v\f";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

std::string_view trim_typed(std::string_view s) {
    // Beside trim's: U+00A0, U+1680, U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F, U+3000, U+FEFF.
    constexpr auto spaces = std::to_array<std::string_view>(
        {"\u00A0", "\u1680", "\u2000", "\u2001", "\u2002", "\u2003", "\u2004", "\u2005", "\u2006", "\u2007", "\u2008",
         "\u2009", "\u200A", "\u2028", "\u2029", "\u202F", "\u205F", "\u3000", "\uFEFF"});
    for (bool more = true; more;) {
        s = trim(s);
        more = false;
        for (const auto space : spaces) {
            for (; s.starts_with(space); more = true) s.remove_prefix(space.size());
            for (; s.ends_with(space); more = true) s.remove_suffix(space.size());
        }
    }
    return s;
}

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        auto end = s.find(sep, start);
        if (end == std::string_view::npos) end = s.size();
        const auto item = trim(s.substr(start, end - start));
        if (!item.empty()) out.emplace_back(item);
        start = end + 1;
    }
    return out;
}

std::vector<std::string> split_args(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    bool in_arg = false;
    char quote = 0;
    for (const char c : s) {
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                cur += c;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            in_arg = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            if (in_arg) {
                out.push_back(cur);
                cur.clear();
                in_arg = false;
            }
            continue;
        }
        cur += c;
        in_arg = true;
    }
    if (in_arg) out.push_back(cur);
    return out;
}

std::string join(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += sep;
        out += items[i];
    }
    return out;
}

namespace {
std::atomic<SizeStyle> size_style_{SizeStyle::iec};
std::atomic<DateStyle> date_style_{DateStyle::iso};
} // namespace

void set_size_style(SizeStyle style) { size_style_.store(style); }
SizeStyle size_style() { return size_style_.load(); }
void set_date_style(DateStyle style) { date_style_.store(style); }
DateStyle date_style() { return date_style_.load(); }

std::string format_size(std::uint64_t bytes) { return format_size(bytes, size_style()); }

std::string format_size(std::uint64_t bytes, SizeStyle style) {
    using Units = std::array<const char*, 5>;
    constexpr Units iec = {"KiB", "MiB", "GiB", "TiB", "PiB"};
    constexpr Units explorer = {"KB", "MB", "GB", "TB", "PB"};
    constexpr Units si = {"kB", "MB", "GB", "TB", "PB"};
    const Units& units = style == SizeStyle::explorer ? explorer : style == SizeStyle::si ? si : iec;
    const double base = style == SizeStyle::si ? 1000.0 : 1024.0;
    if (static_cast<double>(bytes) < base) return std::format("{} B", bytes);
    double value = static_cast<double>(bytes) / base;
    std::size_t unit = 0;
    // As written with one decimal: 1023.96 KiB would read "1024.0 KiB".
    while (std::round(value * 10) / 10 >= base && unit + 1 < units.size()) {
        value /= base;
        ++unit;
    }
    return std::format("{:.1f} {}", value, units[unit]);
}

namespace {

// Eight random hex digits, for a file made beside another one.
std::string random_suffix() {
    thread_local std::mt19937 gen{std::random_device{}()};
    return std::format("{:08x}", static_cast<std::uint32_t>(gen()));
}

#ifdef _WIN32

// Another program has the file open, and may let go of it in a moment.
bool busy(DWORD e) { return e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION; }

// Moves the new file `tmp`, open as `h` with DELETE access, over `target`, and closes `h`. With
// POSIX semantics this also replaces a file that others have open while sharing delete, as
// read_file opens it; MoveFileExW refuses any open file (review G216). File systems without them
// (FAT, some network shares) get MoveFileExW. A target another program holds without sharing
// delete is tried again for two seconds. Returns 0 or the Win32 error.
DWORD replace_with(HANDLE h, const std::filesystem::path& tmp, const std::filesystem::path& target) {
    std::error_code ec;
    const std::wstring name = std::filesystem::absolute(target, ec).wstring();
    std::vector<char> buf(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, name.c_str(), info->FileNameLength);
    DWORD e = 0;
    for (int attempt = 0;; ++attempt) {
        if (SetFileInformationByHandle(h, FileRenameInfoEx, info, static_cast<DWORD>(buf.size()))) {
            CloseHandle(h);
            return 0;
        }
        e = GetLastError();
        if (!busy(e) || attempt == 40) break;
        Sleep(50);
    }
    CloseHandle(h);
    if (busy(e)) return e;
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
        e = GetLastError();
        if (!busy(e) || attempt == 40) return e;
        Sleep(50);
    }
}

#endif

} // namespace

bool long_paths() {
#ifdef _WIN32
    // ntdll's answer for this process (Windows 10 1607 and later; before, never).
    static const bool on = [] {
        using Fn = BOOLEAN(NTAPI*)();
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto fn = ntdll != nullptr ? reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlAreLongPathsEnabled")) : nullptr;
        return fn != nullptr && fn() != FALSE;
    }();
    return on;
#else
    return true;
#endif
}

std::optional<std::string> too_long(const std::filesystem::path& p, std::size_t extra) {
    return too_long(p, extra, long_paths());
}

std::optional<std::string> too_long(const std::filesystem::path& p, std::size_t extra, bool long_paths_on) {
    constexpr std::size_t max_path = 259; // MAX_PATH, less its NUL
    const std::size_t n = p.native().size() + extra;
    if (long_paths_on || n <= max_path) return std::nullopt;
    return std::format("{} is too long for Windows here ({} characters with grab's own files beside it, {} at most "
                       "while long paths are off): turn them on (\"Enable Win32 long paths\"), or save to a "
                       "shorter folder",
                       path_to_utf8(p), n, max_path);
}

std::expected<void, std::string> place_file(const std::filesystem::path& p, std::string_view data,
                                            std::optional<std::int64_t> unix_ns) {
    const auto failed = [&](unsigned long code) {
        return failf("cannot write {}: {}", path_to_utf8(p), error_message(code));
    };
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::filesystem::path tmp;
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 8 && h == INVALID_HANDLE_VALUE; ++attempt) {
        tmp = p.parent_path() / ("~grab-" + random_suffix() + ".tmp");
        h = CreateFileW(tmp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) return failed(GetLastError());
    }
    if (h == INVALID_HANDLE_VALUE) return failed(ERROR_FILE_EXISTS);
    DWORD e = 0;
    while (e == 0 && !data.empty()) {
        DWORD written = 0;
        const DWORD n = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 30));
        if (!WriteFile(h, data.data(), n, &written, nullptr)) e = GetLastError();
        else if (written == 0) e = ERROR_WRITE_FAULT;
        data.remove_prefix(written);
    }
    if (e == 0 && unix_ns) {
        const std::int64_t ticks = *unix_ns / 100 + 116444736000000000LL; // 100 ns since 1601
        const FILETIME ft{static_cast<DWORD>(ticks & 0xFFFFFFFF), static_cast<DWORD>(ticks >> 32)};
        if (!SetFileTime(h, nullptr, nullptr, &ft)) e = GetLastError();
    }
    if (e == 0) {
        e = replace_with(h, tmp, p);
    } else {
        CloseHandle(h);
    }
    if (e != 0) {
        DeleteFileW(tmp.c_str());
        return failed(e);
    }
#else
    int fd = -1;
    for (int attempt = 0; attempt < 8 && fd < 0; ++attempt) {
        tmp = p.parent_path() / ("~grab-" + random_suffix() + ".tmp");
        fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno != EEXIST) return failed(errno);
    }
    if (fd < 0) return failed(EEXIST);
    int e = 0;
    while (e == 0 && !data.empty()) {
        const ssize_t written = ::write(fd, data.data(), data.size());
        if (written > 0) data.remove_prefix(static_cast<std::size_t>(written));
        else if (written == 0) e = EIO;
        else if (errno != EINTR) e = errno;
    }
    if (e == 0 && unix_ns) {
        timespec times[2];
        times[0].tv_sec = 0;
        times[0].tv_nsec = UTIME_OMIT;
        times[1].tv_sec = static_cast<time_t>(*unix_ns / 1'000'000'000);
        times[1].tv_nsec = static_cast<long>(*unix_ns % 1'000'000'000);
        if (futimens(fd, times) != 0) e = errno;
    }
    if (::close(fd) != 0 && e == 0) e = errno;
    if (e == 0 && ::rename(tmp.c_str(), p.c_str()) != 0) e = errno;
    if (e != 0) {
        ::unlink(tmp.c_str());
        return failed(static_cast<unsigned long>(e));
    }
#endif
    return {};
}

std::expected<void, std::string> write_file_atomic(const std::filesystem::path& p, std::string_view text) {
    const auto failed = [&](unsigned long code) {
        return failf("cannot write {}: {}", path_to_utf8(p), error_message(code));
    };
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::filesystem::path tmp;
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 8 && h == INVALID_HANDLE_VALUE; ++attempt) {
        // A short name beside it: `p`'s own name plus a suffix could pass Windows' 255 for a name,
        // and a download's progress then never got saved (review G70). Shared: it is still open here for a
        // moment once it has p's name (replace_with), when another grab may read p or replace it in turn.
        tmp = p.parent_path() / ("~grab-" + random_suffix() + ".tmp");
        h = CreateFileW(tmp.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) return failed(GetLastError());
    }
    if (h == INVALID_HANDLE_VALUE) return failed(ERROR_FILE_EXISTS);
    DWORD e = 0;
    while (e == 0 && !text.empty()) {
        DWORD written = 0;
        const DWORD n = static_cast<DWORD>(std::min<std::size_t>(text.size(), 1u << 30));
        if (!WriteFile(h, text.data(), n, &written, nullptr)) e = GetLastError();
        else if (written == 0) e = ERROR_WRITE_FAULT;
        text.remove_prefix(written);
    }
    // On the disk before it takes p's place: a crash then leaves the old text or the new one.
    if (e == 0 && !FlushFileBuffers(h)) e = GetLastError();
    if (e == 0) {
        e = replace_with(h, tmp, p);
    } else {
        CloseHandle(h);
    }
    if (e != 0) {
        DeleteFileW(tmp.c_str());
        return failed(e);
    }
#else
    int fd = -1;
    for (int attempt = 0; attempt < 8 && fd < 0; ++attempt) {
        tmp = p.parent_path() / ("~grab-" + random_suffix() + ".tmp");
        fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) return failed(errno);
    }
    if (fd < 0) return failed(EEXIST);
    int e = 0;
    while (e == 0 && !text.empty()) {
        const ssize_t written = ::write(fd, text.data(), text.size());
        if (written > 0) text.remove_prefix(static_cast<std::size_t>(written));
        else if (written == 0) e = EIO;
        else if (errno != EINTR) e = errno;
    }
    if (e == 0 && ::fsync(fd) != 0) e = errno;
    if (::close(fd) != 0 && e == 0) e = errno;
    if (e == 0 && ::rename(tmp.c_str(), p.c_str()) != 0) e = errno;
    if (e != 0) {
        ::unlink(tmp.c_str());
        return failed(static_cast<unsigned long>(e));
    }
#endif
    return {};
}

std::expected<std::filesystem::path, std::string> move_aside(const std::filesystem::path& p, std::string_view tag) {
    const auto now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    const auto stamp = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                   tm.tm_hour, tm.tm_min, tm.tm_sec);
    for (int n = 1; n <= 20; ++n) {
        auto to = p;
        to += std::format(".{}-{}{}", tag, stamp, n == 1 ? std::string() : std::format("-{}", n));
        // Never over another file: that name is taken, the next one is tried.
#ifdef _WIN32
        if (MoveFileExW(p.c_str(), to.c_str(), 0)) return to;
        const DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) {
            return failf("cannot move {} aside: {}", path_to_utf8(p), error_message(e));
        }
#else
        std::error_code ec;
        if (std::filesystem::exists(to, ec)) continue;
        if (::rename(p.c_str(), to.c_str()) == 0) return to;
        return failf("cannot move {} aside: {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
#endif
    }
    return failf("cannot move {} aside: too many files of that name", path_to_utf8(p));
}

FileLock::FileLock(FileLock&& other) noexcept {
#ifdef _WIN32
    std::swap(handle_, other.handle_);
#else
    std::swap(fd_, other.fd_);
#endif
}

FileLock& FileLock::operator=(FileLock&& other) noexcept {
    if (this != &other) {
        release();
#ifdef _WIN32
        std::swap(handle_, other.handle_);
#else
        std::swap(fd_, other.fd_);
#endif
    }
    return *this;
}

FileLock::~FileLock() { release(); }

// Closing the file ends the lock (also when the process dies).
void FileLock::release() {
#ifdef _WIN32
    if (handle_ != nullptr) CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
#else
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
#endif
}

std::expected<FileLock, std::string> lock_file(const std::filesystem::path& p, std::chrono::milliseconds wait) {
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    const auto until = std::chrono::steady_clock::now() + wait;
    FileLock lock;
#ifdef _WIN32
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return failf("cannot open {}: {}", path_to_utf8(p), error_message(GetLastError()));
    lock.handle_ = h;
    for (;;) {
        OVERLAPPED at{};
        if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) return lock;
        if (const DWORD e = GetLastError(); e != ERROR_LOCK_VIOLATION) {
            return failf("cannot lock {}: {}", path_to_utf8(p), error_message(e));
        }
        if (std::chrono::steady_clock::now() >= until) return failf("{} stayed locked", path_to_utf8(p));
        Sleep(20);
    }
#else
    const int fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return failf("cannot open {}: {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
    lock.fd_ = fd;
    for (;;) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) return lock;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            return failf("cannot lock {}: {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
        }
        if (std::chrono::steady_clock::now() >= until) return failf("{} stayed locked", path_to_utf8(p));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
#endif
}

bool write_new_file(const std::filesystem::path& p, std::string_view text) {
    bool ok = true;
#ifdef _WIN32
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    while (ok && !text.empty()) {
        DWORD written = 0;
        const DWORD n = static_cast<DWORD>(std::min<std::size_t>(text.size(), 1u << 30));
        ok = WriteFile(h, text.data(), n, &written, nullptr) && written > 0;
        text.remove_prefix(written);
    }
    ok = CloseHandle(h) && ok;
#else
    const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return false;
    while (ok && !text.empty()) {
        const ssize_t written = ::write(fd, text.data(), text.size());
        ok = written > 0;
        if (ok) text.remove_prefix(static_cast<std::size_t>(written));
    }
    ok = ::close(fd) == 0 && ok;
#endif
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(p, ec); // made just now, by us
    }
    return ok;
}

bool remove_if_unused(const std::filesystem::path& p) {
#ifdef _WIN32
    // Shared with nobody: the open fails while any other handle to the file is open, and the file
    // goes when this one closes, so nothing can open it in between.
    const HANDLE h = CreateFileW(p.c_str(), DELETE, 0, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
#else
    std::error_code ec;
    return std::filesystem::remove(p, ec);
#endif
}

std::string escape_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default: out += c;
        }
    }
    return out;
}

std::optional<std::string> unescape_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\') {
            out += s[i];
            continue;
        }
        if (++i == s.size()) return std::nullopt;
        switch (s[i]) {
        case '\\': out += '\\'; break;
        case 't': out += '\t'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        default: return std::nullopt;
        }
    }
    return out;
}

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

namespace {
constexpr std::string_view base64_digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
} // namespace

std::string base64_encode(std::string_view bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t group = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            group = (group << 8) | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0U);
        }
        for (std::size_t k = 0; k < 4; ++k) {
            out += k <= n ? base64_digits[(group >> (18 - 6 * k)) & 0x3F] : '=';
        }
    }
    return out;
}

std::optional<std::string> base64_decode(std::string_view text) {
    while (text.ends_with('=')) text.remove_suffix(1);
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : text) {
        const auto v = base64_digits.find(c);
        if (v == std::string_view::npos) return std::nullopt;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

std::optional<std::int64_t> parse_unix_time(std::string_view text) {
    if (const auto dot = text.find('.'); dot != std::string_view::npos) {
        const auto fraction = text.substr(dot + 1);
        if (fraction.empty() || !std::ranges::all_of(fraction, [](char c) { return c >= '0' && c <= '9'; })) {
            return std::nullopt;
        }
        text = text.substr(0, dot);
    }
    std::int64_t n = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), n); // a '-', no '+'
    if (ec != std::errc{} || ptr != text.data() + text.size()) return std::nullopt;
    return n;
}

namespace {

struct Rfc3339 {
    int year = 0;
    std::int64_t seconds = 0; // since 1970 UTC
    std::int64_t nanos = 0;   // within the second
};

std::optional<Rfc3339> split_rfc3339(std::string_view t) {
    auto digits = [&](std::size_t pos, std::size_t n) -> std::optional<int> {
        if (pos + n > t.size()) return std::nullopt;
        int v = 0;
        for (std::size_t i = pos; i < pos + n; ++i) {
            if (t[i] < '0' || t[i] > '9') return std::nullopt;
            v = v * 10 + (t[i] - '0');
        }
        return v;
    };
    // YYYY-MM-DDTHH:MM:SS
    if (t.size() < 20 || t[4] != '-' || t[7] != '-' || (t[10] != 'T' && t[10] != 't' && t[10] != ' ') ||
        t[13] != ':' || t[16] != ':') {
        return std::nullopt;
    }
    auto y = digits(0, 4), mo = digits(5, 2), d = digits(8, 2), h = digits(11, 2), mi = digits(14, 2),
         s = digits(17, 2);
    if (!y || !mo || !d || !h || !mi || !s || *mo < 1 || *mo > 12 || *d < 1 || *d > 31) return std::nullopt;
    std::size_t pos = 19;
    std::int64_t nanos = 0;
    if (pos < t.size() && t[pos] == '.') {
        ++pos;
        int n = 0;
        while (pos < t.size() && t[pos] >= '0' && t[pos] <= '9') {
            if (n < 9) {
                nanos = nanos * 10 + (t[pos] - '0');
                ++n;
            }
            ++pos;
        }
        for (; n < 9; ++n) nanos *= 10;
    }
    std::int64_t offset_s = 0;
    if (pos < t.size() && (t[pos] == 'Z' || t[pos] == 'z')) {
        ++pos;
    } else if (pos < t.size() && (t[pos] == '+' || t[pos] == '-')) {
        auto oh = digits(pos + 1, 2), om = digits(pos + 4, 2);
        if (!oh || !om || pos + 3 >= t.size() || t[pos + 3] != ':') return std::nullopt;
        offset_s = (*oh * 3600 + *om * 60) * (t[pos] == '-' ? -1 : 1);
        pos += 6;
    } else {
        return std::nullopt;
    }
    if (pos != t.size()) return std::nullopt;
    // Days since 1970-01-01 (civil calendar, H. Hinnant's days_from_civil).
    const int yy = *y - (*mo <= 2 ? 1 : 0);
    const int era = (yy >= 0 ? yy : yy - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(yy - era * 400);
    const unsigned mp = static_cast<unsigned>((*mo + 9) % 12);
    const unsigned doy = (153 * mp + 2) / 5 + static_cast<unsigned>(*d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
    return Rfc3339{*y, days * 86400 + *h * 3600 + *mi * 60 + *s - offset_s, nanos};
}

} // namespace

std::optional<std::int64_t> parse_rfc3339(std::string_view text) {
    const auto t = split_rfc3339(text);
    // int64 nanoseconds reach from 1677-09-21 to 2262-04-11; whole years, with any offset, fit.
    if (!t || t->year < 1678 || t->year > 2261) return std::nullopt;
    return t->seconds * 1'000'000'000 + t->nanos;
}

std::optional<std::int64_t> parse_rfc3339_seconds(std::string_view text) {
    const auto t = split_rfc3339(text);
    if (!t) return std::nullopt;
    return t->seconds;
}

std::string local_date(std::int64_t unix_seconds) { return local_date(unix_seconds, date_style()); }

std::string local_date(std::int64_t unix_seconds, DateStyle style) {
    const auto t = static_cast<std::time_t>(unix_seconds);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0) return {};
    if (style == DateStyle::windows) {
        // The user's short date (LOCALE_SSHORTDATE), as the page's formatter writes it from the
        // same pattern; ISO when Windows can't.
        SYSTEMTIME st{};
        st.wYear = static_cast<WORD>(tm.tm_year + 1900);
        st.wMonth = static_cast<WORD>(tm.tm_mon + 1);
        st.wDayOfWeek = static_cast<WORD>(tm.tm_wday);
        st.wDay = static_cast<WORD>(tm.tm_mday);
        std::array<wchar_t, 128> text{};
        if (GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, text.data(),
                            static_cast<int>(text.size()), nullptr) > 0) {
            return to_utf8(text.data());
        }
    }
#else
    if (localtime_r(&t, &tm) == nullptr) return {};
    (void)style; // Windows' regional format only
#endif
    return std::format("{:04}-{:02}-{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

std::filesystem::path path_from_utf8(std::string_view s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::expected<std::optional<std::string>, std::string> read_file_if_exists(const std::filesystem::path& p) {
    std::string out;
#ifdef _WIN32
    // Sharing delete as well: grab may replace the file while this reads it (write_file_atomic).
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return std::nullopt;
        return failf("cannot open '{}': {}", path_to_utf8(p), error_message(e));
    }
    constexpr DWORD chunk = 1 << 16;
    std::size_t have = 0;
    DWORD e = 0;
    for (;;) {
        out.resize(have + chunk);
        DWORD got = 0;
        if (!ReadFile(h, out.data() + have, chunk, &got, nullptr)) {
            e = GetLastError();
            break;
        }
        if (got == 0) break;
        have += got;
    }
    CloseHandle(h);
    out.resize(have);
#else
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return std::nullopt;
        return failf("cannot open '{}': {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
    }
    char buf[1 << 16];
    int e = 0;
    for (;;) {
        const ssize_t got = ::read(fd, buf, sizeof(buf));
        if (got > 0) out.append(buf, static_cast<std::size_t>(got));
        else if (got == 0) break;
        else if (errno != EINTR) {
            e = errno;
            break;
        }
    }
    ::close(fd);
#endif
    if (e != 0) return failf("cannot read '{}': {}", path_to_utf8(p), error_message(static_cast<unsigned long>(e)));
    return out;
}

std::expected<std::string, std::string> read_file(const std::filesystem::path& p) {
    auto text = read_file_if_exists(p);
    if (!text) return fail(text.error());
    if (!*text) {
#ifdef _WIN32
        return failf("cannot open '{}': {}", path_to_utf8(p), error_message(ERROR_FILE_NOT_FOUND));
#else
        return failf("cannot open '{}': {}", path_to_utf8(p), error_message(ENOENT));
#endif
    }
    return std::move(**text);
}

namespace {

// md5_file's turns (local_hashes_at_once).
struct LocalHashes {
    std::mutex mutex;
    std::condition_variable_any changed;
    int running = 0;
};

LocalHashes& local_hashes() {
    static LocalHashes hashes;
    return hashes;
}

} // namespace

std::expected<std::string, std::string> md5_file(const std::filesystem::path& p, const FileHashOptions& options) {
    LocalHashes& hashes = local_hashes();
    {
        std::unique_lock lock(hashes.mutex);
        if (!hashes.changed.wait(lock, options.stop, [&] { return hashes.running < local_hashes_at_once; }))
            return fail("stopped");
        ++hashes.running;
    }
    struct Turn {
        LocalHashes& hashes;
        ~Turn() {
            {
                std::scoped_lock lock(hashes.mutex);
                --hashes.running;
            }
            hashes.changed.notify_all();
        }
    } turn{hashes};

    // Read with the system's own calls: a C++ stream took a fifth off the speed (phase 5).
#ifdef _WIN32
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return failf("cannot open '{}': {}", path_to_utf8(p), error_message(GetLastError()));
    struct Closer {
        HANDLE h;
        ~Closer() { CloseHandle(h); }
    } closer{h};
#else
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return failf("cannot open '{}': {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
    struct Closer {
        int fd;
        ~Closer() { ::close(fd); }
    } closer{fd};
#endif
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_md5(), nullptr) != 1) return fail("MD5 is not available (OpenSSL)");
    std::vector<char> buffer(std::size_t{1} << 20);
    std::uint64_t done = 0;
    for (;;) {
        if (options.stop.stop_requested()) return fail("stopped");
#ifdef _WIN32
        DWORD got = 0;
        if (!ReadFile(h, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr))
            return failf("cannot read '{}': {}", path_to_utf8(p), error_message(GetLastError()));
#else
        const ssize_t got = ::read(fd, buffer.data(), buffer.size());
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return failf("cannot read '{}': {}", path_to_utf8(p), error_message(static_cast<unsigned long>(errno)));
#endif
        if (got == 0) break;
        if (EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<std::size_t>(got)) != 1) return fail("MD5 failed (OpenSSL)");
        done += static_cast<std::uint64_t>(got);
        if (options.progress) options.progress(done);
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &size) != 1) return fail("MD5 failed (OpenSSL)");
    std::string hex;
    hex.reserve(std::size_t{size} * 2);
    for (unsigned int i = 0; i < size; ++i) hex += std::format("{:02x}", digest[i]);
    return hex;
}

std::string sha256_hex(std::string_view data) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    EVP_Digest(data.data(), data.size(), digest.data(), &size, EVP_sha256(), nullptr);
    std::string hex;
    hex.reserve(std::size_t{size} * 2);
    for (unsigned int i = 0; i < size; ++i) hex += std::format("{:02x}", digest[i]);
    return hex;
}

#ifdef _WIN32

std::string error_message(unsigned long code) {
    LPWSTR buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::string msg = n != 0 ? to_utf8(std::wstring_view(buf, n)) : std::string{};
    if (buf != nullptr) LocalFree(buf);
    msg = std::string(trim(msg));
    if (msg.empty()) msg = std::format("Win32 error {}", code);
    return msg;
}

std::wstring to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                      nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n,
                        nullptr, nullptr);
    return out;
}

std::optional<std::string> getenv_utf8(const char* name) {
    const std::wstring wname = to_wide(name);
    const DWORD n = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring buf(n, L'\0');
    const DWORD written = GetEnvironmentVariableW(wname.c_str(), buf.data(), n);
    buf.resize(written);
    return to_utf8(buf);
}

std::filesystem::path config_home() {
    if (auto a = getenv_utf8("APPDATA"); a && !a->empty()) return path_from_utf8(*a);
    if (auto u = getenv_utf8("USERPROFILE"); u && !u->empty())
        return path_from_utf8(*u) / "AppData" / "Roaming";
    return std::filesystem::current_path();
}

std::filesystem::path local_data_home() {
    if (auto l = getenv_utf8("LOCALAPPDATA"); l && !l->empty()) return path_from_utf8(*l);
    return config_home();
}

bool stdin_is_tty() {
    // _isatty() is also true for other character devices such as NUL, which would make grab
    // prompt when started with stdin redirected; only a real console has a console mode.
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    return in != nullptr && in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode) != 0;
}

std::optional<std::string> read_secret_line() {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    const bool console = in != nullptr && in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode);
    if (console) SetConsoleMode(in, mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT));
    std::string line;
    const bool ok = static_cast<bool>(std::getline(std::cin, line));
    if (console) {
        SetConsoleMode(in, mode);
        std::fputs("\n", stderr); // the Enter the user typed was not echoed
    }
    if (!ok) return std::nullopt;
    if (line.ends_with('\r')) line.pop_back();
    return line;
}

std::filesystem::path self_exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return std::filesystem::path(buf);
        }
        buf.resize(buf.size() * 2); // truncated: long path
    }
}

namespace {

// The digest of what `read` gives in lower-case hex, with Windows' CNG `algorithm` (`size` bytes
// of digest). `read(buffer)` fills it and says how many bytes it put there, 0 at the end.
template <class Read>
std::expected<std::string, std::string> hash_chunks(Read&& read, LPCWSTR algorithm, std::size_t size,
                                                    std::string_view name) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, 0) < 0) {
        return failf("{} is not available (BCryptOpenAlgorithmProvider failed)", name);
    }
    struct Guard {
        BCRYPT_ALG_HANDLE& alg;
        BCRYPT_HASH_HANDLE& hash;
        ~Guard() {
            if (hash != nullptr) BCryptDestroyHash(hash);
            if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
        }
    } guard{alg, hash};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) {
        return fail("BCryptCreateHash failed");
    }

    std::vector<char> buf(1 << 16);
    for (;;) {
        const std::expected<std::size_t, std::string> n = read(buf);
        if (!n) return fail(n.error());
        if (*n == 0) break;
        if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(*n), 0) < 0) {
            return fail("BCryptHashData failed");
        }
    }

    std::vector<unsigned char> digest(size);
    if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        return fail("BCryptFinishHash failed");
    }
    std::string hex;
    hex.reserve(size * 2);
    for (const unsigned char b : digest) hex += std::format("{:02x}", b);
    return hex;
}

} // namespace

std::expected<std::string, std::string> sha256_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return failf("cannot open '{}'", path_to_utf8(p));
    const auto read = [&](std::vector<char>& buf) -> std::expected<std::size_t, std::string> {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        if (in.bad()) return failf("error reading '{}'", path_to_utf8(p));
        return static_cast<std::size_t>(in.gcount());
    };
    return hash_chunks(read, BCRYPT_SHA256_ALGORITHM, 32, "SHA-256");
}

std::expected<std::string, std::string> sha256_handle(void* file) {
    const auto read = [&](std::vector<char>& buf) -> std::expected<std::size_t, std::string> {
        DWORD got = 0;
        if (!ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            return fail(error_message(GetLastError()));
        }
        return std::size_t{got};
    };
    return hash_chunks(read, BCRYPT_SHA256_ALGORITHM, 32, "SHA-256");
}

namespace {

DATA_BLOB blob_of(std::string_view s) {
    return DATA_BLOB{static_cast<DWORD>(s.size()), reinterpret_cast<BYTE*>(const_cast<char*>(s.data()))};
}

// Copies a blob DPAPI allocated, then wipes and frees it.
std::string take(DATA_BLOB& b) {
    std::string out(reinterpret_cast<const char*>(b.pbData), b.cbData);
    SecureZeroMemory(b.pbData, b.cbData);
    LocalFree(b.pbData);
    return out;
}

} // namespace

std::optional<std::string> protect_for_user(std::string_view data, std::string_view purpose) {
    DATA_BLOB in = blob_of(data);
    DATA_BLOB entropy = blob_of(purpose);
    DATA_BLOB out{};
    if (!CryptProtectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return std::nullopt;
    return take(out);
}

std::optional<std::string> unprotect_for_user(std::string_view data, std::string_view purpose) {
    DATA_BLOB in = blob_of(data);
    DATA_BLOB entropy = blob_of(purpose);
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return std::nullopt;
    }
    return take(out);
}

#else

std::string error_message(unsigned long code) { return std::generic_category().message(static_cast<int>(code)); }

std::optional<std::string> getenv_utf8(const char* name) {
    const char* v = std::getenv(name);
    if (v == nullptr) return std::nullopt;
    return std::string(v);
}

std::filesystem::path config_home() {
    if (auto x = getenv_utf8("XDG_CONFIG_HOME"); x && !x->empty()) return path_from_utf8(*x);
    if (auto h = getenv_utf8("HOME"); h && !h->empty()) return path_from_utf8(*h) / ".config";
    return std::filesystem::current_path();
}

std::filesystem::path local_data_home() {
    if (auto x = getenv_utf8("XDG_CACHE_HOME"); x && !x->empty()) return path_from_utf8(*x);
    return path_from_utf8(getenv_utf8("HOME").value_or(".")) / ".cache";
}

bool stdin_is_tty() { return isatty(STDIN_FILENO) != 0; }

std::optional<std::string> read_secret_line() {
    termios old{};
    const bool console = tcgetattr(STDIN_FILENO, &old) == 0;
    if (console) {
        termios quiet = old;
        quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
    }
    std::string line;
    const bool ok = static_cast<bool>(std::getline(std::cin, line));
    if (console) {
        tcsetattr(STDIN_FILENO, TCSANOW, &old);
        std::fputs("\n", stderr);
    }
    if (!ok) return std::nullopt;
    return line;
}

std::filesystem::path self_exe_path() {
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : p;
}

std::expected<std::string, std::string> sha256_file(const std::filesystem::path&) {
    return fail("SHA-256 hashing is only implemented on Windows");
}

std::expected<std::string, std::string> sha256_handle(void*) {
    return fail("SHA-256 hashing is only implemented on Windows");
}

std::optional<std::string> protect_for_user(std::string_view data, std::string_view) { return std::string(data); }
std::optional<std::string> unprotect_for_user(std::string_view data, std::string_view) { return std::string(data); }

#endif

} // namespace grab::util
