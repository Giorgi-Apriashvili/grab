#include "space.hpp"

#include "fetch.hpp"
#include "local_name.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
// drive_of's volume names (windows.h brings them in first).
#include <fileapi.h>
#include <minwindef.h>
#endif

namespace grab::space {

namespace fs = std::filesystem;

namespace {

// `path` or the nearest folder above it that exists; nullopt when none does (a missing drive).
std::optional<fs::path> nearest_existing(fs::path path) {
    std::error_code ec;
    path = fs::absolute(path, ec);
    if (ec) return std::nullopt;
    while (true) {
        if (fs::is_directory(path, ec)) return path;
        const auto up = path.parent_path();
        if (up.empty() || up == path) return std::nullopt;
        path = up;
    }
}

} // namespace

std::string drive_of(const fs::path& path) {
    std::string drive;
#ifdef _WIN32
    if (const auto at = nearest_existing(path)) {
        // A share ("\\server\share\"), or a real mount point (a drive's root, a mounted folder): on a
        // subst drive Windows names the first folder below its root ("Y:\Series\") and fails for the
        // root itself, so that goes by the path's root below ("Y:").
        std::array<wchar_t, MAX_PATH + 1> volume{};
        std::array<wchar_t, MAX_PATH + 1> name{};
        if (GetVolumePathNameW(at->c_str(), volume.data(), MAX_PATH + 1) &&
            ((volume[0] == L'\\' && volume[1] == L'\\') ||
             GetVolumeNameForVolumeMountPointW(volume.data(), name.data(), MAX_PATH + 1))) {
            drive = util::path_to_utf8(fs::path(volume.data()));
        }
    }
#endif
    if (drive.empty()) {
        std::error_code ec;
        const auto full = fs::absolute(path, ec);
        drive = util::path_to_utf8((ec ? path : full).root_path());
    }
    // "E:\" reads "E:", "\\server\share\" "\\server\share"; "/" stays.
    while (drive.size() > 1 && (drive.ends_with('\\') || drive.ends_with('/'))) drive.pop_back();
    return drive;
}

std::optional<std::uint64_t> free_bytes(const fs::path& path) {
    const auto at = nearest_existing(path);
    if (!at) return std::nullopt;
    std::error_code ec;
    const auto info = fs::space(*at, ec);
    if (ec) return std::nullopt;
    std::uint64_t free = info.available;
#ifndef NDEBUG
    // Testing a full drive without filling one: one number, or "E:=n;C:=m" per drive.
    if (const auto cap = util::getenv_utf8("GRAB_TEST_FREE_BYTES")) {
        const auto number = [](std::string_view text) -> std::optional<std::uint64_t> {
            std::uint64_t n = 0;
            const auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), n);
            return err == std::errc{} && end == text.data() + text.size() ? std::optional(n) : std::nullopt;
        };
        if (cap->find('=') == std::string::npos) {
            if (const auto n = number(*cap)) free = std::min(free, *n);
        } else {
            const std::string drive = util::to_lower(drive_of(path));
            for (const auto part : std::views::split(std::string_view(*cap), ';')) {
                const std::string_view one(part.begin(), part.end());
                const auto eq = one.find('=');
                if (eq == std::string_view::npos || util::to_lower(util::trim(one.substr(0, eq))) != drive) continue;
                if (const auto n = number(util::trim(one.substr(eq + 1)))) free = std::min(free, *n);
            }
        }
    }
#endif
    return free;
}

Disk real_disk() {
    return Disk{.drive_of = [](const fs::path& p) { return drive_of(p); }, .free_bytes = [](const fs::path& p) { return free_bytes(p); }};
}

std::vector<Short> short_drives(const Needs& needs, const Disk& disk) {
    // Each folder's drive asked once (its nearest existing folder, then Windows'): as shown, and
    // in lower case to compare.
    std::map<fs::path::string_type, std::pair<std::string, std::string>> drives;
    const auto drive = [&](const fs::path& folder) -> const std::pair<std::string, std::string>& {
        const auto k = local::key(folder);
        auto it = drives.find(k);
        if (it == drives.end()) {
            std::string shown = disk.drive_of(folder);
            std::string lower = util::to_lower(shown);
            it = drives.emplace(k, std::pair{std::move(shown), std::move(lower)}).first;
        }
        return it->second;
    };
    struct On {
        std::string shown; // as drive_of first gave it
        fs::path folder;   // one folder there, to ask the free space of
        std::uint64_t need = 0;
        std::uint64_t queued = 0;
        bool partial = false;
    };
    std::vector<std::pair<std::string, On>> on; // by lower-case drive, in the order first needed
    for (const Need& n : needs.picks) {
        const auto& [shown, lower] = drive(n.folder);
        auto it = std::ranges::find(on, lower, &std::pair<std::string, On>::first);
        if (it == on.end()) {
            it = on.insert(on.end(), {lower, On{.shown = shown, .folder = n.folder, .need = 0, .queued = 0, .partial = false}});
        }
        it->second.need += n.bytes;
        it->second.partial = it->second.partial || n.partial;
    }
    for (const Need& q : needs.queued) {
        if (q.bytes == 0) continue;
        const std::string& lower = drive(q.folder).second;
        if (const auto it = std::ranges::find(on, lower, &std::pair<std::string, On>::first); it != on.end()) it->second.queued += q.bytes;
    }
    std::vector<Short> out;
    for (const auto& [d, o] : on) {
        if (o.need == 0) continue;
        const auto free = disk.free_bytes(o.folder);
        if (!free || fits(o.need, o.queued, *free)) continue;
        out.push_back(Short{.drive = o.shown, .need = o.need, .queued = o.queued, .free = *free, .partial = o.partial});
    }
    return out;
}

std::uint64_t still_needed(const fs::path& target, std::string_view remote_path, std::uint64_t size) {
    if (const auto partial = fetch::saved_progress(target, remote_path); partial && partial->second == size) {
        return size > partial->first ? size - partial->first : 0;
    }
    std::error_code ec;
    if (fs::is_regular_file(target, ec) && fs::file_size(target, ec) == size && !ec) return 0;
    return size;
}

std::string shortage(const std::string& drive, std::uint64_t needed, std::uint64_t free) {
    return std::format("not enough free space on {} ({} needed, {} free)", drive, util::format_size(needed),
                       util::format_size(free));
}

} // namespace grab::space
