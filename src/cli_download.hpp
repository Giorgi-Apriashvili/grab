#pragma once

// The grab command's downloads with grab's own engine: files with the resumable ranged download
// (fetch::run), folders with folder::run, one after another, each with the server's whole
// connection budget. Progress is one line redrawn on the console (cli_console.hpp); Ctrl+C stops
// cleanly and keeps what is on disk for the next run.

#include "cli.hpp"
#include "cli_dest.hpp"
#include "engine.hpp"
#include "existing.hpp"
#include "power.hpp"
#include "ssh_pool.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace grab {

inline constexpr int exit_download_failed = 6;
inline constexpr int exit_aborted = 3; // as a pick that was aborted

// A file already there that a download would replace although it differs from the server's.
struct ExistingFile {
    std::string name;                     // as shown
    std::filesystem::path local;          // the file there
    std::uint64_t size = 0;               // the server's
    std::optional<std::int64_t> modified; // the server's, Unix seconds
    // Why it couldn't be compared with the server's (the check failed); empty when it was.
    std::string uncompared = {};
    // The folder it is in, said under it when the picks go to more than one (save-to rules).
    std::string folder = {};
};
// The answer: what to do, and whether it also goes for every later question of this run
// (--existing, or a capital letter).
struct Answer {
    existing::Choice choice = existing::Choice::ask;
    bool for_all = false;
};
// What to do with them (`count` of them in all, `files` some): --existing, else asked on the
// console ([r]eplace, [k]eep both, [s]kip, [q]uit; with `offer_all`, R, K or S answer the rest
// of the run too). An exit code instead when the user quits, or there is no console to ask on
// (with a message).
[[nodiscard]] std::expected<Answer, int> choose_existing(const Options& opts, const std::vector<ExistingFile>& files,
                                                       std::size_t count, bool offer_all = false);


struct DownloadTally {
    std::size_t done = 0;
    std::vector<std::string> failed; // remote paths
    bool stopped = false;            // Ctrl+C
    bool quit = false;               // [q]uit at a question
    std::size_t not_started = 0;     // picks left when it stopped or quit, or the server refused the login
    // The exit code: 0, else by precedence 130 (Ctrl+C), the first download failure's.
    int code = 0;
    bool reached = false;            // it got to the picks' downloads (-n: it said what they would be)
    // Ctrl+C was pressed, also as the run ended by itself (the last pick's last bytes): not `stopped`,
    // nor in the exit code, but --then doesn't go on (someone is at the PC).
    bool pressed = false;
};

// Downloads `paths` (picked search hits, files or folders by opts.mode), each into its folder in
// `into` (one per path: DEST's, its save-to rule's, or the one asked for; cli_dest.hpp). `sizes`
// and `modified` (Unix seconds) are the hits', for the checks before fetching and --dry-run.
// `pools`: the command's grab's own SSH connections (engine = grab), its search's among them, so
// the download uses the connection the search logged in with. A pick whose login the server refuses
// ends the run, the others not tried (ADD-SERVER.md 5.9). `busy_name`: Local\grab-busy's (the tests use
// one of their own).
[[nodiscard]] DownloadTally download_with_grab(const engine::Context& ctx, const Options& opts,
                                               const std::vector<std::string>& paths,
                                               const std::unordered_map<std::string, std::uint64_t>& sizes,
                                               const std::unordered_map<std::string, std::int64_t>& modified,
                                               const std::vector<PickDest>& into, ssh::Pools& pools,
                                               const std::wstring& busy_name = std::wstring(power::busy_mark_name));

} // namespace grab
