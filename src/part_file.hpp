#pragma once

// One part of an archive set, as the unpacking (src/unpack.cpp) and the .sfv check (src/sfv.cpp)
// read it: opened read-only and shared with every other program, read from a position of its own
// that a seek moves. On Windows through CreateFileW, so a \\?\ path, or the programs' long-path
// manifest, reaches past 260 characters.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>

namespace grab::unpack {

class PartFile {
public:
    // Why a part couldn't be opened.
    struct Error {
        bool missing = false; // it isn't there (nor, maybe, its folder)
        std::string message;  // the system's words
    };

    PartFile() = default;
    PartFile(PartFile&& other) noexcept;
    PartFile& operator=(PartFile&& other) noexcept;
    PartFile(const PartFile&) = delete;
    PartFile& operator=(const PartFile&) = delete;
    ~PartFile();

    // A file on a disk: a folder, a device or a pipe is refused.
    [[nodiscard]] static std::expected<PartFile, Error> open(const std::filesystem::path& p);
    [[nodiscard]] bool is_open() const;
    [[nodiscard]] std::uint64_t size() const { return size_; }
    [[nodiscard]] std::uint64_t position() const { return position_; }
    // Up to `out.size()` bytes from the position, which moves past them: fewer only where the file
    // ends, none there.
    [[nodiscard]] std::expected<std::size_t, std::string> read(std::span<std::byte> out);
    // Moves the position to `to`; false (and the position unchanged) past the end.
    bool seek(std::uint64_t to);
    void close();

private:
    std::uint64_t size_ = 0;
    std::uint64_t position_ = 0;
#ifdef _WIN32
    void* h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

} // namespace grab::unpack
