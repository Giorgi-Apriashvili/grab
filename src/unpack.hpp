#pragma once

// Reading the archives grab unpacks after a download (AFTER-DOWNLOAD.md 3.4): rar (RAR4 and RAR5,
// in one part or several) through RARLAB's UnRAR library, zip and 7z through libarchive; only
// src/unpack.cpp uses either. The first part's first bytes pick the reader, never its name. This
// is the read alone: a set's parts in their order, each entry's header and data, and whether every
// read was clean. Nothing is written to disk here.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::unpack {

// What reading a set came to.
enum class Outcome {
    clean,       // every header (and in the data pass every byte of data) read, every checksum right,
                 // every part of the set read
    damaged,     // a read failed or warned (a checksum, a part missing or too short, a broken
                 // header), a part was never read, a file's data wasn't as long as its header said, or
                 // a RAR part doesn't end as its archive's end block says it must
    unsupported, // the readers can't read it: a password protects it, it isn't a rar, zip or 7z,
                 // or it needs what they don't do (a packing method, more memory)
    cancelled,   // Options::cancel was set: the read stopped there, which says nothing about the set
};
// "clean", "damaged", "unsupported", "cancelled".
[[nodiscard]] std::string_view outcome_name(Outcome outcome);

// What an entry is.
enum class Kind {
    file,
    folder,
    link,  // a symbolic or hard link, a junction, or RAR's copy of another entry
    other, // a device, a pipe or a socket: anything that isn't a file, a folder or a link
};
// "file", "folder", "link", "other".
[[nodiscard]] std::string_view kind_name(Kind kind);

// One entry, as the archive's header says.
struct Entry {
    std::string name;                  // UTF-8, with '/' between folders
    Kind kind = Kind::file;
    std::optional<std::uint64_t> size; // nullopt when the header doesn't say
    // When it was last changed, in nanoseconds since 1970 (UTC); nullopt when the header doesn't say.
    std::optional<std::int64_t> modified;
};

// What a read hands on as it goes: each entry when its header was read, then (in the data pass) a
// file's data in blocks, in order; folders and links have none. And its progress: bytes of the
// parts' total size, never going back, and the total itself last when the read ends clean. What
// the sink throws ends the read and comes out of read_set.
struct Sink {
    std::function<void(const Entry&)> entry;
    std::function<void(std::span<const std::byte>)> data;
    std::function<void(std::uint64_t done, std::uint64_t total)> progress;
};

// Which pass over the set a read is.
enum class Pass {
    data,    // every entry's header and data: each file's checksum is checked
    headers, // every entry's header, its data passed over (Sink::data isn't called): names, sizes,
             // kinds and passwords before anything is unpacked
};

struct Options {
    Pass pass = Pass::data;
    // The set's .sfv covered every part and each matched (sfv::passed): the parts' bytes are the
    // release's, so the end-block rule below is left out.
    bool sfv_passed = false;
    // Set: the read stops at its next block of data, its next header or its next part, as
    // `cancelled`.
    const std::atomic<bool>* cancel = nullptr;
};

struct Result {
    Outcome outcome = Outcome::clean;
    std::string message;      // why, when not clean: "a part is missing: show.r02"
    std::string entry;        // the entry whose data failed; empty when a header or the opening did
    std::size_t entries = 0;  // headers read
    std::vector<bool> opened; // per part, in the order given: whether the reader went to it
    // A clean RAR read whose part has no end marker (the end-block rule below): that part's name,
    // "show.r02". The files read are right, but whether the set is whole can't be told.
    std::string no_end;
};

// Reads the set whose parts are `parts`, in this order (the first part first), to its end or to its
// first failure. Every result of a read other than a clean one fails it, warnings included:
// libarchive reports a 7z checksum error only as a warning.
//
// Every part must be read: two whole archives named like the parts of one set, or a whole archive
// followed by a file that isn't a part, are damaged ("a part was never read: x"). Of a rar set
// UnRAR opens the next parts itself, by its own naming from the first part's path: each must be
// one of `parts`, but only the first part's place in `parts` matters (two middle parts swapped in
// the list read clean, with the right bytes). Of zip and 7z, grab's own callbacks hand libarchive
// the parts in order and note which it read: in the data pass every part must give it bytes, in the
// headers pass (which seeks past the data) every part must be reached.
//
// The end-block rule: UnRAR takes a RAR archive that ends exactly where a block would start as a
// whole one (archives without an end of archive block: RAR 1.5's, by UnRAR's own comments RAR 2.x's
// at times, and `rar -en`'s until WinRAR 6.10 dropped the switch). RAR4 always, and RAR5 without a
// quick open record, so a last part cut there loses its later files without a word. Unless the
// set's .sfv proved every part (Options::sfv_passed), each part of a RAR set is walked to its end
// of archive block. A part without one (no end marker) leaves the read clean but names the part
// in Result::no_end (the user's decision of 2026-12-08: such a set unpacks, and its archives are
// kept). A last part whose end block says another part follows fails ("a part is missing after
// show.r03: it says another part follows"), and so does a part before the last whose end block
// says none does, or a block header too short for its fields. Encrypted headers (-hp) can't be
// walked: the rule leaves such a set to UnRAR, which asks for the password anyway.
//
// RAR reads take turns within a process (UnRAR keeps its error state in one global).
[[nodiscard]] Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink, const Options& options);
// The data pass, with no .sfv and no cancel.
[[nodiscard]] Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink);

} // namespace grab::unpack
