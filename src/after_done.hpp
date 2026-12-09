#pragma once

// "When done" per download (AFTER-DOWNLOAD.md section 9, chunk 7a): a download can open its result,
// show it in Explorer and move it to a folder once it has ended. Pure: the window
// (src/gui/app_after.cpp) says how a row ended, and acts on the answers; the move itself is
// src/move_to.cpp's.
//
// - The order when a row ends done: Verify, then Move, then Open and Show on where the result ended up.
// - The result is what Move, Open and Show work on: the download itself (the file, or the folder of a
//   folder download).
// - A row that ends failed or cancelled runs none of them. A folder that fails because of some of its
//   files, with none waiting to be tried again by itself and at least one in, opens and shows what it
//   has, but doesn't move until it is whole (Retry, then its next end).
// - Another download still going into the result keeps it from moving.

#include "json.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace grab::after_done {

// A row's own choices (queue.json "open", "show", "moveTo").
struct Choices {
    bool open = false;
    bool show = false;
    std::filesystem::path move_to; // empty: not moved
    [[nodiscard]] bool any() const { return open || show || !move_to.empty(); }
    bool operator==(const Choices&) const = default;
};

// The one change the page's "setAfter" message makes to the rows it names: Open or Show on or off, or
// Move to a folder (or none).
enum class What { open, show, move_to };
[[nodiscard]] std::optional<What> parse_what(std::string_view text); // "open", "show", "moveTo"
[[nodiscard]] std::string_view what_name(What what);

// A row's status in the queue, as the window's (App::Status) in its order.
enum class Status { queued, running, paused, done, failed, cancelled, skipped };
// Whether a download's status leaves it unfinished: queued, running, paused or failed.
[[nodiscard]] bool unfinished(Status status);
// Whether a row in the queue takes a change: an unfinished download; never an upload, nor a row that
// is done, cancelled or skipped (a finished row has Open and Show in its menu already).
[[nodiscard]] bool takes(bool upload, Status status);

// How the row's download ended, for its when-done.
enum class End {
    done,          // done
    folder_failed, // a folder that failed because of some of its files: what it has opens and shows
    other,         // a file that failed, a cancel, a pause: nothing runs
};
// End of a download that ended with `status`: a folder that failed is folder_failed only when no try
// waits for it (`retrying`: auto retry tries it again by itself, and that end isn't its end) and some
// of its files are in (`files_done`); else nothing runs.
[[nodiscard]] End end_of(Status status, bool folder, bool retrying, std::size_t files_done);
// Whether a when-done back from a restart waits for the user's Resume (nothing of it runs by itself),
// unless an update's restart let it go on (`resume`).
[[nodiscard]] bool held_after_restart(bool back, bool resume);
// `p` at or below `from` (as Windows compares names: case, a separator at the end), rebased below `to`
// after a Move of `from` to `to`; nullopt when it isn't there ("D:\tv2" isn't below "D:\tv").
[[nodiscard]] std::optional<std::filesystem::path> rebase(const std::filesystem::path& p, const std::filesystem::path& from,
                                                          const std::filesystem::path& to);

// The row as its when-done sees it once it ended.
struct Row {
    bool folder = false;
    End end = End::other;
    // The download itself: the file grab left (Item::finished), or the folder's own folder.
    std::filesystem::path download;
    // A file row that ended done by Skip: the file at its name is the user's own, nothing of grab's.
    bool kept_own = false;
    // A folder downloaded into a Save-to rule's own folder (dir_is_dest), which other downloads share.
    bool rule_folder = false;
    // Another download that isn't over still writes into the download (a file row saved into a folder
    // row's folder, rows nested by Save-to rules): it doesn't move.
    bool others_inside = false;
};

// What runs, on what.
struct Plan {
    std::filesystem::path result; // what Move and Open work on; empty: nothing of grab's (Skip kept yours)
    bool folder = false;          // the result is a folder: Open is Explorer on it
    bool move = false;
    std::string not_moved; // Move was chosen and doesn't run: why ("Not moved: another download still goes into it.")
    bool open = false;
    std::string not_opened; // Open was chosen and doesn't run: why
    bool show = false;
    std::filesystem::path shown; // what Show selects in Explorer
};
// `runs_program`: whether opening a file runs it (open_file::runs_program): such a result is never
// opened by itself.
[[nodiscard]] Plan plan(const Row& row, const Choices& choices,
                        const std::function<bool(const std::filesystem::path&)>& runs_program);

inline constexpr std::string_view program_words = "Not opened: it's a program. Open it from the row.";

// Where a row's when-done stands once its download ended.
enum class Stage {
    none,      // nothing to run (no choice, or the row hasn't ended)
    ended,     // ended: planned by the window's next pass (at once, or as grab starts again)
    turn,      // its Move waits for its turn (one move at a time)
    moving,    // its Move runs
    paused,    // its Move paused: by Pause, by grab closing ("Move paused"), or with the question
    moved,     // moved; Open and Show ran on the new place
    not_moved, // Move didn't run or failed ("Not moved: ..."); Open and Show ran where it is
    done,      // ran without a Move
    cancelled, // Cancel: nothing more runs
};
// Waiting or running: the row stays in queue.json and Clear finished leaves it.
[[nodiscard]] bool pending(Stage stage);
// Keeps the queue busy for its end and the tray (3.12): a Move waiting for its turn or moving.
[[nodiscard]] bool busy(Stage stage);
// The row's `after.state` for the page: "ended" (about to be planned), "turn", "moving", "paused",
// "moved", "notMoved", "done", "cancelled"; "" for none.
[[nodiscard]] std::string_view state_name(Stage stage);

// The row's when-done as the page shows it.
struct View {
    Choices choices;
    Stage stage = Stage::none;
    std::uint64_t done = 0; // moving (or paused midway): bytes copied
    std::uint64_t total = 0;
    std::filesystem::path to; // moved: where the result is now
    std::string error;        // not moved: why; paused: the question's words
    std::string note;         // what Open and Show said ("Not opened: it's a program. ...")
    bool restart = false;     // paused by grab closing: "Move paused · Resume to move"
};
// The row's "after": {open, show, moveTo (null: none), state?, done?, total?, to?, error?,
// note?, restart?}: state once the row ended (state_name), done and total while moving or paused
// midway, to once moved, error when not moved (or the question's words), note what Open and Show
// said, restart when grab's closing paused the move.
[[nodiscard]] json::Value row_json(const View& v);

// The question when the result's name is taken in the target (the download's own words).
[[nodiscard]] std::string clash_words(std::string_view name, std::string_view folder);

// A notification: its title, its text, and whether it tells of something that went well.
struct Notice {
    std::string title;
    std::string text;
    bool ok = false;
};
// The "Downloaded" notification of download `name` once the row's when-done ran, with the move's
// outcome: "Downloaded and moved", the text saying "Moved to E:\Series" (the title has room for few
// characters); "Downloaded; not moved" and why. Stage::paused: the Move stopped with its question,
// "Downloaded; not moved yet" and the question's words (`why`). Else plain "Downloaded".
[[nodiscard]] Notice notice(std::string_view name, Stage stage, const std::filesystem::path& to, std::string_view why);

} // namespace grab::after_done
