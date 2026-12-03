#pragma once

// Save-to rules (SAVETO.md): a server folder whose downloads always go to one folder on this PC,
// per server ("downloads/tv on Main -> E:\Series"). Kept in state_dir's "saveto", sealed for the
// current Windows user as Quick access's pins are (sealed_file.hpp), and changed one at a time
// under the settings lock from the file as it is then, so the window and `grab server remove`
// (and add) both change it. With a server's rules goes the login folder grab last learned for it
// (`home`), so that a rule made as "downloads/tv" covers "/home/u/downloads/tv/x" without asking
// the server. Nothing here asks a server anything: rules match paths as spelled
// (server_files::canonical; links aren't followed), and grab's own renames and moves carry them
// along (follow). A delete in grab keeps them: a folder made again takes its rule up again.
//
// In code this is "saveto"; the window's words say "save-to rule" (the speed schedule's rules are
// schedule::Rule).

#include "pins.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::saveto {

// One rule.
struct Rule {
    // The server folder, in grab's form exactly as Browse or a hit had it (relative to the login
    // folder, or absolute from "/"); never the whole server ("", "~", "/", the login folder).
    std::string folder;
    // Where its downloads go: a full folder on this PC (X:\... or \\server\share\...), as
    // target_of makes it. It doesn't have to exist yet.
    std::string to;
    bool operator==(const Rule&) const = default;
};
// A server's rules in the order they were made (which decides between two rules that turn out to
// be one folder), and its login folder's real path as grab last learned it ("" never learned).
struct Server {
    std::string home = {};
    std::vector<Rule> rules = {};
    bool operator==(const Server&) const = default;
};
// Each server's rules (by grab.conf section); a server with none has no entry, nor a `home`.
using Rules = std::map<std::string, Server, std::less<>>;

// The file's format: "grab-saveto-sealed 1\n", then {"version":1,"servers":{"Main":{"home":
// "/home/u","rules":[{"folder":"downloads/tv","to":"E:\\Series"}]}}} sealed by
// util::protect_for_user.
inline constexpr int version = 1;
inline constexpr std::size_t max_per_server = 100;
inline constexpr std::size_t max_folder_bytes = 4096;
inline constexpr std::size_t max_target_bytes = 4096;

// The configuration at `grab_conf`'s rules: state_dir's "saveto", beside "pins".
[[nodiscard]] std::filesystem::path path_for(const std::filesystem::path& grab_conf);

// What a change says when the file is of a newer version.
inline constexpr std::string_view newer_text = "These rules were saved by a newer grab: update grab to change them.";
// What a change says when it can't be saved: "grab couldn't save the save-to rules: <why>".
inline constexpr std::string_view cant_save = "grab couldn't save the save-to rules: ";

// ---- what a rule can be -------------------------------------------------------------------------

// Why `folder` can't be a rule's folder, in the window's words: the whole server ("", "~", "/", or
// the login folder however spelled, with `home` known: Save to is its folder), over
// max_folder_bytes, a control character (NUL included) or not UTF-8; nullopt when it can.
[[nodiscard]] std::optional<std::string> bad_folder(std::string_view folder, std::string_view home = {});
// `typed` (spaces around it dropped) as a rule's folder on this PC, one spelling of it: a drive's
// (X:\..., the root X:\ itself too) or a share's (\\server\share\...), either slash, "." and ".."
// taken away, no separator at the end but a drive root's. Refused, in the window's words: not
// such a full path; \\?\ or \\.\ in front; over max_target_bytes or not UTF-8; a character
// Windows can't have in a name (< > " | ? * or a control character), a ':' but the drive's; a
// part that is a device name (CON, NUL, COM1...) or ends in a period or a space. Asks no disk.
[[nodiscard]] std::expected<std::string, std::string> target_of(std::string_view typed);
// target_of, and refused when the folder is an existing file. Asks the disk (a share that
// doesn't answer waits as long as Windows does).
[[nodiscard]] std::expected<std::string, std::string> check_target(std::string_view typed);

// ---- the file -----------------------------------------------------------------------------------

struct Loaded {
    Rules rules;
    // Saved by a newer grab: shown as far as it can be read, and never written over.
    bool newer = false;
    // A file that couldn't be read: why, and where it was moved aside ("saveto.bad-<date>-<time>").
    // The rules then start empty. `aside` is empty when the file was left where it is (it couldn't
    // be read at all, or moved).
    std::string damaged = {};
    std::filesystem::path aside = {};
};
// The rules saved; none when there is no file. Entries that can't be a rule are left out (a bad
// folder or target, a folder twice as spelled, a server's past max_per_server), and so is a kept
// login folder that isn't a full server path. The rest as sealed_file::load.
[[nodiscard]] Loaded load(const std::filesystem::path& file);

// A change made to the file: the rules after it (as they are when it changed nothing, was refused
// or couldn't be saved), whether it was written, and why not in the window's words ("" when it
// changed nothing or was saved): the edit's refusal, newer_text, or cant_save and why.
struct Updated {
    Rules rules;
    bool changed = false;
    std::string error = {};
    // The file couldn't be read at all, or locked, or its damaged content couldn't be moved aside:
    // the change was refused and the file left alone, and `rules` (none) aren't the file's.
    bool unread = false;
    // A file whose content couldn't be read, moved aside before the change: it started from none.
    std::string damaged = {};
    std::filesystem::path aside = {};
};
// `edit` (true: it changed the rules; an error: refused, nothing written) applied under the
// settings lock to the file as it is then, as sealed_file::update does it; the file goes with the
// last rule.
[[nodiscard]] Updated update(const std::filesystem::path& file, const std::function<std::expected<bool, std::string>(Rules&)>& edit);

// ---- matching (nothing asked of a server or the disk) -------------------------------------------
// Paths compare as server_files::canonical makes them with the login folder the rules of a server
// match by: `home`, the one known now (the window's, once Browse asked the account), else the
// server's kept one, else none (only the spellings given compare: a relative folder never covers
// an absolute path then). Bytes as they are: case matters, grab's ‛XX forms compare as written.

// The login folder `server`'s rules match by: `home` when known, else the kept one ("" none).
[[nodiscard]] std::string home_of(const Rules& rules, std::string_view server, std::string_view home = {});

// The rule that decides for `path` on `server`: of the rules whose folder `path` is, or is below
// by whole names ("tv" doesn't cover "tvshows"), the deepest; of two that are one folder (made
// before grab knew the login folder), the one made first. Its index in the server's rules, and
// `path` below its folder as canonical spells it ("" when `path` is the folder).
struct Covering {
    std::size_t index = 0;
    std::string below = {};
    bool operator==(const Covering&) const = default;
};
[[nodiscard]] std::optional<Covering> covering(const Rules& rules, std::string_view server, std::string_view path,
                                               std::string_view home = {});

// ---- changes to the list (nothing written) ------------------------------------------------------

// The index of `server`'s rule for `folder`, if any: the same spelling first, else the same folder.
[[nodiscard]] std::optional<std::size_t> find(const Rules& rules, std::string_view server, std::string_view folder,
                                              std::string_view home = {});
// A rule: `folder` on `server` to `to` (through target_of), last; `home` (the login folder known
// now, if any) kept for the server with it. Refused: a folder bad_folder refuses or a target
// target_of refuses, the folder having a rule already ("tv already saves to E:\Series."), or the
// server's list full.
[[nodiscard]] std::expected<void, std::string> add(Rules& rules, std::string_view server, std::string_view folder,
                                                   std::string_view to, std::string_view home = {});
// The rule for `folder` saves to `to` (through target_of) from now on. Whether it changed (no
// rule there, or the same target: no); refused for a target target_of refuses.
[[nodiscard]] std::expected<bool, std::string> change(Rules& rules, std::string_view server, std::string_view folder,
                                                      std::string_view to, std::string_view home = {});
// The rule for `folder` goes (the server's entry, its `home` too, with its last). Whether one went.
bool remove(Rules& rules, std::string_view server, std::string_view folder, std::string_view home = {});

// The login folder learned for `server` kept, when it has rules and it differs from the kept one
// ("" changes nothing). Whether it changed.
bool set_home(Rules& rules, std::string_view server, std::string_view home);
// The kept login folder of `server` dropped: an Edit to another user, host or port (another
// account's login folder is another). Its rules stay. Whether it changed.
bool forget_home(Rules& rules, std::string_view server);
// A server removed, or a new one taking the name of rules an older grab's Remove left: all its
// rules go, its `home` with them. Whether one went.
bool forget_server(Rules& rules, std::string_view server);
// grab's own renames and moves on `server`: each rule at or below a `from` follows to its `to`,
// as pins::follow (pins::moved_path), its target kept. Two rules that end at one folder keep the
// earlier. A copy moves nothing, and a delete keeps every rule. Whether a rule changed.
bool follow(Rules& rules, std::string_view server, std::string_view home, std::span<const pins::Moved> moves);

} // namespace grab::saveto
