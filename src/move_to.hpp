#pragma once

// "Move to" when a download is done (AFTER-DOWNLOAD.md 9.3, chunk 7a): the result moves to the folder
// the row's when-done names, once its download is over.
// - On one volume it is a rename. To another, a copy with progress into a temp name in the target,
//   each file's size checked, then renamed into place, and only then the original removed. The free
//   space is checked before a copy.
// - A file or folder of that name already in the target asks the download's own question (Replace /
//   Keep both as "name (2)" / Skip); the answer is for that move only. Replace puts a file over the
//   file there, and a folder's files into the folder there (each file of the same name replaced,
//   nothing else in it touched); a file never replaces a folder, nor the other way round.
// - A target that isn't there, a drive that is full, a result gone: "Not moved: ...", and everything
//   stays where it was.
// - A stop during a copy (Pause, Cancel, grab closing) removes the temp copy; the original is as it was.
// look() asks the disk; plan() is pure; run() moves.

#include "existing.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace grab::move_to {

// What a path holds, as the move sees it (without following a link).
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

// What the disk says about moving `from` into `folder`. Where the two are is decided by what Windows
// opens, not by the paths' text: a mapped drive and its share, a subst drive, a junction and an 8.3 name
// are each the same place as the long path they stand for.
struct Look {
    On from = On::none;        // the result
    bool folder_there = false; // the target folder is there (a link to a folder is the user's choice and is followed)
    bool here = false;         // `from` is in `folder` already
    bool inside = false;       // `folder` is `from` itself or inside it
    bool alias = false;        // folder\<from's name> is `from` itself under another name (a hard link)
    bool same_volume = true;   // a rename can move it (unknown counts as one: run() copies if Windows says no)
    On at_name = On::none;     // what is at folder\<from's name> now
    std::uint64_t bytes = 0;   // a file's size, or a folder's files summed
    bool links = false;        // a folder holding a link or a junction, which a copy refuses
    std::size_t deepest = 0;   // a folder's longest path below it, its separator included (0 for a file)
    bool long_paths = true;    // Windows' long paths are on here (util::long_paths)
    std::optional<std::uint64_t> free; // free bytes on the target's drive (space::free_bytes); unknown: not short
    std::string drive;                 // the target's drive as space::drive_of names it
};
// Debug builds: GRAB_TEST_MOVE_COPY (any value but "" and "0") makes every move a copy, as to another
// volume, so a subst drive over a folder on this one tries the copy.
[[nodiscard]] Look look(const std::filesystem::path& from, const std::filesystem::path& folder);

// Room kept free on the target's drive beyond a copy's bytes.
inline constexpr std::uint64_t reserve = std::uint64_t{64} << 20;

enum class Step {
    move,   // move it (Plan::way, to Plan::to)
    ask,    // its name is taken in the target and nothing was answered: the question
    skip,   // its name is taken, and the answer was Skip: not moved
    refuse, // not moved: Plan::why
    here,   // it is in that folder already: nothing to do
};
enum class Way { rename, copy };
struct Plan {
    Step step = Step::refuse;
    Way way = Way::rename;
    std::filesystem::path to;   // where it ends: folder\<name>, or its Keep-both name
    std::filesystem::path temp; // a copy's temp name in the folder (also a rename's, should Windows refuse it)
    bool replace = false;       // Replace: the file at `to` is replaced, or the folder there merged into
    std::uint64_t bytes = 0;    // Look::bytes, for the free-space check a refused rename makes
    std::string why;            // skip, refuse: "Not moved: ..."
};
// `answer`: the question's answer (ask: none yet); `token`: the temp name's own part (new_token);
// `taken`: whether a path is taken, for the first free Keep-both name.
[[nodiscard]] Plan plan(const std::filesystem::path& from, const std::filesystem::path& folder, const Look& look,
                        existing::Choice answer, std::string_view token,
                        const std::function<bool(const std::filesystem::path&)>& taken);

// A fresh temp name's own part: 8 hex digits, so two moves never share a temp.
[[nodiscard]] std::string new_token();
// The temp of a move of `name` into `folder`: folder\<name>.<token>.grabmove.
[[nodiscard]] std::filesystem::path temp_of(const std::filesystem::path& folder, const std::filesystem::path& name,
                                            std::string_view token);
// Whether `temp` names a move's temp in `folder` (a direct child whose name ends ".grabmove"): the only
// path a leftover's clean-up (a copy killed with grab) ever removes.
[[nodiscard]] bool is_temp(const std::filesystem::path& temp, const std::filesystem::path& folder);

struct Progress {
    std::uint64_t done = 0;
    std::uint64_t total = 0;
};
enum class End {
    done,    // moved to Moved::to
    failed,  // not moved (Moved::why); the original is where it was, unless the words say otherwise
    stopped, // stopped during a copy: the temp copy removed, the original as it was
};
struct Moved {
    End end = End::failed;
    std::filesystem::path to;
    // failed: "Not moved: ...", or "Partly moved: ..."; done: a note when something stayed in the old place
    std::string why;
    // failed: some of a folder's files are in the target already (a merge that failed midway): the rest
    // stayed in the old place, and the same move again goes on with them.
    bool partly = false;
    std::filesystem::path left; // a temp copy it couldn't remove (also when stopped): try again later
};
// Carries out a Step::move plan. A stop is looked at before it starts and during a copy (a rename is one
// step). Only what was moved or copied leaves the old place: a file that came into it meanwhile stays
// there, and so does the folder holding it (Moved::why says so).
// Debug builds: GRAB_TEST_MOVE_HOLD=<percent>:<file> holds a copy once when it reaches that percent
// until the file exists or the move is stopped, for live checks of Pause and Cancel midway.
[[nodiscard]] Moved run(const std::filesystem::path& from, const Plan& plan, const std::function<void(Progress)>& progress,
                        const std::stop_token& stop);

} // namespace grab::move_to
