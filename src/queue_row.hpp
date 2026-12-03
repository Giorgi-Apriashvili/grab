#pragma once

// A row of the window's Downloads table as its actions see it (UPLOADS.md 5.10, the audit):
// downloads and uploads share the table, the queue and its actions, but an upload's local side is
// the file or folder it was sent from, never something grab wrote. So nothing that opens, shows,
// discards or replaces a download's local file reaches an upload, and an upload's server side is
// what its own actions act on. App (src/gui) asks here before each action.

#include "local_name.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::queue_row {

enum class Direction { down, up };

struct Row {
    Direction direction = Direction::down;
    bool folder = false;
    std::string server;
    // On the server, grab's form: what a download fetches, where an upload goes.
    std::string path;
    std::filesystem::path dest;       // a download's folder: Save to's, a rule's (SAVETO.md 3.3) or Download to…'s
    // A download's own name instead of the server's: a file's Keep-both name, or a numbered one
    // when another row lands on the server's (place); a folder's numbered one.
    std::filesystem::path local_name;
    std::filesystem::path source;     // an upload's local file or folder
    // How a download names what it writes: the mapping it was added with (local::Mapping), so
    // its partial file is found by the name it started with whatever Settings says now.
    local::Mapping mapping;
    // A folder download whose directory is `dest` itself, not dest\<its name>: a save-to rule's
    // own folder, whose contents go into the rule's target (SAVETO.md 3.3). Never numbered.
    bool dir_is_dest = false;
};

// The local file or folder of a row: where a download lands (the server's name made safe for
// Windows by the row's mapping, or its Keep-both name; a dir_is_dest folder's `dest`), and what an
// upload sends.
[[nodiscard]] std::filesystem::path local_of(const Row& r);

// Two rows with the same key never run at once (they would share a partial file): a download's is
// where it lands, as Windows names it ("D:\x\" and "d:\X" are one folder); an upload's is
// "up|<server>|<path>", the file or folder it makes on the server.
[[nodiscard]] std::filesystem::path::string_type key(const Row& r);

// Whether two rows write in one place (SAVETO.md 3.7): the same key, or one download's file or
// folder inside the other's folder (whole names, as Windows compares them: "D:\tv2" isn't inside
// "d:\TV\"). With save-to rules a file and the folder that holds it can land in one place; a row
// that overlaps a running one waits for it, then finds what it wrote there. Uploads: the same key.
[[nodiscard]] bool overlaps(const Row& a, const Row& b);

// Whether the download row `r` writes the file `file` on this PC: a file row's own file, or a file
// inside a folder row's directory (as overlaps compares). Two such rows share the file's partial
// download, so cancelling or skipping in one leaves it for the other to go on from. Uploads: never.
[[nodiscard]] bool writes(const Row& r, const std::filesystem::path& file);

// Of `count` queued rows in the queue's order (`queued`(k) gives the k-th), the first that may
// start now: one `allowed` lets go (the window's: its server's connections) that overlaps none of
// the `running` rows. Its k; none when each waits.
[[nodiscard]] std::optional<std::size_t> next_free(std::size_t count, const std::function<bool(std::size_t)>& allowed,
                                                   const std::function<Row(std::size_t)>& queued,
                                                   std::span<const Row> running);

// A folder's file `i` on this PC (`rel` its path in the folder, `local_name` its Keep-both name if
// it has one): what Show in Explorer selects. Where a download's landed, the file an upload sends.
[[nodiscard]] std::filesystem::path local_file(const Row& r, std::string_view rel,
                                               const std::filesystem::path& local_name = {});

// Where a download added to the list goes (decision 4): what it takes before it is queued, so the
// question about files already there, the free-space count and the row itself see one name.
struct Placed {
    local::Mapping mapping;           // the names it starts with
    std::filesystem::path local_name; // numbered when another row lands on its name ("a_b (2).txt")
    bool twin = false;                // the same as a row in `live`: it joins that one
};
// `added`: a new download row as Settings names it now (`mapping` current, no local_name). `live`:
// the download rows still in the list (not done or cancelled) and the ones this selection added
// before it. A row for the same server file into the same place keeps the names it started with
// whatever Settings says now, so the new one takes them and joins it (its partial download goes
// on). Otherwise a name another row already takes (a:b and a?b both a_b with '_', or names that
// differ only in case) gets the next number, as pick_targets does: "name (2).ext", a folder
// "name (2)"; a dir_is_dest folder none (its directory is its rule's target: overlaps keeps it
// apart from the others there).
[[nodiscard]] Placed place(const Row& added, const std::vector<Row>& live);

// The row actions the window's host decides by direction (the page's menus, buttons, keys and
// double-click; pause, resume, retry, priority and moves are the same for both).
enum class Act {
    open,             // a finished file download in its app, or a file of a folder download
    open_folder,      // a finished folder download's folder in Explorer
    discard_local,    // a cancelled download's partial files deleted on this PC
    resolve_existing, // the answer to a download's question about files already on this PC
    discard_server,   // a cancelled upload's temps and partial uploads removed on the server
    // The answer to an upload's question about files already on its server (UPLOADS.md 5.5: they
    // turned up there after the upload's dialog): its choices, never a download's.
    resolve_server_existing,
};
// Whether `act` applies to a row of `direction`.
[[nodiscard]] bool allows(Direction direction, Act act);

// What undoes a row's unfinished work when it is cancelled, or a folder's file is skipped:
// discard_local (a download's partial files on this PC) or discard_server (an upload's temps and
// partial uploads on its server, never a file on this PC).
[[nodiscard]] Act undo_of(const Row& r);

} // namespace grab::queue_row
