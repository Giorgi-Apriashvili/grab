#include "saveto.hpp"

#include "browse.hpp"
#include "gui_state.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "pins.hpp"
#include "queue_row.hpp"
#include "rclone_encoding.hpp"
#include "remote.hpp"
#include "sealed_file.hpp"
#include "server_files.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab::saveto {

namespace {

constexpr std::string_view header = "grab-saveto-sealed 1\n";
constexpr std::string_view purpose = "grab save-to rules";
constexpr std::string_view whole_text = "That's the whole server: Save to in Browse decides for it.";
constexpr std::string_view full_text = "A server holds 100 save-to rules: remove one first.";

// The file's kind (sealed_file.hpp).
constexpr sealed_file::Kind kind{.header = header,
                                 .purpose = purpose,
                                 .what = "grab's save-to rules",
                                 .version = version,
                                 .newer_text = newer_text,
                                 .cant_save = cant_save};

bool control(char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; }

// A login folder as REALPATH gives it: a full server path in the folder's limits.
bool good_home(std::string_view home) {
    return home.starts_with('/') && home.size() <= max_folder_bytes && rclone_enc::valid_utf8(home) &&
           !std::ranges::any_of(home, control);
}

// The rules of the file's "servers": entries that can't be a rule left out, a server's past
// max_per_server and a folder twice as spelled too; a server with none left out, its home too.
Rules rules_of(const json::Value& servers) {
    Rules rules;
    for (std::size_t i = 0; servers.kind == json::Value::Kind::object && i < servers.keys.size(); ++i) {
        const json::Value& entry = servers.items[i];
        if (servers.keys[i].empty() || entry.kind != json::Value::Kind::object || rules.contains(servers.keys[i])) continue;
        Server s;
        if (auto home = entry.string_of("home"); home && good_home(*home)) s.home = std::move(*home);
        const json::Value* list = entry.find("rules");
        for (std::size_t j = 0; list != nullptr && list->kind == json::Value::Kind::array && j < list->items.size(); ++j) {
            if (s.rules.size() == max_per_server) break;
            const json::Value& e = list->items[j];
            auto folder = e.string_of("folder");
            const auto to = e.string_of("to");
            if (!folder || !to || bad_folder(*folder, s.home) || std::ranges::contains(s.rules, *folder, &Rule::folder)) continue;
            auto target = target_of(*to);
            if (!target) continue;
            s.rules.push_back(Rule{.folder = std::move(*folder), .to = std::move(*target)});
        }
        if (!s.rules.empty()) rules.emplace(servers.keys[i], std::move(s));
    }
    return rules;
}

// The file's "servers" for `rules`: {"Main":{"home":"/home/u","rules":[{"folder":"tv","to":"E:\\TV"}]}};
// "home" only when known.
json::Value servers_of(const Rules& rules) {
    json::Value servers = json::Value::make_object();
    for (const auto& [server, s] : rules) {
        if (s.rules.empty()) continue;
        json::Value entry = json::Value::make_object();
        if (!s.home.empty()) entry.set("home", json::Value::make_string(s.home));
        json::Value list = json::Value::make_array();
        for (const Rule& r : s.rules) {
            json::Value e = json::Value::make_object();
            e.set("folder", json::Value::make_string(r.folder));
            e.set("to", json::Value::make_string(r.to));
            list.push(std::move(e));
        }
        entry.set("rules", std::move(list));
        servers.set(server, std::move(entry));
    }
    return servers;
}

// The server's entry, if it has one.
Server* server_of(Rules& rules, std::string_view server) {
    const auto it = rules.find(server);
    return it == rules.end() ? nullptr : &it->second;
}

// The server's entry gone once it has no rule.
void drop_if_empty(Rules& rules, std::string_view server) {
    if (const auto it = rules.find(server); it != rules.end() && it->second.rules.empty()) rules.erase(it);
}

// A folder's last name, as the window's words name it ("tv" of "downloads/tv/").
std::string last_name(std::string_view folder) {
    while (folder.size() > 1 && folder.ends_with('/')) folder.remove_suffix(1);
    const auto slash = folder.rfind('/');
    const std::string_view last = slash == std::string_view::npos ? folder : folder.substr(slash + 1);
    return std::string(last.empty() ? folder : last);
}

bool separator(char c) { return c == '\\' || c == '/'; }

// "x" can't be a folder on this PC, and why.
std::unexpected<std::string> cant_be(std::string_view typed, std::string_view why) {
    return util::failf("\"{}\" can't be a folder on this PC: {}", typed, why);
}

} // namespace

std::filesystem::path path_for(const std::filesystem::path& grab_conf) { return state_dir(grab_conf) / "saveto"; }

std::optional<std::string> bad_folder(std::string_view folder, std::string_view home) {
    if (folder.empty() || folder == "~") return std::string(whole_text);
    if (folder.size() > max_folder_bytes) return "That folder's path is too long for a save-to rule (at most 4 KiB).";
    if (!rclone_enc::valid_utf8(folder)) return "That folder's path isn't UTF-8, so it can't have a save-to rule.";
    if (std::ranges::any_of(folder, control)) return "That folder's path holds a control character, so it can't have a save-to rule.";
    const std::string c = server_files::canonical(folder, home);
    if (c.empty() || c == "/" || c == server_files::canonical("", home)) return std::string(whole_text);
    return std::nullopt;
}

std::expected<std::string, std::string> target_of(std::string_view typed) {
    const std::string_view t = util::trim(typed);
    const auto not_full = [&] { return util::failf(R"("{}" is not a full folder path. Use something like E:\Series.)", t); };
    if (t.empty()) return not_full();
    if (t.size() > max_target_bytes) return util::fail("That folder's path on this PC is too long (at most 4 KiB).");
    if (!rclone_enc::valid_utf8(t)) return util::fail("That folder's path on this PC isn't text (UTF-8).");
    // Windows' own forms (\\?\ takes a path as it is, \\.\ names a device): never typed for a folder.
    if (t.size() >= 4 && separator(t[0]) && separator(t[1]) && (t[2] == '?' || t[2] == '.') && separator(t[3])) {
        return util::failf(R"("{}" is a form Windows keeps for itself: use a plain folder path, such as E:\Series.)", t);
    }
    for (const char c : t) {
        if (static_cast<unsigned char>(c) < 0x20) return cant_be(t, "a name can't hold a control character");
        if (std::string_view("<>\"|?*").contains(c)) return cant_be(t, std::format("a name can't hold {}", c));
    }
    // A drive's (X:\) or a share's (\\server\share): nothing else is a full path.
    const bool drive = t.size() >= 3 && ((t[0] >= 'A' && t[0] <= 'Z') || (t[0] >= 'a' && t[0] <= 'z')) && t[1] == ':' && separator(t[2]);
    const bool share = !drive && t.size() >= 2 && separator(t[0]) && separator(t[1]);
    if (!drive && !share) return not_full();
    if (t.find(':', drive ? 2 : 0) != std::string_view::npos) return cant_be(t, "a name can't hold :");
    std::vector<std::string_view> parts;
    for (std::size_t at = drive ? 3 : 2; at <= t.size();) {
        std::size_t end = at;
        while (end < t.size() && !separator(t[end])) ++end;
        parts.push_back(t.substr(at, end - at));
        at = end + 1;
    }
    std::string out;
    std::size_t fixed = 0; // the parts ".." can't take away: a share's server and name
    std::vector<std::string_view> kept;
    if (share) {
        // \\server\share: both there, the server's name as it is.
        std::erase_if(parts, [](std::string_view p) { return p.empty(); });
        if (parts.size() < 2 || parts[0] == "." || parts[0] == ".." || parts[1] == "." || parts[1] == "..") return not_full();
        out = std::format(R"(\\{}\{})", parts[0], parts[1]);
        fixed = 2;
    } else {
        out = std::format("{}:", t[0]);
    }
    for (std::size_t i = fixed; i < parts.size(); ++i) {
        const std::string_view p = parts[i];
        if (p.empty() || p == ".") continue;
        if (p == "..") {
            if (!kept.empty()) kept.pop_back(); // above the drive's root or the share: there
            continue;
        }
        kept.push_back(p);
    }
    if (share && (parts[1].ends_with('.') || parts[1].ends_with(' '))) return cant_be(t, "a name can't end in a period or a space");
    for (const std::string_view p : kept) {
        if (local::is_device(p)) return cant_be(t, std::format("{} is a name Windows keeps for a device", p));
        if (p.ends_with('.') || p.ends_with(' ')) return cant_be(t, "a name can't end in a period or a space");
        out += std::format("\\{}", p);
    }
    if (drive && kept.empty()) out += '\\'; // the drive's root: X:\, never X: (that drive's current folder)
    return out;
}

std::expected<std::string, std::string> check_target(std::string_view typed) {
    auto to = target_of(typed);
    if (!to) return to;
    std::error_code ec;
    const auto st = std::filesystem::status(util::path_from_utf8(*to), ec);
    if (!ec && std::filesystem::exists(st) && !std::filesystem::is_directory(st)) return util::failf("{} is a file, not a folder.", *to);
    return to;
}

Loaded load(const std::filesystem::path& file) {
    auto loaded = sealed_file::load(file, kind);
    return Loaded{.rules = rules_of(loaded.servers), .newer = loaded.newer, .damaged = std::move(loaded.damaged),
                  .aside = std::move(loaded.aside)};
}

Loaded peek(const std::filesystem::path& file) {
    auto loaded = sealed_file::peek(file, kind);
    return Loaded{.rules = rules_of(loaded.servers), .newer = loaded.newer, .damaged = std::move(loaded.damaged), .aside = {}};
}

Updated update(const std::filesystem::path& file, const std::function<std::expected<bool, std::string>(Rules&)>& edit) {
    // The rules as the file had them, and after the edit; none when it never ran (the file unread).
    Rules before;
    Rules after;
    auto done = sealed_file::update(file, kind, [&](const json::Value& servers) -> std::expected<std::optional<json::Value>, std::string> {
        before = rules_of(servers);
        after = before;
        auto changed = edit(after);
        if (!changed) return util::fail(std::move(changed.error()));
        if (!*changed) return std::nullopt;
        return servers_of(after);
    });
    return Updated{.rules = done.changed ? std::move(after) : std::move(before),
                   .changed = done.changed,
                   .error = std::move(done.error),
                   .unread = done.unread,
                   .damaged = std::move(done.damaged),
                   .aside = std::move(done.aside)};
}

std::string home_of(const Rules& rules, std::string_view server, std::string_view home) {
    if (!home.empty()) return std::string(home);
    const auto it = rules.find(server);
    return it == rules.end() ? std::string() : it->second.home;
}

std::optional<Covering> covering(const Rules& rules, std::string_view server, std::string_view path, std::string_view home) {
    const auto it = rules.find(server);
    if (it == rules.end() || it->second.rules.empty()) return std::nullopt;
    const std::string h = home_of(rules, server, home);
    const std::string at = server_files::canonical(path, h);
    const std::string login = server_files::canonical("", h);
    std::optional<Covering> best;
    std::size_t depth = 0; // the best's canonical folder's length
    const auto& list = it->second.rules;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::string folder = server_files::canonical(list[i].folder, h);
        // The whole server, never a rule's: a rule made as the login folder's spelling before
        // grab knew it covers nothing once it does.
        if (folder.empty() || folder == "/" || folder == login) continue;
        if (best && folder.size() <= depth) continue;  // the first of two that are one folder decides
        if (at == folder) {
            best = Covering{.index = i, .below = {}};
        } else if (browse::is_below(at, folder)) {
            best = Covering{.index = i, .below = at.substr(folder.size() + 1)};
        } else {
            continue;
        }
        depth = folder.size();
    }
    return best;
}

std::optional<std::size_t> find(const Rules& rules, std::string_view server, std::string_view folder, std::string_view home) {
    const auto it = rules.find(server);
    if (it == rules.end()) return std::nullopt;
    const auto& list = it->second.rules;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].folder == folder) return i;
    }
    const std::string h = home_of(rules, server, home);
    const std::string want = server_files::canonical(folder, h);
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (server_files::canonical(list[i].folder, h) == want) return i;
    }
    return std::nullopt;
}

std::expected<void, std::string> add(Rules& rules, std::string_view server, std::string_view folder, std::string_view to,
                                     std::string_view home) {
    if (auto why = bad_folder(folder, home_of(rules, server, home))) return util::fail(std::move(*why));
    auto target = target_of(to);
    if (!target) return util::fail(std::move(target.error()));
    if (const auto there = find(rules, server, folder, home)) {
        const Rule& r = rules.find(server)->second.rules[*there];
        return util::failf("{} already saves to {}.", last_name(r.folder), r.to);
    }
    if (const auto* s = server_of(rules, server); s != nullptr && s->rules.size() >= max_per_server) return util::fail(std::string(full_text));
    Server& s = rules[std::string(server)];
    s.rules.push_back(Rule{.folder = std::string(folder), .to = std::move(*target)});
    if (!home.empty()) s.home = std::string(home);
    return {};
}

std::expected<bool, std::string> change(Rules& rules, std::string_view server, std::string_view folder, std::string_view to,
                                        std::string_view home) {
    auto target = target_of(to);
    if (!target) return util::fail(std::move(target.error()));
    const auto i = find(rules, server, folder, home);
    if (!i) return false;
    Rule& r = server_of(rules, server)->rules[*i];
    if (r.to == *target) return false;
    r.to = std::move(*target);
    return true;
}

bool remove(Rules& rules, std::string_view server, std::string_view folder, std::string_view home) {
    const auto i = find(rules, server, folder, home);
    if (!i) return false;
    auto& list = server_of(rules, server)->rules;
    list.erase(list.begin() + static_cast<std::ptrdiff_t>(*i));
    drop_if_empty(rules, server);
    return true;
}

bool set_home(Rules& rules, std::string_view server, std::string_view home) {
    Server* s = server_of(rules, server);
    if (home.empty() || s == nullptr || s->rules.empty() || s->home == home) return false;
    s->home = std::string(home);
    return true;
}

bool forget_home(Rules& rules, std::string_view server) {
    Server* s = server_of(rules, server);
    if (s == nullptr || s->home.empty()) return false;
    s->home.clear();
    return true;
}

bool forget_server(Rules& rules, std::string_view server) {
    const auto it = rules.find(server);
    if (it == rules.end()) return false;
    rules.erase(it);
    return true;
}

bool follow(Rules& rules, std::string_view server, std::string_view home, std::span<const pins::Moved> moves) {
    Server* s = server_of(rules, server);
    if (s == nullptr) return false;
    const std::string h = home_of(rules, server, home);
    auto& list = s->rules;
    const std::vector<pins::Ready> canon = pins::ready(moves, h); // once, not once per rule
    std::vector<bool> followed(list.size(), false);
    for (std::size_t i = 0; i < list.size(); ++i) {
        auto to = pins::moved_path(list[i].folder, h, std::span<const pins::Ready>(canon));
        if (!to) continue;
        list[i].folder = std::move(*to);
        followed[i] = true;
    }
    if (!std::ranges::contains(followed, true)) return false;
    // Two at one folder now, one of them moved here: the earlier stays. Two this change didn't move
    // (spelled two ways before the login folder was known) both stay.
    std::map<std::string, bool, std::less<>> kept_at; // a kept rule's folder: whether one moved there
    std::vector<Rule> kept;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const auto [it, fresh] = kept_at.try_emplace(server_files::canonical(list[i].folder, h), followed[i]);
        if (!fresh && (it->second || followed[i])) continue;
        kept.push_back(std::move(list[i]));
    }
    list = std::move(kept);
    return true;
}

Folder folder_of(const Rule& rule, std::string_view below, bool is_dir, const local::Mapping& mapping) {
    const std::filesystem::path to = util::path_from_utf8(rule.to);
    if (below.empty()) return Folder{.dest = to, .dir_is_dest = is_dir};
    const auto slash = below.rfind('/');
    if (slash == std::string_view::npos) return Folder{.dest = to, .dir_is_dest = false};
    return Folder{.dest = to / local::relative(below.substr(0, slash), mapping), .dir_is_dest = false};
}

namespace {

// A pick's row as plan places it: no Keep-both or numbered name yet (App's placements give those).
queue_row::Row row_of(const Pick& p, const Planned& d) {
    return queue_row::Row{.direction = queue_row::Direction::down,
                          .folder = p.folder,
                          .server = p.server,
                          .path = p.path,
                          .dest = d.dest,
                          .local_name = {},
                          .source = {},
                          .mapping = d.mapping,
                          .dir_is_dest = d.dir_is_dest};
}

// The folders above a canonical path, nearest first ("a/b/c": "a/b", "a"; "/a/b": "/a"), with the
// rest below each.
std::vector<std::pair<std::string_view, std::string_view>> above(std::string_view at) {
    std::vector<std::pair<std::string_view, std::string_view>> out;
    for (auto slash = at.rfind('/'); slash != std::string_view::npos && slash > 0; slash = at.rfind('/', slash - 1)) {
        out.emplace_back(at.substr(0, slash), at.substr(slash + 1));
    }
    return out;
}

// The text for a list of names: "a", "a and b", "a, b and c", "a, b, c and 2 more".
std::string names_text(const std::vector<std::string>& names) {
    constexpr std::size_t shown = 3;
    std::string out;
    const std::size_t n = std::min(names.size(), shown);
    for (std::size_t i = 0; i < n; ++i) {
        if (i > 0) out += i + 1 == n && names.size() <= shown ? " and " : ", ";
        out += names[i];
    }
    if (names.size() > shown) out += std::format(" and {} more", names.size() - shown);
    return out;
}

// The drive or share a full folder is on, as the words name it ("E:", "\\nas\media") and its root
// (E:\, \\nas\media\); nullopt when it is neither.
std::optional<std::pair<std::string, std::filesystem::path>> drive_of(const std::filesystem::path& folder) {
    const std::string s = util::path_to_utf8(folder);
    const bool letter = s.size() >= 2 && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':';
    if (letter) {
        const std::string name = std::format("{}:", static_cast<char>(s[0] >= 'a' ? s[0] - 'a' + 'A' : s[0]));
        return std::pair{name, util::path_from_utf8(name + "\\")};
    }
    if (s.size() < 3 || !separator(s[0]) || !separator(s[1])) return std::nullopt;
    std::vector<std::string_view> parts;
    for (std::size_t at = 2; at <= s.size() && parts.size() < 2;) {
        std::size_t end = at;
        while (end < s.size() && !separator(s[end])) ++end;
        if (end > at) parts.push_back(std::string_view(s).substr(at, end - at));
        at = end + 1;
    }
    if (parts.size() < 2 || parts[0] == "?" || parts[0] == ".") return std::nullopt; // \\?\ and \\.\ forms
    const std::string name = std::format(R"(\\{}\{})", parts[0], parts[1]);
    return std::pair{name, util::path_from_utf8(name + "\\")};
}

// Whether the drive or share of `g`'s folder is there: its root is a folder. A root the account may
// not read (rights on a folder of a share only) is there when a folder on the way to `g`'s is: only
// a root not found (an unplugged drive, a share that doesn't answer) refuses.
bool drive_there(const Going& g, const std::filesystem::path& root) {
    std::error_code ec;
    if (std::filesystem::is_directory(root, ec)) return true;
    if (ec != std::errc::permission_denied) return false;
    for (std::filesystem::path p = g.folder; !p.empty() && p != root && p != p.parent_path(); p = p.parent_path()) {
        if (std::filesystem::is_directory(p, ec)) return true;
    }
    return false;
}

// Whose folder it is, for the words: ": the rule for downloads/tv saves to E:\Series", ": Save to
// is E:\Downloads", or nothing for Download to….
std::string whose(const Going& g) {
    if (!g.rule.empty()) return std::format(": the rule for {} saves to {}", g.rule, g.rule_to);
    if (g.once) return {};
    return std::format(": Save to is {}", util::path_to_utf8(g.folder));
}

} // namespace

Plan plan(std::span<const Pick> picks, const Request& r) {
    Plan out;
    out.picks.reserve(picks.size());
    // The login folder a server's paths compare by: the one known now, else the server's kept one.
    const auto home_for = [&](std::string_view server) {
        const auto known = r.homes.find(server);
        const std::string_view now = known == r.homes.end() ? std::string_view{} : std::string_view(known->second);
        return r.rules == nullptr ? std::string(now) : home_of(*r.rules, server, now);
    };
    std::map<std::string, std::string, std::less<>> homes;
    for (const Pick& p : picks) {
        if (!homes.contains(p.server)) homes.emplace(p.server, home_for(p.server));
    }
    for (const Pick& p : picks) {
        Planned d{.dest = r.dest, .dir_is_dest = false, .rule = {}, .rule_to = {}, .mapping = r.mapping, .part_of = {}};
        std::optional<Covering> c;
        if (!r.once && r.rules != nullptr) c = covering(*r.rules, p.server, p.path, homes.find(p.server)->second);
        if (c) {
            const Rule& rule = r.rules->find(p.server)->second.rules[c->index];
            Folder f = folder_of(rule, c->below, p.folder, r.mapping);
            // A row of this very pick in the list, begun under other names (Settings → Names since):
            // its followed folder by those names, so the pick joins that row and its partial file.
            for (const auto& o : r.live) {
                if (o.direction != queue_row::Direction::down || o.server != p.server || o.path != p.path ||
                    o.folder != p.folder || o.mapping == r.mapping) {
                    continue;
                }
                const Folder then = folder_of(rule, c->below, p.folder, o.mapping);
                Planned as_then = d;
                as_then.dest = then.dest;
                as_then.dir_is_dest = then.dir_is_dest;
                as_then.mapping = o.mapping;
                const bool numbered = !o.local_name.empty() && local::key(o.dest / "x") == local::key(then.dest / "x");
                if (numbered || queue_row::key(row_of(p, as_then)) == queue_row::key(o)) {
                    f = then;
                    d.mapping = o.mapping;
                    break;
                }
            }
            d.dest = std::move(f.dest);
            d.dir_is_dest = f.dir_is_dest;
            d.rule = rule.folder;
            d.rule_to = rule.to;
        }
        out.picks.push_back(std::move(d));
    }

    // Picks that land inside one another (SAVETO.md 3.7): the folder picks of this Download and the
    // folders in the list, by server and canonical path.
    std::map<std::pair<std::string, std::string>, std::vector<std::size_t>> folders; // -> picks
    std::map<std::pair<std::string, std::string>, std::vector<std::size_t>> held;    // -> holders
    std::vector<std::string> at(picks.size());
    for (std::size_t i = 0; i < picks.size(); ++i) {
        at[i] = server_files::canonical(picks[i].path, homes.find(picks[i].server)->second);
        if (picks[i].folder) folders[{picks[i].server, at[i]}].push_back(i);
    }
    for (std::size_t h = 0; h < r.holders.size(); ++h) {
        const auto& row = r.holders[h].row;
        if (!homes.contains(row.server)) continue; // no pick on its server
        held[{row.server, server_files::canonical(row.path, homes.find(row.server)->second)}].push_back(h);
    }
    for (std::size_t i = 0; i < picks.size(); ++i) {
        if (folders.empty() && held.empty()) break;
        const Pick& p = picks[i];
        Planned& d = out.picks[i];
        const auto mine = queue_row::key(row_of(p, d));
        for (const auto& [up, rel] : above(at[i])) {
            const std::pair<std::string, std::string> where{p.server, std::string(up)};
            if (const auto it = folders.find(where); it != folders.end()) {
                for (const std::size_t j : it->second) {
                    if (j == i) continue;
                    const auto theirs = queue_row::local_file(row_of(picks[j], out.picks[j]), rel);
                    if (local::key(theirs) == mine) {
                        d.part_of = remote_basename(picks[j].path);
                        break;
                    }
                }
            }
            if (!d.part_of.empty()) break;
            const auto it = held.find(where);
            if (it == held.end()) continue;
            for (const std::size_t h : it->second) {
                const Holder& holder = r.holders[h];
                if (local::key(queue_row::local_file(holder.row, rel)) != mine) continue;
                // A file it won't fetch (skipped or failed), or a folder holding one: wanted after all.
                const bool wanted = std::ranges::any_of(holder.not_fetched, [&](const std::string& f) {
                    return f == rel || (p.folder && f.size() > rel.size() && f.starts_with(rel) && f[rel.size()] == '/');
                });
                if (wanted) continue;
                d.part_of = remote_basename(holder.row.path);
                break;
            }
            if (!d.part_of.empty()) break;
        }
    }
    out.used_save_to = !r.once && std::ranges::any_of(out.picks, [](const Planned& d) { return d.rule.empty() && d.part_of.empty(); });
    return out;
}

std::string part_of_text(std::span<const std::pair<std::string, std::string>> left) {
    constexpr std::size_t shown = 3;
    // By folder, in the order first named.
    std::vector<std::pair<std::string, std::vector<std::string>>> by;
    for (const auto& [name, folder] : left) {
        auto it = std::ranges::find(by, folder, &std::pair<std::string, std::vector<std::string>>::first);
        if (it == by.end()) it = by.insert(by.end(), {folder, {}});
        it->second.push_back(name);
    }
    if (by.empty()) return {};
    std::string out = "Not queued twice: ";
    for (std::size_t k = 0; k < by.size() && k < shown; ++k) {
        if (k > 0) out += "; ";
        out += std::format("{} {} part of {}", names_text(by[k].second), by[k].second.size() == 1 ? "is" : "are", by[k].first);
    }
    if (by.size() > shown) out += std::format("; and picks in {} more folders", by.size() - shown);
    return out + ".";
}

bool several_folders(std::span<const std::filesystem::path> folders) {
    std::set<std::filesystem::path::string_type> keys;
    for (const auto& f : folders) {
        keys.insert(local::key(f.lexically_normal() / "x")); // "E:\Series\" is E:\Series
        if (keys.size() > 1) return true;
    }
    return false;
}

std::optional<std::string> unusable(std::span<const Going> folders, Words words) {
    const bool command = words == Words::command;
    const std::string_view nothing = command ? "nothing was downloaded" : "nothing was queued";
    std::map<std::string, bool> there;                   // by drive's name: whether its root is there
    std::set<std::filesystem::path::string_type> asked; // folders already looked at
    for (const Going& g : folders) {
        const auto drive = drive_of(g.folder);
        if (!drive) continue;
        auto it = there.find(drive->first);
        if (it == there.end()) it = there.emplace(drive->first, drive_there(g, drive->second)).first;
        if (!it->second) {
            const bool share = drive->first.starts_with('\\');
            std::string_view end;
            if (command) {
                end = share ? " Pass DEST to save elsewhere." : " Plug the drive in, or pass DEST to save elsewhere.";
            } else if (!share) {
                end = g.rule.empty() ? " Plug the drive in, or choose another folder." : " Plug the drive in, or use Download to….";
            }
            return std::format("{} {}, so {}{}.{}", drive->first, share ? "doesn't answer" : "isn't there", nothing, whose(g), end);
        }
        // The folder, or the nearest folder above it that is there: one that is a file is in the way.
        if (!asked.insert(local::key(g.folder)).second) continue;
        for (std::filesystem::path p = g.folder; !p.empty() && p != drive->second && p != p.parent_path(); p = p.parent_path()) {
            std::error_code ec;
            const auto st = std::filesystem::status(p, ec);
            if (ec || !std::filesystem::exists(st)) continue;
            if (std::filesystem::is_directory(st)) break;
            return std::format("{} is a file, not a folder, so {}{}.", util::path_to_utf8(p), nothing, whose(g));
        }
    }
    return std::nullopt;
}

std::string list_text(const Rules& rules, std::string_view server) {
    const auto it = rules.find(server);
    if (it == rules.end() || it->second.rules.empty()) return {};
    std::string out = "save-to rules: ";
    for (std::size_t i = 0; i < it->second.rules.size(); ++i) {
        const Rule& r = it->second.rules[i];
        out += std::format("{}{} -> {}", i == 0 ? "" : "; ", r.folder, r.to);
    }
    return out;
}

std::string picker_title(std::string_view folder) {
    const std::string name = last_name(util::trim(folder));
    return name.empty() ? "Always save downloads to" : std::format("Always save downloads from {} to", name);
}

std::string home_left(const Rules& before, const Rules& after, std::string_view server) {
    return after.contains(server) ? std::string() : home_of(before, server);
}

std::string home_to_add(const Rules& rules, std::string_view server, std::string_view known, const std::string* left) {
    std::string home = home_of(rules, server, known);
    return home.empty() && left != nullptr && good_home(*left) ? *left : home;
}

} // namespace grab::saveto
