#pragma once

// What grab-gui's page is shown of the download queue (DOWNLOADS-UI.md 6), without the window:
// every file of a folder download is a row, sent once in full ("files", in chunks) and then only
// the rows that changed ("fileDelta"), found by comparing each file with what was last sent (its
// shadow) in the same pass that counts the folder's totals. The queue's items go the same way:
// whole ("queue") when they come, go or move, else only those whose text changed ("queueDelta").
// app.cpp holds the lock, posts the messages and answers the page's actions by index.

#include "fetch.hpp"
#include "folder.hpp"
#include "folder_job.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "open_file.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace grab::queue_view {

// A listed folder's file names: immutable, so the page's rows, queue.json and the actions read
// them without the queue's lock. A new copy (a new generation, "gen") is made when the folder is
// listed or restored, and when its files' local names change (Keep both); only then.
struct Names {
    std::vector<std::string> path;   // folder::File::path, by the file's index
    std::vector<std::uint64_t> size; // as listed; a done file's bytes are its size as fetched
    std::unordered_map<std::size_t, std::filesystem::path> local; // File::local, where grab gave one
    // The local path the page shows ('\'-separated), where it isn't the server's path: a name
    // Windows can't take (local::relative, by `mapping`), or the one grab gave it.
    std::unordered_map<std::size_t, std::string> shown;
    local::Mapping mapping; // the download's (folder::Job::mapping); an upload's: the look-alikes
};
[[nodiscard]] Names names_of(const std::vector<folder::File>& files, const local::Mapping& mapping = {});
// Where the folder's files land, as folder::reserved_names says it from the tree.
[[nodiscard]] fetch::Reserved reserved_names(const std::filesystem::path& dir, const Names& names);
// Where file `i` lands (folder::target_of).
[[nodiscard]] std::filesystem::path target_of(const std::filesystem::path& dir, const Names& names, std::size_t i);
// File `i` to open from the page (open_file.hpp), under the caller's lock: where it landed and its
// bytes, once it is done; nullopt while it isn't, or for an index outside the folder. `names` is
// the files' current generation (Item::names).
[[nodiscard]] std::optional<open_file::Finished> finished_file(const std::filesystem::path& dir, const Names& names,
                                                               const std::vector<folder::File>& files, std::size_t i);

// The page's status code for a running big file that waits for a connection while the folder's
// small files claim them (folder::Tree::small_claim): "Waiting" (DOWNLOADS-UI.md, chunk G),
// after folder::State's codes. It counts as queued, as any big file that doesn't read.
inline constexpr int held_code = 6;

// A file as the page last got it. Small: a 177,000-file folder's shadow is compared at every flush.
struct Shadow {
    std::uint64_t bytes = 0;
    float speed = 0;         // as the page writes it (speed::shown)
    std::uint32_t error = 0; // a hash of a failed file's error; 0 without one
    folder::State status = folder::State::queued;
    std::uint8_t weight = 2; // its priority in the folder (File::weight): high 4, normal 2, low 1
    bool verified = false;
    bool held = false; // queued, as it waits for the folder's small files: sent as held_code
};

// A file that changed since its shadow, for "fileDelta".
struct Row {
    std::size_t index = 0;
    Shadow now;
    std::optional<double> eta;
    std::string error; // a failed file's
};

// One pass over a folder's files: its totals and the files in each state (the folder's row), and
// with `shadow` (one per file) the files changed since it, which it then holds. `small_hold`: the
// folder's small files claim connections now (Tree::small_claim), whether they hold them yet or
// not, so a running big file that waits for one waits for them (Shadow::held). The totals' speed and time left are unused: the
// window measures a download's own (speed.hpp).
struct Pass {
    folder::Totals totals;
    std::array<std::size_t, 6> counts{}; // by folder::State
    std::size_t held = 0;          // big files waiting for the small files (counted as queued)
    std::size_t left_files = 0;    // files still to come in this run: queued or running
    std::uint64_t left_bytes = 0;  // and their bytes not here yet
    std::vector<Row> changed;
};
[[nodiscard]] Pass pass(const std::vector<folder::File>& files, std::vector<Shadow>* shadow, bool small_hold = false);

// What the page is sent first: every file as it is now, with the errors of failed ones. Its speed
// is 0, so a running file's comes with the first "fileDelta".
struct Snapshot {
    std::vector<Shadow> rows;
    std::unordered_map<std::size_t, std::string> errors;
};
[[nodiscard]] Snapshot snapshot(const std::vector<folder::File>& files, bool small_hold = false);

// A folder's rows from `from` (at most `count`) of all its files, as one "files" message:
// {type, id, gen, from, total, rows: [[path, size, status, bytes, priority, local, error, verified,
// named], ...]}. Status (folder::State, or held_code) and priority (the weight) are numbers; the
// last four only where set: local (Names::shown) and error a string or null, verified and named
// (grab gave it that name: Keep both, or a name another file has on Windows) 1 or 0.
[[nodiscard]] std::string files_message(int id, int gen, std::size_t from, std::size_t count, const Names& names,
                                        const Snapshot& snap);
// The rows that changed: {type: "fileDelta", id, gen, rows: [[index, status, bytes, speed, eta,
// priority, error, verified], ...]}; eta a number or null, error and verified only where set.
[[nodiscard]] std::string file_delta_message(int id, int gen, const std::vector<Row>& rows);

// The page's ranges of file indices, [[from, to], ...] with `to` included, as indices below
// `total`, sorted and each once. Anything else in them is left out.
[[nodiscard]] std::vector<std::size_t> indices_of(const json::Value* ranges, std::size_t total);

// The items whose text differs from what `sent` holds for their id, by their place in `items`;
// `sent` then holds `items` (ids gone are dropped).
[[nodiscard]] std::vector<std::size_t> changed_items(std::map<int, std::string>& sent,
                                                     const std::vector<std::pair<int, std::string>>& items);

} // namespace grab::queue_view
