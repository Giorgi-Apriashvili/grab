#pragma once

// A download that would replace a file already there which differs from the server's (another
// size, or older): grab asks first. Replace it, keep both (the new one as "name (2).ext", as
// Explorer names a second copy), or skip it and keep yours. A copy that matches the server's
// (fetch::up_to_date) is no question: it is simply not fetched again.

#include "fetch.hpp"
#include "local_name.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::existing {

enum class Choice { ask, replace, keep_both, skip };
[[nodiscard]] std::string_view name(Choice c);                    // "ask", "replace", "both", "skip"
[[nodiscard]] std::optional<Choice> parse(std::string_view text); // those names

// A file at `local` that a download of the server's file (`size`; modified `modtime_ns`
// nanoseconds after 1970, when known) would replace although it differs: one that isn't
// fetch::up_to_date.
[[nodiscard]] bool differs(const std::filesystem::path& local, std::uint64_t size,
                           std::optional<std::int64_t> modtime_ns);

// "name (n).ext": the extension is what follows the last '.', unless the name starts with it.
[[nodiscard]] std::string numbered(std::string_view name, int n);
// Where the second copy goes: "name (2).ext" next to `target`, or (3) and so on, the first with
// nothing there that isn't reserved.
[[nodiscard]] std::optional<std::filesystem::path> second_copy(const std::filesystem::path& target,
                                                               const fetch::Reserved& reserved = {});
// A numbered copy next to `target` ("name (2).ext", (3)...) that already is the server's file
// (fetch::up_to_date): kept by an earlier Keep both, so nothing is fetched again (review G112).
[[nodiscard]] std::optional<std::filesystem::path> kept_copy(const std::filesystem::path& target, std::uint64_t size,
                                                             std::optional<std::int64_t> modtime_ns);

// Where each of a command's picks (server paths) lands in `dest`: DEST\<its name> by `mapping`
// ([grab] name_replace). A pick whose name an earlier pick already takes (the same name in two
// server folders, one differing only in case, or a:b and a?b with '_') gets the next number, as
// Keep both names a second copy: "name (2).ext", or for `folders` "name (2)" (review G103).
// Numbered by pick order, so the same picks land the same way again.
[[nodiscard]] std::vector<std::filesystem::path> pick_targets(const std::filesystem::path& dest,
                                                              const std::vector<std::string>& paths, bool folders,
                                                              const local::Mapping& mapping = {});
// The folder a pick goes into (DEST, its save-to rule's, or the one asked for: SAVETO.md 3.9);
// with `dir_is_dest`, a folder that is a save-to rule's own folder, whose files go into `folder`
// itself (SAVETO.md 3.3).
struct Into {
    std::filesystem::path folder;
    bool dir_is_dest = false;
};
// pick_targets with a folder per pick (`into`, one per path): FOLDER\<its name>, numbered when an
// earlier pick takes that place in the same folder, however the folder is spelled; picks in two
// folders never are. A `dir_is_dest` pick's place is its folder itself, never numbered: a pick
// that would land there is.
[[nodiscard]] std::vector<std::filesystem::path> pick_targets(std::span<const Into> into, const std::vector<std::string>& paths,
                                                              bool folders, const local::Mapping& mapping = {});

// The file already there, for the question.
struct Local {
    std::uint64_t size = 0;
    std::optional<std::int64_t> modified; // Unix seconds
};
[[nodiscard]] std::optional<Local> local_file(const std::filesystem::path& p);

} // namespace grab::existing
