#pragma once

// Free disk space before downloading: whether what a selection still needs fits on the drive it
// goes to. Partial downloads are sparse files that take space only as data arrives, so what a
// download still needs is what it has yet to fetch.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::space {

// The drive `path` is on, as shown: "E:", "\\server\share", or a mounted folder. Found from the
// nearest folder that exists (a Save-to folder may not yet), so paths on one drive give the same
// text, case aside.
[[nodiscard]] std::string drive_of(const std::filesystem::path& path);

// Bytes free for this user on `path`'s drive, from its nearest existing folder; nullopt when no
// folder of it exists to ask. Debug builds: the environment variable GRAB_TEST_FREE_BYTES caps
// it, to try a full drive: one number for every drive, or per drive as drive_of names it
// ("E:=1000000;C:=5000000"; a drive not named isn't capped).
[[nodiscard]] std::optional<std::uint64_t> free_bytes(const std::filesystem::path& path);

// What a Download's pick still needs in its folder, or what a download in the list still needs in
// its own (SAVETO.md 3.7: the picks of one Download can go to several drives).
struct Need {
    std::filesystem::path folder;
    std::uint64_t bytes = 0;
    bool partial = false; // at least that: the file list doesn't hold all of a folder
};
// A drive a Download doesn't fit on: what its picks need there, what the downloads already queued
// there still need, the free space, and whether the need is only a least (Need::partial).
struct Short {
    std::string drive;
    std::uint64_t need = 0;
    std::uint64_t queued = 0;
    std::uint64_t free = 0;
    bool partial = false;
    bool operator==(const Short&) const = default;
};
// How the drives are asked: drive_of and free_bytes, which tests replace.
struct Disk {
    std::function<std::string(const std::filesystem::path&)> drive_of;
    std::function<std::optional<std::uint64_t>(const std::filesystem::path&)> free_bytes;
};
[[nodiscard]] Disk real_disk();
// What a Download's picks need (`picks`), and what the downloads in the list still need (`queued`).
struct Needs {
    std::span<const Need> picks;
    std::span<const Need> queued;
};
// The drives the picks' needs don't fit on beside what's queued there, summed per drive (names
// compared ignoring case), in the order first needed; each folder's drive asked once. A drive the
// picks need nothing on, or whose free space can't be asked, isn't short.
[[nodiscard]] std::vector<Short> short_drives(const Needs& needs, const Disk& disk);

// What fetching the server file `remote_path` (`size` bytes) into `target` still writes: nothing
// when a copy of that size is there, the rest of grab's partial download of it, else all of it.
[[nodiscard]] std::uint64_t still_needed(const std::filesystem::path& target, std::string_view remote_path,
                                         std::uint64_t size);

// Whether `needed`, with what downloads already on the drive still need (`queued`), fits in
// `free`.
[[nodiscard]] constexpr bool fits(std::uint64_t needed, std::uint64_t queued, std::uint64_t free) {
    return needed <= free && queued <= free - needed;
}

// "not enough free space on E: (48.2 GiB needed, 31.0 GiB free)"
[[nodiscard]] std::string shortage(const std::string& drive, std::uint64_t needed, std::uint64_t free);

} // namespace grab::space
