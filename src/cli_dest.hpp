#pragma once

// Where the grab command's downloads go (SAVETO.md 3.9, decision 4): DEST when it is given,
// whatever the save-to rules; without it, each pick under one of the server's rules goes to the
// rule's folder on this PC (saveto::plan, the window's own choice: the server's folders below the
// rule's are followed), and the picks under none to the folder asked for after the pick (Enter =
// the current folder). With no terminal to ask on, a server without rules is the error before the
// search it always was; with rules the run goes on when every pick has one, and a pick under none
// is an error after the search. The rules are the window's file, read and never written: one that
// can't be read is a note, and the run goes on without rules. Every folder a pick goes to is made
// when missing (never with -n) and refused when it is a file, as DEST always was; a rule's folder
// on a drive that isn't there stops the run before anything is fetched.

#include "local_name.hpp"
#include "saveto.hpp"

#include <expected>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab {

// Absolute, normalized DEST directory, created if missing (unless `create` is false, as for
// --dry-run, which must not touch the disk).
[[nodiscard]] std::expected<std::filesystem::path, std::string> prepare_destination(const std::filesystem::path& in,
                                                                                   bool create = true);

// Why a run stops at its destination, said on the console already: a usage error (exit 1: no DEST
// and no terminal to ask on, or the question left unanswered), or a folder that can't be used
// (exit 2).
enum class DestStop { usage, config };

// What a download run goes by, from its command line and grab.conf.
struct DestSetup {
    std::optional<std::filesystem::path> dest; // DEST as typed
    std::filesystem::path rules_file;          // the configuration's save-to rules (saveto::path_for)
    std::string server;                        // the grab.conf section searched: its rules
    bool interactive = false;                  // a terminal to ask on
    bool dry_run = false;                      // -n: nothing made on disk
};

// Where the run's downloads go, as known before the search.
struct DestStart {
    std::optional<std::filesystem::path> dest; // DEST, prepared: every pick goes there
    // Without DEST: the server's save-to rules as the file has them, its kept login folder with them.
    saveto::Server rules = {};
    bool by_rules = false; // without DEST, and the server has rules
};
// Before the search: DEST checked (made unless -n); without it, the rules read (a note on `err`
// when the file can't be read: then none), and with no terminal and no rule for the server the
// error it always was.
[[nodiscard]] std::expected<DestStart, DestStop> dest_start(const DestSetup& setup, std::ostream& err);

// Where one pick goes.
struct PickDest {
    std::filesystem::path folder; // what it lands in (absolute, normal); with dir_is_dest, its own directory
    bool dir_is_dest = false;     // a folder that is its rule's own folder: its contents into `folder`
    std::string rule = {};        // the folder of the save-to rule that chose it; "" DEST or the answer
    bool no_rule = false;         // the run went by rules and none covers it: the folder asked for
    bool operator==(const PickDest&) const = default;
};

// The picks.
struct Picked {
    std::span<const std::string> paths; // in grab's form, as the search had them
    bool folders = false;               // -f
    local::Mapping mapping = {};        // the names they take on this PC ([grab] name_replace)
    std::filesystem::path cwd = {};     // Enter's folder at the question
};
// After the pick, one per path: DEST's folder; else each pick's rule's (said once per folder on
// `err`: "Saving to E:\Series\Lioness S03 (save-to rule for downloads/tv)"), a rule's folder on a
// drive that isn't there or that is a file refused, and the folder asked for on `in` for the rest:
// "Save the other 2 to folder", or as before rules when it is for every pick; with no terminal,
// an error instead. Each folder made unless -n.
[[nodiscard]] std::expected<std::vector<PickDest>, DestStop> dest_of_picks(const DestStart& start, const DestSetup& setup,
                                                                         const Picked& picks, std::istream& in, std::ostream& err);

// -n's words for why a pick goes where it does: "save-to rule for downloads/tv", "no save-to rule"
// in a run that went by rules; "" otherwise (DEST, or a server without rules).
[[nodiscard]] std::string why_text(const PickDest& d);

// The fields of the log's "download" line for a run whose picks went by save-to rules (SAVETO.md
// 3.9: the start line is written before the rules are read): "-> by rules", the server and "2 of 3
// picks"; none when no pick went by a rule (DEST, or no rule covered any).
[[nodiscard]] std::vector<std::string> rules_log(std::string_view server, std::span<const PickDest> going);

} // namespace grab
