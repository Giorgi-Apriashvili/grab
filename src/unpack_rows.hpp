#pragma once

// Unpacking per download in the window (AFTER-DOWNLOAD.md 3.3, 3.7, 3.8, 3.9, 3.21; chunk 2):
// which archive sets a download brings, whether a set is ready to unpack, what a damaged part
// means, and what the rows show of it (the queue's "unpack" data, the notification). Pure: the
// window (src/gui/app_unpack.cpp) gathers what its rows and the disk hold, and acts on the answers.

#include "existing.hpp"
#include "folder.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "unpack_set.hpp"
#include "unpack_write.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::unpack_rows {

// How the download that brings a file stands (3.3's table).
enum class Row {
    none,      // no download in the list brings it
    queued,    // queued or running
    retrying,  // failed, and auto-retry tries it again by itself
    paused,    // paused, or waiting for the user's answer
    failed,    // failed, with no retry to come
    cancelled, // cancelled
    skipped,   // a folder's file the user skipped
    done,      // its download ended done
};

// One file of a folder as the sets are looked for in it: a file on disk, a file a download brings
// there, or both.
struct Entry {
    std::string path;      // UTF-8, relative to the folder looked in, '/' between folders, as on disk
    bool on_disk = false;  // the file is there now
    Row row = Row::none;   // the download that brings it
    bool fetched = false;  // that download fetched it now (not "already there")
    // That download ended with the server's file at this name: not a Skip that kept the user's own
    // file, nor a Keep-both copy under another name (3.3).
    bool servers = false;
    bool verified = false; // Verify proved it the same as the server's file (3.7)
    bool declined = false; // its download's "Don't unpack" (Item::unpack_wanted off)
    std::vector<std::string> sfv_names; // an .sfv's names (sfv::load), when it is one that could be read
    int ref = 0;                        // the caller's own: a folder's file index, a row's id
};

inline constexpr std::size_t no_entry = static_cast<std::size_t>(-1);

// Whether `path` names an .sfv file (any case).
[[nodiscard]] bool is_sfv(std::string_view path);

// A folder download's file as its sets see it (3.3's table): `file` its state in the folder's tree,
// `folder` how the folder row itself stands (queued, retrying, paused, failed, cancelled, done), and
// `connection` whether the file failed by its connection (auto-retry tries only those again). A
// paused or cancelled folder's files wait or are cancelled as it is; a cancelled folder's failed
// files too (its Retry brings them back).
[[nodiscard]] Row folder_file_row(folder::State file, Row folder, bool connection);

// Two file rows in the list bringing one file (a download cancelled and then added again, or one
// done and added again): whether the later one in the list stands for the file instead of the
// earlier. The row the sets are looked for from (`earlier_asked`, `later_asked`) wins; else the later
// one, unless it is cancelled.
[[nodiscard]] bool later_row_wins(bool earlier_asked, bool later_asked, bool later_cancelled);

// A set among the entries (unpack_set::find), with each of its parts' entry and its .sfv files'.
struct Found {
    unpack_set::Set set;
    std::vector<std::size_t> parts; // by set.parts' place: the part's entry, no_entry for one no entry has
    std::vector<std::size_t> sfv;   // the set's .sfv files' entries
};
// The sets among `entries` (a folder's tree, or one folder's files on disk and the files rows bring
// there), as unpack_set::find gives them. Names are compared as Windows compares them.
[[nodiscard]] std::vector<Found> sets_among(std::span<const Entry> entries);
// The set among `found` that `name` (a path as Entry::path gives it) is a part of; nullopt: none.
[[nodiscard]] std::optional<std::size_t> set_of(std::span<const Found> found, std::string_view name);

// What a set's parts and their downloads say about it.
enum class Ready {
    waiting,  // a part's download hasn't ended done yet: the set waits for it
    ready,    // every part is in, from downloads that ended done: it unpacks
    dropped,  // a part's download was cancelled: "Done · not unpacked"
    missing,  // a part isn't there and no download brings it: the unpack fails
    cannot,   // a naming grab doesn't unpack (split zip)
    declined, // a download of the set said "Don't unpack"
    not_own,  // every part is in, but not every part is grab's, or none was fetched now: left alone
};
struct Decision {
    Ready ready = Ready::waiting;
    std::size_t more = 0;   // parts still to come
    std::size_t sfv = 0;    // .sfv files a download still brings to the set's folder: not parts, but the set waits for them
    std::size_t paused = 0; // of the parts and .sfv files to come, paused or waiting for an answer
    std::vector<std::string> failed; // parts whose download failed with no retry to come
    // Every part still to come (and an .sfv a download still brings), in the set's order: the row's
    // tooltip names them (3.8).
    std::vector<std::string> coming;
    // A part's download is queued, running or waits to be tried again by itself: the queue is busy
    // with the set (3.12).
    bool busy = false;
    std::string why; // dropped, missing, cannot, declined, not_own: in plain words
};
// A download of the set isn't set to unpack (Don't unpack, or the switch was off when it was added),
// and the menu's Unpack didn't ask: the set is left alone, whatever else is true of it.
inline constexpr std::string_view declined_words = "Not unpacked: one of its downloads isn't set to unpack. Unpack does it on request.";
// `asked`: the row menu's Unpack (Unpack again, Retry unpack), which unpacks a set that isn't grab's
// own too, and one a download said "Don't unpack" for. `lone`: file rows' sets, whose missing part can
// be downloaded as a row of its own ("show.r21 isn't here. Download it, then choose Retry unpack."). An
// .sfv in the set's folder that a download still brings (queued, retrying or paused) holds the set
// (Decision::sfv, not a part): its names may tell of more parts.
[[nodiscard]] Decision decide(const Found& found, std::span<const Entry> entries, bool asked, bool lone);

// The child's request for a set (unpack_child.hpp): its parts and .sfv files under `root` (the
// folder the entries' paths are relative to), a part or .sfv `own` when its download ended done
// with the server's file (only such files are ever removed), into the parts' own folder.
[[nodiscard]] unpack::Request request_for(const Found& found, std::span<const Entry> entries,
                                          const std::filesystem::path& root, unpack::Placement placement,
                                          const local::Mapping& mapping, existing::Choice existing, unpack::Fate fate);

// What a part the .sfv found damaged means (3.7).
enum class Damage {
    refetch, // grab fetched it and Verify didn't prove it the server's: deleted, and Retry fetches it again
    server,  // Verify proved it the same as the server's: the release is damaged on the server, it stays
    kept,    // grab didn't fetch it (it was there already): it stays
};
// Only a part whose download ended done with the server's file at its name, fetched by grab, is
// ever deleted.
[[nodiscard]] Damage damage_of(const Entry& part);
//   refetch: "show.r03 is damaged: it doesn't match the release's .sfv. Retry downloads it again, then unpacks."
//   server:  "show.r03 doesn't match the release's .sfv, and it is the same as the server's file: the
//             release is damaged on the server."
//   kept:    "show.r03 doesn't match the release's .sfv. grab didn't download it, so it is kept."
[[nodiscard]] std::string damage_text(std::string_view name, Damage damage);

// A set's state on its rows (3.8).
enum class State {
    parts,     // waiting for parts: a download of the set hasn't ended done
    turn,      // ready, waiting for its turn (one unpack at a time)
    running,   // the child runs: checking the .sfv, unpacking, moving into place
    paused,    // paused by the user, by grab's closing, or with the clash question
    done,      // unpacked (Unpacked::good says whether the archives could go)
    failed,    // the unpack failed, or a part is missing
    cannot,    // can't be unpacked: a password, a split zip, memory, no grab.exe
    cancelled, // "Done · not unpacked": the unpack cancelled, or a part's download
    skipped,   // left alone: not grab's own (Unpack does it on request); only a note on the row
};
// queue.json's "unpackSets" state (3.9): "waiting" (for parts or its turn; running is saved so),
// "paused", "failed", "cannot", "done", "cancelled"; a skipped set isn't saved ("").
[[nodiscard]] std::string_view saved_name(State state);
[[nodiscard]] std::optional<State> parse_saved(std::string_view text);
// Whether a set in `state` keeps its row in queue.json although the download is done (3.9), and
// stops Clear finished from removing it (3.8): waiting for parts, its turn, unpacking, or paused.
[[nodiscard]] bool unfinished(State state);
// Whether a set in `state` keeps the queue busy (3.12): waiting for its turn or unpacking.
[[nodiscard]] bool busy(State state);

// Whether a download's end decides a set in `state` again (3.3, 3.7): one waiting for parts, one
// dropped by a part's cancel (`dropped`), and any not waiting for its turn or unpacking when the
// download is a new one of the set (`new_row`: not yet one of its rows), as a part brought again
// after the set failed, ended or was left alone. A folder that runs again is one of its set's rows
// already: it never unpacks a set a second time.
[[nodiscard]] bool decided_again(State state, bool dropped, bool new_row);
// Whether the menu's Unpack (Unpack again, Retry unpack) runs a set in `state` again: not one waiting
// for its turn or unpacking, and not a done one while another set of the row isn't done
// (`row_open`): Retry unpack tries the failed ones, the good ones aren't unpacked again (3.8).
[[nodiscard]] bool unpacks_again(State state, bool row_open);

// A set that was ready to unpack when grab closed, as grab starts again (3.9): it waits for its
// parts while its row isn't done (that row's end decides it, after Verify); else it waits for its
// turn after an update's restart (`resume`), and is "Unpack paused · Resume to unpack" otherwise.
// Nothing unpacks by itself after a restart.
struct Back {
    State state = State::parts;
    bool restart = false; // paused by grab's closing
};
[[nodiscard]] Back back_after_restart(bool row_done, bool resume);

// A set as its rows show it.
struct SetView {
    State state = State::parts;
    std::string name; // the set's base name ("show.s01e01.720p-grp")
    // While running: the stage and how far (bytes; files for Stage::move).
    unpack::Stage stage = unpack::Stage::unpack;
    std::uint64_t done = 0;
    std::uint64_t total = 0;
    std::size_t of = 0;     // its parts
    std::size_t more = 0;   // waiting: parts still to come
    std::size_t sfv = 0;    // waiting: .sfv files to come (Decision::sfv)
    std::size_t paused = 0; // of them, paused or waiting for an answer
    std::vector<std::string> failed; // waiting: parts whose download failed
    std::vector<std::string> coming; // waiting: every part still to come (Decision::coming)
    std::string error;      // failed, cannot; paused: the clash question's words
    std::string note;       // done: what the unpack said; cancelled, skipped: why
    bool dropped = false;   // cancelled because a part's download was: the menu's Unpack can't bring it back, that download's Retry can
    bool restart = false;   // paused by grab's closing: "Resume to unpack"
    bool asking = false;    // paused with the clash question (its files are the row's `ask`)
    std::string into;       // running, done: where its files go (UTF-8)
    std::string after;      // turn: the set ahead of it in the queue
    std::string archives;   // done: "kept" (still there: Unpack again can run) or "gone"
};
// The queue row's "unpack" (3.21): {state, set, stage, done, total, error, note, restart, dropped, into,
// after, archives, moreFailed, left, parts: {have, of, paused, failed, coming, sfv}, sets: {done, of,
// failed, cannot, cancelled, paused}}, `sets` only for a row with more than one (cancelled and paused
// only when some are); done and total also for a paused set, as it was left. `coming`: the first
// coming_shown names of the parts and .sfv files still to come, for the tooltip (the rest are of - have
// - their count, plus `sfv`: how many .sfv files a download still brings, only when some are).
// `dropped`: the shown cancelled set was dropped by a part's cancelled download (its note names it).
// `left`: how many sets were left alone (not grab's own, already there, Don't unpack) beside the
// state shown, only when some were and the state isn't "none"; the menu's Unpack does them.
// `state` is the row's as 3.8 shows it: "parts" (Waiting for 3 more parts), "turn" (Waiting to
// unpack), "checking" (the .sfv), "unpacking", "paused", "done", "failed", "cannot", "cancelled", or
// "none" when its only sets were left alone (the note says why). Null without sets. Several sets: the
// one being worked on, else waiting for its turn, paused, waiting for parts, failed; then done (and
// "cannot" only when none could be unpacked, "cancelled" only when all were).
inline constexpr std::size_t coming_shown = 10;
[[nodiscard]] json::Value row_json(std::span<const SetView> sets);
// The set whose clash question the row shows and an answer goes to (3.7: that set's clashes only):
// the first paused one asking; nullopt: none asks.
[[nodiscard]] std::optional<std::size_t> asking_set(std::span<const SetView> sets);

// The notification once a download's unpack ended (3.8): every set unpacked, "Downloaded and
// unpacked" and the download's name; else "Downloaded; not unpacked" with the first set's why.
struct Notice {
    std::string title;
    std::string text;
    bool ok = false;
};
[[nodiscard]] Notice notice(std::string_view name, std::span<const SetView> sets);

} // namespace grab::unpack_rows
