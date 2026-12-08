#pragma once

// Removing an unpacked set's archives (AFTER-DOWNLOAD.md 3.5): to the Recycle Bin, or deleted for
// good, as Settings → Transfers → After unpacking says. Only the files given are touched, each by
// its own path: nothing is ever removed by a name pattern.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace grab::trash {

// Why a file stayed.
enum class Stayed {
    no,      // it went
    no_bin,  // its drive has no Recycle Bin (a network share, a substituted drive, some removable ones)
    too_big, // the drive's Recycle Bin can't take them all (bigger than its MaxCapacity together)
    failed,  // `why` says why: another program has it open, the bin deletes at once, its size can't be read
};

// What became of one file.
struct Gone {
    Stayed stayed = Stayed::failed;
    std::string why;           // Stayed::failed: the system's words
    std::filesystem::path bin; // recycle: the file's own place in the Recycle Bin, when Windows gave it
};

// Moves `files` to the Recycle Bin, in one Shell operation with no UI (IFileOperation with
// FOFX_RECYCLEONDELETE, on a thread of its own with COM). With no UI, Windows deletes for good what
// it can't recycle; grab doesn't let it:
//   - per drive, first: a drive with no bin keeps its files, and so does one whose bin can't take
//     them all (their sizes added up against the bin's MaxCapacity for this user, read only from
//     Explorer's settings; set to delete at once, or not readable: kept too). Windows doesn't tell
//     the progress sink about a file too big for the bin (measured: it deletes it for good);
//   - the progress sink refuses, before the delete, any file Windows wouldn't recycle (no
//     TSF_DELETE_RECYCLE_IF_POSSIBLE: a drive without a bin), which then stays where it is;
//   - a file counts as recycled only when Windows says where in the bin it went.
// One result per file, in order. Windows only: elsewhere every file stays (Stayed::no_bin).
[[nodiscard]] std::vector<Gone> recycle(std::span<const std::filesystem::path> files);

// Deletes `files` for good (DeleteFileW), one by one: a file that can't be deleted (another program
// has it open) stays. One result per file, in order.
[[nodiscard]] std::vector<Gone> remove(std::span<const std::filesystem::path> files);

namespace detail {

// What Windows says of one drive's Recycle Bin for this user (read only, before the Shell is asked).
struct Bin {
    bool has_bin = false;                         // SHQueryRecycleBinW answers for the drive
    bool volume_known = false;                    // its volume's GUID could be read
    std::optional<std::uint32_t> max_capacity_mb; // Explorer's BitBucket\Volume\{GUID}: MaxCapacity
    std::optional<std::uint32_t> nuke_on_delete;  // and NukeOnDelete
};
// recycle's rule for one drive's files, `bytes` in all: why they stay (no bin, its size or setting
// unknown, set to delete at once, more than MaxCapacity), or nullopt when the Shell may have them.
[[nodiscard]] std::optional<Gone> bin_room(const Bin& bin, std::uint64_t bytes, const std::string& drive);
// recycle without that rule, every file straight to the Shell with the progress sink's checks: for
// the test that proves the sink keeps a file on a drive with no bin. Never for grab's own use.
[[nodiscard]] std::vector<Gone> recycle_unchecked(std::span<const std::filesystem::path> files);

} // namespace detail

// The words for a file that stayed, with `drive` as space::drive_of shows it: "E: has no Recycle
// Bin", "it doesn't fit in E:'s Recycle Bin", or Gone::why.
[[nodiscard]] std::string stayed_words(const Gone& gone, const std::string& drive);

} // namespace grab::trash
