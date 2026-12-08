#pragma once

// Unpacking one archive set (AFTER-DOWNLOAD.md 3.5, 3.6, 3.7): the write side of src/unpack. grab
// writes every file itself, by its own name rules, never through libarchive's or UnRAR's writing.
// For one set, in this order:
//   1. the set is found by its parts' names (unpack_set), and a work folder an earlier unpack of it
//      left behind is removed, once its marker proves it grab's (is_work_folder);
//   2. the .sfv check, when the set has one that hasn't passed already;
//   3. the headers pass: names (a name that leaves the folder refuses the whole archive), links,
//      case twins, where the files go (decision 2), files already there and clashes, links or
//      junctions on the way, long paths, free space and the bomb limits, all before anything is
//      written;
//   4. the data pass, into the work folder `<base>.grabunpack\` beside where the files go, each
//      file with its time from the archive;
//   5. only when every file is complete and checked: the move into place (renames on one drive,
//      Replace in this step only), then the work folder goes;
//   6. after a good unpack, the archives as the user chose: kept, to the Recycle Bin, or deleted.
// A failure, a cancel or a refusal before step 5 leaves nothing in the target, and the work folder
// is removed. A failure in step 5 takes every move back; what can't be taken back (another program
// opened a new file) stays, with the work folder, and the result says where your old file is. The
// unpacking child (unpack_child.hpp) runs this in grab.exe.

#include "existing.hpp"
#include "local_name.hpp"
#include "space.hpp"
#include "trash.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace grab::unpack {

// Where a set came from, for where its files go (decision 2, 3.5's table).
enum class Placement {
    folder,      // in a folder download's tree, at any depth: its files go beside it
    lone,        // a lone archive: beside it when it holds one file or one top folder, else into a
                 // folder named after the set
    rule_folder, // at the top of a Save-to rule's own folder downloaded whole, which is shared: as lone
};
// "folder", "lone", "rule-folder".
[[nodiscard]] std::string_view placement_name(Placement placement);
[[nodiscard]] std::optional<Placement> parse_placement(std::string_view text);

// What happens to the archives after a good unpack (decision 3: Settings → Transfers → After
// unpacking; gui.json's afterUnpack).
enum class Fate {
    keep,    // the default: nothing is removed
    recycle, // to the Recycle Bin; a file the bin can't take stays, never deleted for good instead
    remove,  // deleted for good
};
// "keep", "recycle", "delete".
[[nodiscard]] std::string_view fate_name(Fate fate);
[[nodiscard]] std::optional<Fate> parse_fate(std::string_view text);

// One archive file of the set: a part or an .sfv.
struct Source {
    std::filesystem::path path;
    // A download in the list brought it (fetched now, or found already there and the same as the
    // server's): only such files are ever removed, and a part that isn't keeps every archive.
    bool own = false;
};

struct Request {
    std::vector<Source> parts;    // in order, the first part first; all in one folder
    std::vector<Source> sfv;      // the set's .sfv files (unpack_set::Set::sfv), in the parts' folder
    bool sfv_passed = false;      // the parent checked them and every part matched: not read again
    std::filesystem::path target; // where the files go, or beside them their own folder; it must exist
    Placement placement = Placement::folder;
    local::Mapping mapping;                            // the download's name rules
    existing::Choice existing = existing::Choice::ask; // the answer to clashes; ask: list them and end
    Fate fate = Fate::keep;
};

// The limits a set is unpacked under (3.6). Tests pass smaller ones.
struct Limits {
    std::uint64_t ratio = 1000;                           // a set unpacking to more than its parts' size times this,
    std::uint64_t floor = std::uint64_t{1} << 30U;        // and to more than this, is a bomb
    std::size_t entries = 100'000;                        // at most this many entries
    std::uint64_t reserve = std::uint64_t{64} << 20U;     // free space left on the drive
    std::uint64_t space_every = std::uint64_t{16} << 20U; // an entry with no size looks at the free space this often
    std::chrono::milliseconds progress_every{250};        // Progress at most this often
};

// --- what an unpack tells as it goes (the child's lines) ---

enum class Stage {
    sfv,    // the .sfv check reads the parts
    unpack, // the data pass reads the set and writes the work folder
    move,   // the files move into place: done and total count files, not bytes
};
// "sfv", "unpack", "move".
[[nodiscard]] std::string_view stage_name(Stage stage);
[[nodiscard]] std::optional<Stage> parse_stage(std::string_view text);

// Bytes read of the stage's total (files for Stage::move), a few times a second at most, and the
// total itself last. While many small files are written after the read took every byte, the last
// one comes again at the same pace, so the parent always hears from a child at work.
struct Progress {
    Stage stage = Stage::unpack;
    std::uint64_t done = 0;
    std::uint64_t total = 0;
};

// The headers pass is done and nothing stops the unpack before writing: what it holds, and where it goes.
struct Headers {
    std::size_t entries = 0;
    std::size_t files = 0;
    std::size_t folders = 0;
    std::size_t links = 0;      // skipped
    std::size_t other = 0;      // devices, pipes, sockets: skipped
    std::uint64_t bytes = 0;    // the files' sizes, as the headers give them
    std::filesystem::path into; // the folder the files go into
    bool own_folder = false;    // into a folder named after the set (decision 2)
};

// The work folder is made: from here a stopped unpack leaves it behind, for the parent (or the next
// unpack of the set) to remove.
struct Work {
    std::filesystem::path path;
};

// A file of the archive whose place holds a different one (3.7).
struct Clash {
    std::string entry;                    // the archive's name for it
    std::filesystem::path path;           // where it would go
    std::uint64_t size = 0;               // the archive's
    std::optional<std::int64_t> modified; // the archive's, in seconds since 1970
    bool folder = false;                  // a folder is there
    std::uint64_t there_size = 0;         // the file there
    std::optional<std::int64_t> there_modified;
};

// The clashes, when the request had no answer to them: the first 100, and how many more.
struct Clashes {
    std::vector<Clash> files;
    std::size_t more = 0;
};

// A file moved into its place.
struct Placed {
    std::filesystem::path path;
    std::uint64_t size = 0;
};

// What became of an archive file after the unpack.
enum class Gone {
    recycled, // in the Recycle Bin
    deleted,  // deleted for good
    kept,     // stayed: `why` says why, when the user chose to remove the archives
};
// "recycled", "deleted", "kept".
[[nodiscard]] std::string_view gone_name(Gone gone);

struct Archive {
    std::filesystem::path path;
    Gone gone = Gone::kept;
    std::string why;
};

using Event = std::variant<Progress, Headers, Work, Clashes, Placed, Archive>;

// How an unpack ended.
enum class End {
    done,      // unpacked (Unpacked::good says whether the archives could go)
    failed,    // damaged, a part missing, refused (unsafe names, a bomb, no space, a link on the way),
               // or a file couldn't be written or moved: nothing was placed
    cannot,    // a password, a split zip, a packing method or memory the readers lack
    clash,     // files of the archive are already there, different, and the request had no answer
    cancelled, // Seams::cancel
};
// "done", "failed", "cannot", "clash", "cancelled".
[[nodiscard]] std::string_view end_name(End end);
[[nodiscard]] std::optional<End> parse_end(std::string_view text);

struct Unpacked {
    End end = End::failed;
    std::string message; // the whole story in plain words: "Unpacked show (21 parts): 1 file, 2.0 GiB, into E:\Series."
    bool good = false;   // a good unpack (3.5): read clean, every part read, nothing skipped, every file placed
    std::string entry;   // the archive's name of the entry a failure is about, when one is
    std::size_t files = 0;      // files placed
    std::uint64_t bytes = 0;    // their size
    std::filesystem::path into; // the folder they went into
    std::filesystem::path single; // the one file placed, when the set held one file (Open and Show)
    std::size_t already = 0;    // files already there, the same size and time: not written
    std::size_t skipped = 0;    // clashing files the answer skipped
    std::size_t links = 0;      // links in the archive: not written
    std::size_t other = 0;      // devices, pipes, sockets in the archive: not written
    std::size_t removed = 0;    // archive files gone (to the bin, or deleted)
    std::size_t kept = 0;       // archive files that stayed although the user chose to remove them
    std::vector<std::string> damaged; // parts the .sfv found different (3.7: deleted and fetched again)
    std::vector<std::string> missing; // parts that aren't there
};

// What run() asks of the world, so tests can stand in for it.
struct Seams {
    space::Disk disk; // free space (space::free_bytes and GRAB_TEST_FREE_BYTES' seam)
    // The Recycle Bin (trash::recycle): the real one is never called by grab_tests.
    std::function<std::vector<trash::Gone>(std::span<const std::filesystem::path>)> recycle;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(const Event&)> event; // on run's thread
    Limits limits;
    std::optional<bool> long_paths; // whether paths past 260 characters work; nullopt: util::long_paths()
};
// The real disk and Recycle Bin, the default limits, no cancel and no events.
[[nodiscard]] Seams real_seams();

// Unpacks the set `request` names (above). Never throws but std::bad_alloc, and a work folder it
// made is gone then too.
[[nodiscard]] Unpacked run(const Request& request, const Seams& seams);

// The work folder of the set whose base name is `base`, unpacking into `target` by `mapping`:
// TARGET\<base>.grabunpack (the name through local::name). It holds the archive's tree under
// `files\`, the files a Replace moves out of the way under `replaced\` (N, with N.from noting its
// place), and grab's marker.
[[nodiscard]] std::filesystem::path work_folder(const std::filesystem::path& target, std::string_view base,
                                                const local::Mapping& mapping);
// Whether `folder` is a work folder grab made (on this PC, for this Windows user): a real folder,
// not a link, whose marker file holds its own name protected for this user by DPAPI
// (util::protect_for_user). A folder of that name that came with a download, or that the user made,
// can't have one, and is never removed.
[[nodiscard]] bool is_work_folder(const std::filesystem::path& folder);
// Removes the work folder `folder` with everything in it when is_work_folder says it is one: a link
// inside is removed itself, never followed. A file a Replace moved aside goes back to its place
// first, and when its place holds another file now the folder stays. "" when it is gone (or wasn't
// there), else why not. For the parent after a cancelled or killed child (3.6), and for run's own
// leftovers.
[[nodiscard]] std::string remove_work_folder(const std::filesystem::path& folder);

} // namespace grab::unpack
