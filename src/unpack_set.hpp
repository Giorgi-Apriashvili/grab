#pragma once

// Finding the archive sets among a folder tree's files (AFTER-DOWNLOAD.md 3.3): which files are the
// parts of one archive, in which order, which parts are missing, and which .sfv files name them.
// Pure: names in, sets out; nothing is read from a disk.

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::unpack_set {

// How a set's parts are named.
enum class Naming {
    rar,             // x.rar, then x.r00 to x.r99, x.s00 to x.s99, ... to x.y99 (the scene's); x.rar alone
                     // is a set of one part
    rar_part,        // x.part1.rar, x.part2.rar, ...: one width for the set (part1, part01, part001), as
                     // UnRAR names the next part (part9.rar goes on to part10.rar)
    seven_zip_split, // x.7z.001, x.7z.002, ...: one 7z cut in pieces by bytes
    seven_zip,       // x.7z
    zip,             // x.zip
    split_zip,       // x.z01, x.z02, ..., x.zip, or x.zip.001, x.zip.002, ...: not unpacked (problem says so)
};
// "rar", "rar-part", "7z-split", "7z", "zip", "split-zip".
[[nodiscard]] std::string_view naming_name(Naming naming);

struct Part {
    std::string name;     // the file's name in the set's folder
    bool on_disk = false; // one of the files given; false: a gap in the numbers, or a part only an .sfv names
};

struct Set {
    std::string folder; // as the files give it, '/' between folders; "" for the tree's top
    Naming naming = Naming::rar;
    std::string base;             // the name its parts share: "show" for show.rar, show.part01.rar, show.7z.001
    std::vector<Part> parts;      // in order, the first part first
    std::vector<std::string> sfv; // the names of the folder's .sfv files that name any of its parts
    // Missing parts not in `parts`: a gap of more than 100 names only its first 100 (problem counts
    // them all), and a set without its first part names only that part and the parts there are.
    std::size_t more_missing = 0;
};

// One file of the tree.
struct Listed {
    std::string path;                   // UTF-8, relative to the tree, '/' (or '\') between folders
    std::vector<std::string> sfv_names; // for an .sfv: the names its lines give (sfv::parse); empty otherwise
};

// The sets among `files`, ordered by folder and then by their first part's name. Parts are grouped
// by folder and base name, ignoring case as Windows does. A file that isn't a part of a rar, zip or
// 7z (an .nfo, .mkv, .sfv, .cbr, .exe) belongs to none, and so does a name that isn't UTF-8.
// An .sfv's names are only compared with the names of its own folder's parts: one with a '/', a
// '\' or a ':' in it is never anyone's part.
[[nodiscard]] std::vector<Set> find(std::span<const Listed> files);

// Why `set` can't be read, "" when it can (every part on disk, in a naming grab unpacks):
//   "split zip archives aren't supported"
//   "the set's first part is missing: show.part01.rar"
//   "show.part05.rar is missing", "show.part05.rar and show.part07.rar are missing",
//   "show.part05.rar and 3 more parts are missing"
// A set with a problem is never to be read: a set given from its second part can read clean from
// there, its first files lost (AFTER-DOWNLOAD.md 3.24).
[[nodiscard]] std::string problem(const Set& set);

// A part's path in the tree: the set's folder, '/', and the part's name.
[[nodiscard]] std::string path_of(const Set& set, const Part& part);

} // namespace grab::unpack_set
