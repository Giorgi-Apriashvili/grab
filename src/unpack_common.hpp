#pragma once

// What both sides of the unpacking child share (AFTER-DOWNLOAD.md 3.4, 3.6), apart from the readers:
// the names unpack_write.hpp gives its enums (placement_name, fate_name, end_name and the rest), the
// work folder's functions there (work_folder, is_work_folder, remove_work_folder), and below, for
// src/unpack_write.cpp, the disk helpers those share with the unpack itself. Kept out of
// src/unpack_write.cpp so that a program that only runs the child and reads its lines (grab-gui.exe)
// never links run(), and so none of the readers: libarchive, UnRAR, liblzma and zlib's inflate come
// with src/unpack.cpp, which run() calls (the gui-without-readers test holds this).

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace grab::unpack::common {

// The work folder's marker (is_work_folder): its file's name, its first line, and the purpose DPAPI
// mixes in; and the work folder's suffix (work_folder).
inline constexpr std::string_view marker_file = "grab-unpack.marker";
inline constexpr std::string_view marker_head = "grab unpack work folder 1";
inline constexpr std::string_view marker_purpose = "grab unpack work folder";
inline constexpr std::string_view work_suffix = ".grabunpack";

[[nodiscard]] std::string shown(const std::filesystem::path& p);
// The system's words without their last full stop, to go inside a sentence of grab's.
[[nodiscard]] std::string system_words(unsigned long code);
[[nodiscard]] std::string system_words(const std::error_code& ec);

// What a path holds, without following a link.
enum class On {
    none,   // nothing
    file,   // a file (or something there that can't be looked at)
    folder, // a real folder
    link,   // a symbolic link, a junction or a mount point: a name for another place
};
[[nodiscard]] On what_is(const std::filesystem::path& p);

// Removes `p` and everything below it, never following a link: a link (or junction) is removed
// itself. "" when it is gone, else the first error's words.
[[nodiscard]] std::string remove_tree(const std::filesystem::path& p);

// A Replace moves the file it replaces to the work folder's replaced\N first, and notes its place in
// replaced\N.from (the path as Windows holds it, UTF-16), so that an unpack killed in its move can be
// put right by the next one (or by the parent). The note's path for the file moved aside to `aside`.
[[nodiscard]] std::filesystem::path record_of(const std::filesystem::path& aside);
// Puts each file a Replace moved aside in the work folder `work` back in its place when that is
// empty. Its place must be below the folder the work folder is in. "" when none is left aside, else
// why one stays: its place holds another file now, or it couldn't be moved.
[[nodiscard]] std::string put_back_asides(const std::filesystem::path& work);

} // namespace grab::unpack::common
