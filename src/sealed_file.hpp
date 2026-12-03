#pragma once

// The window's own lists kept in state_dir sealed for the current Windows user (DPAPI), as recent
// searches are: Quick access's pins (pins.hpp) and the save-to rules (saveto.hpp). A file is its
// kind's first line, then util::protect_for_user of {"version":N,"servers":{...}}, where what each
// server holds is the kind's own. Each change is made under the settings lock to the file as it is
// then and written in one step, so the window and `grab server remove` (and add) both change it.
// Content that can't be read is moved aside ("<name>.bad-<date>-<time>") so that no change
// replaces it, a file that can't be read at all is left alone, and a newer version is never
// written.

#include "json.hpp"

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace grab::sealed_file {

// One kind of file: its first line and seal, the version it writes, and its words.
struct Kind {
    std::string_view header;     // the first line, its "\n" included: "grab-pins-sealed 1\n"
    std::string_view purpose;    // util::protect_for_user's, which another kind's can't unseal
    std::string_view what;       // what it holds: "it isn't a file of <what>"
    int version = 1;             // written; one read above it is a newer grab's
    std::string_view newer_text; // why a change to a newer grab's file is refused
    std::string_view cant_save;  // what a change says before why it couldn't be saved
};

struct Loaded {
    // The document's "servers" as it is (null: no file, or none in it); the kind reads each
    // server's entries from it, leaving out what it can't take.
    json::Value servers;
    // Saved by a newer grab: shown as far as it can be read, and never written over.
    bool newer = false;
    // A file that couldn't be read: why, and where it was moved aside. `servers` is then null.
    // `aside` is empty when the file was left where it is: it couldn't be read at all (an I/O
    // error, such as another program holding it), or it couldn't be moved.
    std::string damaged = {};
    std::filesystem::path aside = {};
};
// The file as it is now; none when there is none. A file whose content can't be read (damaged,
// another Windows user's or another kind's, DPAPI failing for now) is moved aside under the
// settings lock (if it still can't be read then), so the next change doesn't replace it; one that
// can't be read at all stays where it is.
[[nodiscard]] Loaded load(const std::filesystem::path& file, const Kind& kind);
// The file as load reads it, nothing moved or locked: a reader that never writes it (the grab
// command reading the save-to rules, SAVETO.md 3.4). `aside` is always empty.
[[nodiscard]] Loaded peek(const std::filesystem::path& file, const Kind& kind);

// A change: given the file's "servers" (null: none), the servers to write in their place (an
// object; with no member the file goes), nullopt when it changed nothing, or why it is refused.
using Edit = std::function<std::expected<std::optional<json::Value>, std::string>(const json::Value& servers)>;

struct Updated {
    bool changed = false; // written (or the file removed)
    // Why not, in the window's words ("" when it changed nothing or was saved): the edit's
    // refusal, the kind's newer_text, or its cant_save and why.
    std::string error = {};
    // The file couldn't be read at all, or locked, or its damaged content couldn't be moved aside:
    // the change was refused and the file left alone, and `edit` never ran.
    bool unread = false;
    // A file whose content couldn't be read, moved aside before the change (as load says it): the
    // change then started from none.
    std::string damaged = {};
    std::filesystem::path aside = {};
};
// `edit` applied under the settings lock to the file as it is then, which is written in one step
// (util::write_file_atomic), or removed once no server is left. A file whose content can't be read
// is moved aside first and the change starts from none; one that can't be read at all (or moved
// aside) refuses the change, so a good file held by another program is never replaced; a newer
// one is never written: a change to it is refused with the kind's newer_text.
[[nodiscard]] Updated update(const std::filesystem::path& file, const Kind& kind, const Edit& edit);

} // namespace grab::sealed_file
