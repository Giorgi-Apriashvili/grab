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

#include "local_name.hpp"
#include "pins.hpp"
#include "queue_row.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
// The rules as load reads them, nothing moved aside: the grab command's, which never writes the
// file (SAVETO.md 3.4: only the window moves a damaged one aside). `aside` is always empty.
[[nodiscard]] Loaded peek(const std::filesystem::path& file);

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

// ---- downloads by rule (SAVETO.md 3.3, 3.7) -----------------------------------------------------

// Where a pick under a rule lands (decision 1: the server's folders below the rule's are followed):
// the folder on this PC it goes into, under its own name as anywhere (a file as the file, a folder
// as a folder with its tree). The rule's target with the pick's folders between the rule's folder
// and the pick, each name as `mapping` makes it for Windows (local::relative: nothing a server
// names climbs out of the target); the rule's own folder downloaded (a folder, `below` empty) is
// the target itself, its contents in it (`dir_is_dest`). `below`: the pick's path below the rule's
// folder (Covering::below).
struct Folder {
    std::filesystem::path dest;
    bool dir_is_dest = false;
    bool operator==(const Folder&) const = default;
};
[[nodiscard]] Folder folder_of(const Rule& rule, std::string_view below, bool is_dir, const local::Mapping& mapping = {});

// One pick of a Download: a server file or folder (grab's form) on its server.
struct Pick {
    std::string server;
    std::string path;
    bool folder = false;
};
// A folder download in the list, queued, running or paused (a failed or finished one fetches
// nothing more): its row, and the files it won't fetch (skipped or failed, relative to it as the
// server names them), which picked again are wanted after all.
struct Holder {
    queue_row::Row row;
    std::vector<std::string> not_fetched = {};
};
// What a Download goes by.
struct Request {
    std::filesystem::path dest; // Save to, or Download to…'s folder
    // Download to… (or "This time"): every pick into `dest` as it is, whatever the rules.
    bool once = false;
    const Rules* rules = nullptr;
    // The login folder each server's rules match by now (the window's, once Browse asked), by server.
    std::map<std::string, std::string, std::less<>> homes = {};
    local::Mapping mapping = {}; // the names Settings gives now
    // The download rows in the list (not done or cancelled): a pick with a row of its own there
    // keeps the names that row started with (queue_row::place), its followed folder too.
    std::vector<queue_row::Row> live = {};
    std::vector<Holder> holders = {};
};
// Where one pick goes.
struct Planned {
    std::filesystem::path dest;
    bool dir_is_dest = false;
    std::string rule = {};       // the folder of the rule that chose it; "" Save to or Download to…
    std::string rule_to = {};    // that rule's target
    local::Mapping mapping = {}; // the names it takes
    // Left out: the name of the folder it is part of, picked in the same Download or a folder
    // download in the list, where that folder puts it too ("" it is queued).
    std::string part_of = {};
};
struct Plan {
    std::vector<Planned> picks; // in the picks' order
    bool used_save_to = false;  // a pick to be queued goes to Save to: the Download remembers its folder
};
// Each pick's folder (SAVETO.md 3.7): with `once`, `dest`; else the deepest rule covering it
// (folder_of), else `dest` (Save to). A rule never decides for the files inside a folder pick: the
// folder goes whole. A pick that lies below a folder of the same Download, or below a folder in
// the list (`holders`), and lands where that folder puts it, is left out (`part_of`): two rows
// would fetch it into one place. Not a file that folder won't fetch, nor a pick that lands apart
// (Download to…, another rule). Nothing asked of a server or the disk.
[[nodiscard]] Plan plan(std::span<const Pick> picks, const Request& r);

// The banner's line for picks left out, each by its name and the folder it is part of: "Not queued
// twice: ep08.mkv is part of Lioness S03." Several: "Not queued twice: ep08.mkv and ep09.mkv are
// part of Lioness S03; x.mkv is part of Film." At most 3 names a folder ("and 2 more") and 3 folders.
[[nodiscard]] std::string part_of_text(std::span<const std::pair<std::string, std::string>> left);

// Whether a Download's picks go to more than one folder on this PC, however each is spelled
// ("E:\Series\", "e:/series" and E:\Series are one): the existing-file question then names each
// file's folder.
[[nodiscard]] bool several_folders(std::span<const std::filesystem::path> folders);

// A folder a Download goes to, and whose it is: a rule's (its folder and target), Save to's, or
// Download to…'s (`once`).
struct Going {
    std::filesystem::path folder;
    std::string rule = {};
    std::string rule_to = {};
    bool once = false;
};
// Whose words a refusal is in: the window's Download ("nothing was queued", Download to…), or the
// grab command's ("nothing was downloaded", DEST).
enum class Words { window, command };
// Why nothing of a Download can be queued, before anything is (SAVETO.md 3.7): a folder of it on a
// drive that isn't there (an unplugged E:, a letter no longer mapped, a share that doesn't answer),
// or one that is a file or lies below one; in `words`, naming whose folder it is. Each drive asked
// once. A folder not there yet on a drive that is will be made when its download starts. nullopt
// when every folder can be used. Asks the disk (a share that doesn't answer waits as long as
// Windows does).
[[nodiscard]] std::optional<std::string> unusable(std::span<const Going> folders, Words words = Words::window);

// ---- the grab command (SAVETO.md 3.9) -----------------------------------------------------------

// `grab server list`'s line for `server`'s rules, in the order they were made: "save-to rules:
// downloads/tv -> E:\Series; downloads/film -> E:\Movies"; "" when it has none.
[[nodiscard]] std::string list_text(const Rules& rules, std::string_view server);

// ---- the window (SAVETO.md 3.5) -----------------------------------------------------------------

// The folder picker's title for a rule of `folder` (Browse's menus, Settings' Add and Change…):
// "Always save downloads from tv to", the folder's last name whole; "Always save downloads to" for
// none typed yet.
[[nodiscard]] std::string picker_title(std::string_view folder);

// A server's last rule removed takes its entry and kept login folder with it (3.4), and an Undo's
// add made before Browse opens the server again would know none, so a rule spelled relative would
// stop covering paths spelled from '/'. The window keeps that folder for the session instead:
// `home_left` is the one `before` kept for `server` when `after` has no entry for it ("" else), and
// `home_to_add` the login folder an add goes by: `known` (Browse's now), else the one `rules` keep,
// else `*left` (nullptr: none kept).
[[nodiscard]] std::string home_left(const Rules& before, const Rules& after, std::string_view server);
[[nodiscard]] std::string home_to_add(const Rules& rules, std::string_view server, std::string_view known,
                                      const std::string* left);

} // namespace grab::saveto
