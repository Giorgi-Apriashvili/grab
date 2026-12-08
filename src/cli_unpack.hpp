#pragma once

// The grab command's unpacking (AFTER-DOWNLOAD.md 3.11): after each pick's success, the archive sets
// it completed are unpacked through the window's own child (`grab.exe unpack --for-window` under
// unpack::run_child: one path, the same memory limit, and a damaged archive can't take the run's
// summary and exit code down with it), by the window's rules (unpack_rows, section 2's Fixed):
// - only what this run downloaded: a set unpacks when at least one of its parts was fetched now and
//   every part is a pick's that ended with the server's file (a pick that ended "already there" or a
//   Skip that kept your file doesn't count, nor a part already on disk that no pick brought);
// - a set split over several file picks unpacks after the pick that completed it, each set once;
// - a folder pick's sets when it ended done, those at the top of a Save-to rule's own folder as lone
//   archives;
// - files of an archive already there that differ (a clash): --existing answers them, else the
//   question once per set on a console, else they are skipped;
// - the archives' fate is gui.json's afterUnpack.
// What decides is here in grab_core, so grab_tests reach it; cli_download.cpp only calls it.

#include "cli_console.hpp"
#include "cli_then.hpp"
#include "existing.hpp"
#include "folder_job.hpp"
#include "local_name.hpp"
#include "unpack_rows.hpp"
#include "unpack_write.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace grab::cli_unpack {

// The command's exit code when the downloads went well but an unpack failed.
inline constexpr int exit_unpack_failed = 7;

// The run's exit code (3.11), by precedence: 130 when Ctrl+C stopped it (a download or an unpack),
// else the downloads' own (the first failure's: 6 failed, 3 quit at a question), else 3 when the user
// quit at an unpack's question, else 7 when an unpack failed, else 0. "Can't unpack" (a password, a
// split zip) is a note, not a failure.
[[nodiscard]] int exit_code(int downloads, bool stopped, bool quit, bool unpack_failed);

// A file pick of the run, as the sets of its folder see it (a file row's, 3.3).
struct FilePick {
    std::filesystem::path target;                    // where it lands
    unpack_rows::Row row = unpack_rows::Row::queued; // queued until it ran; then done or failed
    bool fetched = false;  // it fetched the file now, not "already there"
    bool servers = false;  // it ended with the server's file at its name: not a Skip, not Keep both
    bool verified = false; // --verify proved it the server's file
};
// File pick `pick` whose download ended done with the server's file at `at` (fetch::Outcome::done):
// fetched now unless `present` ("already there"); the server's file at its name unless Keep both
// saved it under a second one (`at` isn't pick.target). Not by the answer: --existing both, or a
// Keep both for the rest, with nothing there to keep is still the server's file at its name.
void landed(FilePick& pick, const std::filesystem::path& at, bool present);

// The files in `folder` (not below it) as the sets see them: on disk, no download bringing them, the
// names each .sfv among them lists.
[[nodiscard]] std::vector<unpack_rows::Entry> on_disk(const std::filesystem::path& folder);
// `disk` (on_disk's for `folder`) with the run's file picks that land in `folder`: each pick's entry
// stands for its file (Entry::ref: the pick's index), on disk already or not.
[[nodiscard]] std::vector<unpack_rows::Entry> with_picks(std::span<const FilePick> picks, const std::filesystem::path& folder,
                                                         std::vector<unpack_rows::Entry> disk);
// A folder pick's files as its sets see them once it ended done: its tree by the files' local names
// (`mapping`), as the window's folder rows. Their .sfv names are read by Unpacker::after_folder.
[[nodiscard]] std::vector<unpack_rows::Entry> tree_entries(const folder::Tree& tree, const local::Mapping& mapping);

// The live line while a set unpacks: "Unpacking show (21 parts)" before the child says anything,
// then "Checking show (21 parts) against its .sfv 40%", "Unpacking show (21 parts) 45%", "Unpacking
// show (21 parts): moving 3 of 10 files into place".
[[nodiscard]] std::string progress_words(std::string_view name, std::size_t parts, const std::optional<unpack::Progress>& p);

// One run of the child on a request: each event as it comes (on the child's reading thread), then
// the result.
using Child = std::function<unpack::Unpacked(const unpack::Request&, const std::function<void(const unpack::Event&)>&)>;
// The real one: `grab_exe` (the command's own grab.exe) under unpack::run_child, ended by `stop`.
[[nodiscard]] Child real_child(std::filesystem::path grab_exe, std::stop_token stop);

struct Setup {
    Child child;
    std::optional<existing::Choice> existing; // --existing: the answer to every set's clashes
    bool console = false;                     // a console to ask on
    // The answer typed at a prompt; nullopt: the input ended (or Ctrl+C at it).
    std::function<std::optional<std::string>(const std::string& prompt)> ask;
    LiveLine* line = nullptr;
    cli_then::Busy* busy = nullptr; // the run's: let go while a question waits
    std::stop_token stop;           // Ctrl+C: the child ends and the run stops
    unpack::Fate fate = unpack::Fate::keep; // gui.json's afterUnpack
};

// How a pick's unpacks went.
enum class Went {
    ok,      // unpacked, nothing to unpack, or only notes ("Can't unpack", not grab's own)
    failed,  // an unpack failed (exit code 7 unless something weighs more)
    stopped, // Ctrl+C during an unpack or at its question: the run stops
    quit,    // [q]uit at a question: the run stops
};

class Unpacker {
public:
    explicit Unpacker(Setup setup);
    // File pick `at` of `picks` ended done (its FilePick filled in): the sets of its folder that the
    // run's picks bring and that are decided now (unpacked, or said why not), each once.
    Went after_file(std::span<const FilePick> picks, std::size_t at, const local::Mapping& mapping);
    // A folder pick ended done: its sets among `entries` (tree_entries'), in `root` (its folder here;
    // `dir_is_dest`: a Save-to rule's own folder, whose top sets count as lone archives).
    Went after_folder(std::vector<unpack_rows::Entry> entries, const std::filesystem::path& root, bool dir_is_dest,
                      const local::Mapping& mapping);
    // The unpacks that failed so far.
    [[nodiscard]] std::size_t failures() const { return failures_; }

private:
    Went sets(const std::vector<unpack_rows::Entry>& entries, const std::filesystem::path& root, bool file_picks,
              bool dir_is_dest, const local::Mapping& mapping);
    Went one(const unpack_rows::Found& found, const std::vector<unpack_rows::Entry>& entries, const std::filesystem::path& root,
             unpack::Placement placement, const local::Mapping& mapping);
    Went ended(const unpack_rows::Found& found, const std::vector<unpack_rows::Entry>& entries, const std::filesystem::path& root,
               const unpack::Unpacked& result);
    Went not_ready(const unpack_rows::Found& found, const std::vector<unpack_rows::Entry>& entries, const unpack_rows::Decision& d);
    // The answer to a set's clashes, or how the run stops instead.
    struct Answer {
        std::optional<existing::Choice> choice;
        Went went = Went::ok;
    };
    Answer clash_answer(std::string_view name, const std::optional<unpack::Clashes>& clashes);

    Setup s_;
    std::set<std::filesystem::path::string_type> handled_; // the sets decided, by their first part's place
    std::size_t failures_ = 0;
};

} // namespace grab::cli_unpack
