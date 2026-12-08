#pragma once

// The .sfv files that come with scene releases (AFTER-DOWNLOAD.md 3.7): a line per file, its name
// and its CRC32. grab checks a set's parts against them before it reads the set, so a part that is
// damaged or missing is known first, by name. An .sfv only catches accidents (whoever can change
// the parts can change it too): it checks the download and the disk, not who made the release.
//
// An .sfv's names are only ever compared with the names of the set's own parts, which come from
// the folder's listing: a path taken from an .sfv is never opened.

#include "unpack_set.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::sfv {

struct Line {
    std::string name; // UTF-8, as the line gives it
    std::uint32_t crc = 0;
};

struct Parsed {
    std::vector<Line> lines;
    std::size_t ignored = 0; // lines that are neither empty, a comment nor "name crc32", left out
};

// The lines of an .sfv's text: CRLF or LF, a UTF-8 BOM at the start, ';' starting a comment. Each
// line is a name, spaces or tabs, and its CRC32 as 8 hex digits (either case); spaces inside the name
// are kept. A line holding a NUL, one longer than 4096 bytes, or one whose name isn't UTF-8 is
// ignored, and so is every such line after the first 100 000.
[[nodiscard]] Parsed parse(std::string_view text);

// The .sfv at `p` (1 MiB at most), parsed.
[[nodiscard]] std::expected<Parsed, std::string> load(const std::filesystem::path& p);

// What the check found for one part.
enum class State {
    ok,         // read, and its CRC32 is the one the .sfv gives
    differs,    // read, and its CRC32 isn't (or two lines give it different ones)
    missing,    // not on disk: a gap in the set's numbers, a part the .sfv names, or one gone since
    not_listed, // on disk, but no .sfv line names it
    unreadable, // on disk, but it couldn't be read
};
// "ok", "differs", "missing", "not-listed", "unreadable".
[[nodiscard]] std::string_view state_name(State state);

struct PartCheck {
    std::string name;
    State state = State::missing;
    std::optional<std::uint32_t> expected; // the .sfv's CRC32 (its first line's, when lines differ)
    std::optional<std::uint32_t> got;      // the part's own, when it was read
    std::string error;                     // why it couldn't be read
};

struct Check {
    std::vector<PartCheck> parts; // in the set's order; on a cancel, those checked by then
    bool cancelled = false;
};

// Whether the .sfv covered every part of the set and each matched: the bytes of the parts are then
// the release's, which unpack::Options::sfv_passed tells the read.
[[nodiscard]] bool passed(const Check& check);

// The check's first problem in plain words, "" when it passed:
//   "show.r03 doesn't match the release's .sfv", "show.r07 is missing",
//   "the release's .sfv doesn't name show.r02", "show.r03 couldn't be read: <the system's words>",
//   "the .sfv check was cancelled"
[[nodiscard]] std::string problem(const Check& check);

struct Options {
    const std::atomic<bool>* cancel = nullptr; // set: the check stops between two reads, `cancelled`
    // Bytes read of the total to read (the parts on disk that a line names), never going back, and
    // the total itself last when the check ends without a cancel.
    std::function<void(std::uint64_t done, std::uint64_t total)> progress;
};

// Checks the set's `parts` (unpack_set::find's, in order) in `folder` against `lines` (those of
// every .sfv the set has). Each part on disk that a line names is read through CRC32 (zlib's);
// nothing else is opened. Lines that name none of the parts are left out.
[[nodiscard]] Check check(const std::filesystem::path& folder, std::span<const unpack_set::Part> parts,
                          std::span<const Line> lines, const Options& options);

} // namespace grab::sfv
