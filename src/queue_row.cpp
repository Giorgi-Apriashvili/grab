#include "queue_row.hpp"

#include "existing.hpp"
#include "folder_job.hpp"
#include "local_name.hpp"
#include "local_walk.hpp"
#include "remote.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::queue_row {

namespace {

using Native = std::filesystem::path::string_type;
constexpr auto sep = std::filesystem::path::preferred_separator;

// A folder as one spelling: '/' as the separator, none at the end but a drive root's ("D:\").
Native trimmed(const std::filesystem::path& p) {
    Native s = p.native();
    std::ranges::replace(s, static_cast<std::filesystem::path::value_type>('/'), sep);
    while (s.size() > 1 && s.back() == sep && !(s.size() == 3 && s[1] == ':')) s.pop_back();
    return s;
}

// Whether `child` is inside the folder `parent`, by whole names (both trimmed keys).
bool inside(const Native& child, const Native& parent) {
    return child.size() > parent.size() && child.starts_with(parent) && (parent.back() == sep || child[parent.size()] == sep);
}

// Where a row writes, for overlaps: its key, and a download's file or folder as Windows compares it.
struct Spot {
    Native key;
    Native at;
    bool down = false;
    bool folder = false;
};
Spot spot_of(const Row& r) {
    const bool down = r.direction == Direction::down;
    return Spot{.key = key(r), .at = down ? local::key(trimmed(local_of(r))) : Native{}, .down = down, .folder = r.folder};
}
bool meet(const Spot& a, const Spot& b) {
    if (a.key == b.key) return true;
    if (!a.down || !b.down) return false;
    return a.at == b.at || (b.folder && inside(a.at, b.at)) || (a.folder && inside(b.at, a.at));
}

} // namespace

std::filesystem::path local_of(const Row& r) {
    if (r.direction == Direction::up) return r.source;
    if (r.folder && r.dir_is_dest) return r.dest;
    return r.local_name.empty() ? r.dest / local::relative(remote_basename(r.path), r.mapping) : r.dest / r.local_name;
}

std::filesystem::path local_file(const Row& r, std::string_view rel, const std::filesystem::path& local_name) {
    if (r.direction == Direction::up) return local_walk::local_path(r.source, rel);
    const auto dir = r.dir_is_dest           ? r.dest
                     : r.local_name.empty() ? folder::local_dir(r.dest, r.path, r.mapping)
                                            : r.dest / r.local_name;
    return local_name.empty() ? dir / local::relative(rel, r.mapping) : dir / local_name;
}

std::filesystem::path::string_type key(const Row& r) {
    // A rule's own folder is its target, however that is spelled ("E:\Series\" is E:\Series).
    if (r.direction == Direction::down && r.folder && r.dir_is_dest) return local::key(trimmed(r.dest));
    if (r.direction == Direction::down) return local::key(local_of(r));
    return util::path_from_utf8("up|" + r.server + "|" + r.path).native();
}

bool overlaps(const Row& a, const Row& b) { return meet(spot_of(a), spot_of(b)); }

bool writes(const Row& r, const std::filesystem::path& file) {
    if (r.direction != Direction::down) return false;
    return meet(Spot{.key = local::key(file), .at = local::key(trimmed(file)), .down = true, .folder = false}, spot_of(r));
}

std::optional<std::size_t> next_free(std::size_t count, const std::function<bool(std::size_t)>& allowed,
                                     const std::function<Row(std::size_t)>& queued, std::span<const Row> running) {
    std::vector<Spot> busy;
    busy.reserve(running.size());
    for (const Row& r : running) busy.push_back(spot_of(r));
    for (std::size_t k = 0; k < count; ++k) {
        if (allowed && !allowed(k)) continue;
        const Spot s = spot_of(queued(k));
        if (std::ranges::none_of(busy, [&](const Spot& b) { return meet(s, b); })) return k;
    }
    return std::nullopt;
}

Placed place(const Row& added, const std::vector<Row>& live) {
    auto row = added;
    row.local_name.clear();
    auto same_pick = [&](const Row& o) {
        return o.direction == row.direction && o.folder == row.folder && o.server == row.server && o.path == row.path;
    };
    // The same file into the same place under the names it started with: those names.
    for (const auto& o : live) {
        if (!same_pick(o) || o.mapping == row.mapping) continue;
        auto as_then = row;
        as_then.mapping = o.mapping;
        if (key(as_then) == key(o)) {
            row.mapping = o.mapping;
            break;
        }
    }
    const auto at = key(row);
    if (std::ranges::any_of(live, [&](const Row& o) { return same_pick(o) && key(o) == at; })) {
        return Placed{.mapping = row.mapping, .local_name = {}, .twin = true};
    }
    // A rule's own folder writes into its target, under no name of its own to number.
    if (row.folder && row.dir_is_dest) return Placed{.mapping = row.mapping, .local_name = {}, .twin = false};
    // Or under its own name there (numbered, or Keep both's): that row, as it is.
    const auto folder_key = local::key(row.dest / "x"); // "D:\x\" and "d:\X" are one folder
    for (const auto& o : live) {
        if (same_pick(o) && !o.dir_is_dest && !o.local_name.empty() && local::key(o.dest / "x") == folder_key) {
            return Placed{.mapping = o.mapping, .local_name = o.local_name, .twin = true};
        }
    }
    // Another server file lands on its name: the next number free.
    auto taken = [&](const Row& r) {
        const auto k = key(r);
        return std::ranges::any_of(live, [&](const Row& o) { return key(o) == k; });
    };
    const std::string name = util::path_to_utf8(local_of(row).filename());
    for (int n = 2; taken(row) && n < 1000; ++n) {
        row.local_name = util::path_from_utf8(row.folder ? std::format("{} ({})", name, n) : existing::numbered(name, n));
    }
    return Placed{.mapping = row.mapping, .local_name = row.local_name, .twin = false};
}

bool allows(Direction direction, Act act) {
    switch (act) {
    case Act::open:
    case Act::open_folder:
    case Act::discard_local:
    case Act::resolve_existing: return direction == Direction::down;
    case Act::discard_server:
    case Act::resolve_server_existing: return direction == Direction::up;
    }
    return false;
}

Act undo_of(const Row& r) { return r.direction == Direction::up ? Act::discard_server : Act::discard_local; }

} // namespace grab::queue_row
