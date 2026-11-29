#include "queue_row.hpp"

#include "existing.hpp"
#include "folder_job.hpp"
#include "local_name.hpp"
#include "local_walk.hpp"
#include "remote.hpp"
#include "util.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace grab::queue_row {

std::filesystem::path local_of(const Row& r) {
    if (r.direction == Direction::up) return r.source;
    return r.local_name.empty() ? r.dest / local::relative(remote_basename(r.path), r.mapping) : r.dest / r.local_name;
}

std::filesystem::path local_file(const Row& r, std::string_view rel, const std::filesystem::path& local_name) {
    if (r.direction == Direction::up) return local_walk::local_path(r.source, rel);
    const auto dir = r.local_name.empty() ? folder::local_dir(r.dest, r.path, r.mapping) : r.dest / r.local_name;
    return local_name.empty() ? dir / local::relative(rel, r.mapping) : dir / local_name;
}

std::filesystem::path::string_type key(const Row& r) {
    if (r.direction == Direction::down) return local::key(local_of(r));
    return util::path_from_utf8("up|" + r.server + "|" + r.path).native();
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
    // Or under its own name there (numbered, or Keep both's): that row, as it is.
    const auto folder_key = local::key(row.dest / "x"); // "D:\x\" and "d:\X" are one folder
    for (const auto& o : live) {
        if (same_pick(o) && !o.local_name.empty() && local::key(o.dest / "x") == folder_key) {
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
