#include "part_file.hpp"

#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <utility>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace grab::unpack {

PartFile::PartFile(PartFile&& other) noexcept
    : size_(std::exchange(other.size_, 0)), position_(std::exchange(other.position_, 0)) {
#ifdef _WIN32
    h_ = std::exchange(other.h_, nullptr);
#else
    fd_ = std::exchange(other.fd_, -1);
#endif
}

PartFile& PartFile::operator=(PartFile&& other) noexcept {
    if (this != &other) {
        close();
        size_ = std::exchange(other.size_, 0);
        position_ = std::exchange(other.position_, 0);
#ifdef _WIN32
        h_ = std::exchange(other.h_, nullptr);
#else
        fd_ = std::exchange(other.fd_, -1);
#endif
    }
    return *this;
}

PartFile::~PartFile() {
    close();
}

void PartFile::close() {
#ifdef _WIN32
    if (h_ != nullptr) CloseHandle(std::exchange(h_, nullptr));
#else
    if (fd_ >= 0) ::close(std::exchange(fd_, -1));
#endif
    size_ = 0;
    position_ = 0;
}

bool PartFile::is_open() const {
#ifdef _WIN32
    return h_ != nullptr;
#else
    return fd_ >= 0;
#endif
}

bool PartFile::seek(std::uint64_t to) {
    if (to > size_) return false;
    position_ = to;
    return true;
}

#ifdef _WIN32

std::expected<PartFile, PartFile::Error> PartFile::open(const std::filesystem::path& p) {
    // Shared with every other program, deleting too, as read_file_if_exists opens a file. A folder
    // can't be opened without FILE_FLAG_BACKUP_SEMANTICS, so it fails here (access denied).
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return std::unexpected(
            Error{.missing = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND, .message = util::error_message(e)});
    }
    PartFile f;
    f.h_ = h;
    LARGE_INTEGER size{};
    if (GetFileType(h) != FILE_TYPE_DISK) return std::unexpected(Error{.missing = false, .message = "it isn't a file"});
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0) {
        return std::unexpected(Error{.missing = false, .message = util::error_message(GetLastError())});
    }
    f.size_ = static_cast<std::uint64_t>(size.QuadPart);
    return f;
}

std::expected<std::size_t, std::string> PartFile::read(std::span<std::byte> out) {
    std::size_t done = 0;
    while (done < out.size() && position_ < size_) {
        // At the position of its own, so nothing else's seek moves it.
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(position_ & 0xFFFFFFFFU);
        at.OffsetHigh = static_cast<DWORD>(position_ >> 32U);
        DWORD got = 0;
        const auto n = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, std::size_t{1} << 30U));
        if (!ReadFile(h_, out.data() + done, n, &got, &at)) {
            if (const DWORD e = GetLastError(); e != ERROR_HANDLE_EOF) return util::fail(util::error_message(e));
        }
        if (got == 0) break; // it ends here, shorter than it was when opened
        done += got;
        position_ += got;
    }
    return done;
}

#else

std::expected<PartFile, PartFile::Error> PartFile::open(const std::filesystem::path& p) {
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const int e = errno;
        return std::unexpected(Error{.missing = e == ENOENT, .message = util::error_message(static_cast<unsigned long>(e))});
    }
    PartFile f;
    f.fd_ = fd;
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return std::unexpected(Error{.missing = false, .message = "it isn't a file"});
    f.size_ = static_cast<std::uint64_t>(st.st_size);
    return f;
}

std::expected<std::size_t, std::string> PartFile::read(std::span<std::byte> out) {
    std::size_t done = 0;
    while (done < out.size() && position_ < size_) {
        const ssize_t got = pread(fd_, out.data() + done, out.size() - done, static_cast<off_t>(position_));
        if (got < 0) {
            if (errno == EINTR) continue;
            return util::fail(util::error_message(static_cast<unsigned long>(errno)));
        }
        if (got == 0) break;
        done += static_cast<std::size_t>(got);
        position_ += static_cast<std::uint64_t>(got);
    }
    return done;
}

#endif

} // namespace grab::unpack
