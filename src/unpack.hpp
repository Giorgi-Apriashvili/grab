#pragma once

// Reading the archives grab unpacks after a download (AFTER-DOWNLOAD.md 3.4): rar (RAR4 and RAR5,
// in one part or several) through RARLAB's UnRAR library, zip and 7z through libarchive; only
// src/unpack.cpp uses either. The first part's first bytes pick the reader, never its name. This
// is the read alone: a set's parts in their order, each entry's header and data, and whether every
// read was clean. Nothing is written to disk here.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace grab::unpack {

// What reading a set came to.
enum class Outcome {
    clean,       // every header and every byte of data read, every checksum right, and of a rar set
                 // every part read (of zip and 7z not yet checked: chunk 1b's own read callbacks)
    damaged,     // a read failed or warned (a checksum, a part missing or too short, a broken
                 // header), a part was never read, or a file's data wasn't as long as its header said
    unsupported, // the readers can't read it: a password protects it, it isn't a rar, zip or 7z,
                 // or it needs what they don't do (a packing method, more memory)
};
// "clean", "damaged", "unsupported".
[[nodiscard]] std::string_view outcome_name(Outcome outcome);

// What an entry is.
enum class Kind {
    file,
    folder,
    other, // a link, or anything else that isn't a file or a folder
};

// One entry, as the archive's header says.
struct Entry {
    std::string name;                  // UTF-8, with '/' between folders
    Kind kind = Kind::file;
    std::optional<std::uint64_t> size; // nullopt when the header doesn't say
};

// What a read hands on as it goes: each entry when its header was read, then a file's data in
// blocks, in order. Folders and links have none. What the sink throws ends the read and comes out
// of read_set.
struct Sink {
    std::function<void(const Entry&)> entry;
    std::function<void(std::span<const std::byte>)> data;
};

struct Result {
    Outcome outcome = Outcome::clean;
    std::string message;     // why, when not clean: "a part is missing: show.r02"
    std::string entry;       // the entry whose data failed; empty when a header or the opening did
    std::size_t entries = 0; // headers read
};

// Reads the set whose parts are `parts`, in this order (the first part first), to its end or to its
// first failure. Every result of a read other than a clean one fails it, warnings included:
// libarchive reports a 7z checksum error only as a warning. Of a rar set UnRAR opens the next parts
// itself, by its own naming from the first part's path: each must be one of `parts`, and a part it
// never opened fails the set, but only the first part's place in `parts` matters (two middle parts
// swapped in the list read clean, with the right bytes). RAR reads take turns within a process
// (UnRAR keeps its error state in one global).
[[nodiscard]] Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink);

} // namespace grab::unpack
