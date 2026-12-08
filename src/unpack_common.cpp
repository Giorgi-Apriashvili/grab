#include "unpack_common.hpp"

#include "local_name.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::unpack {

namespace fs = std::filesystem;

namespace common {

namespace {

// The system's words without their last full stop, to go inside a sentence of grab's.
std::string inner(std::string words) {
    while (!words.empty() && (words.back() == '.' || words.back() == ' ')) words.pop_back();
    return words;
}

std::optional<fs::path> read_record(const fs::path& record) {
    const auto bytes = util::read_file(record);
    if (!bytes || bytes->empty() || bytes->size() % sizeof(fs::path::value_type) != 0) return std::nullopt;
    fs::path::string_type wide(bytes->size() / sizeof(fs::path::value_type), 0);
    std::memcpy(wide.data(), bytes->data(), bytes->size());
    return fs::path(wide);
}

} // namespace

std::string shown(const fs::path& p) {
    return util::path_to_utf8(p);
}

std::string system_words(unsigned long code) {
    return inner(util::error_message(code));
}
std::string system_words(const std::error_code& ec) {
    return inner(ec.message());
}

On what_is(const fs::path& p) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(p.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? On::none : On::file;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0U) {
        return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U ? On::folder : On::file;
    }
    // A reparse point: its tag says what kind (a drive's root never is one).
    WIN32_FIND_DATAW data{};
    const HANDLE h = FindFirstFileExW(p.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? On::none : On::file;
    }
    FindClose(h);
    // Only a name surrogate (a link, a junction, a mount point) names another place: OneDrive's
    // placeholders and deduplicated files are reparse points too, but plain files and folders.
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U && IsReparseTagNameSurrogate(data.dwReserved0)) {
        return On::link;
    }
    return (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U ? On::folder : On::file;
#else
    std::error_code ec;
    const auto status = fs::symlink_status(p, ec);
    if (ec || !fs::exists(status)) return On::none;
    if (fs::is_symlink(status)) return On::link;
    return fs::is_directory(status) ? On::folder : On::file;
#endif
}

std::string remove_tree(const fs::path& p) {
    std::error_code ec;
    switch (what_is(p)) {
    case On::none: return {};
    case On::folder: {
        std::vector<fs::path> inside;
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) inside.push_back(it->path());
        if (ec) return std::format("{}: {}", shown(p), system_words(ec));
        std::string first;
        for (const auto& child : inside) {
            if (auto why = remove_tree(child); !why.empty() && first.empty()) first = std::move(why);
        }
        if (!first.empty()) return first;
        break;
    }
    case On::file:
    case On::link: break;
    }
#ifdef _WIN32
    // Not following anything: RemoveDirectoryW and DeleteFileW act on a link itself.
    const DWORD attributes = GetFileAttributesW(p.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) != 0U) {
        SetFileAttributesW(p.c_str(), attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    }
    const bool folder = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
    if (!(folder ? RemoveDirectoryW(p.c_str()) : DeleteFileW(p.c_str()))) {
        return std::format("{}: {}", shown(p), system_words(GetLastError()));
    }
#else
    fs::remove(p, ec);
    if (ec) return std::format("{}: {}", shown(p), system_words(ec));
#endif
    return {};
}

fs::path record_of(const fs::path& aside) {
    fs::path record = aside;
    record += ".from";
    return record;
}

std::string put_back_asides(const fs::path& work) {
    const fs::path replaced = work / "replaced";
    if (what_is(replaced) != On::folder) return {};
    std::vector<fs::path> records;
    std::error_code ec;
    for (fs::directory_iterator it(replaced, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".from") records.push_back(it->path());
    }
    if (ec) return std::format("{} couldn't be read: {}", shown(replaced), system_words(ec));
    const fs::path top = work.parent_path();
    for (const auto& record : records) {
        fs::path aside = record;
        aside.replace_extension();
        if (what_is(aside) == On::none) continue; // put back already, or never moved
        const auto place = read_record(record);
        const fs::path below = place ? place->lexically_normal().lexically_relative(top) : fs::path();
        if (!place || !place->is_absolute() || below.empty() || *below.begin() == ".." || *below.begin() == ".") {
            return std::format("a file a Replace moved aside is at {}, and grab can't tell where it goes back", shown(aside));
        }
        if (what_is(*place) != On::none) {
            return std::format("your old {} is at {}, because another file is in its place now", shown(*place), shown(aside));
        }
#ifdef _WIN32
        if (!MoveFileExW(aside.c_str(), place->c_str(), 0)) {
            return std::format("your old {} is at {}, and it couldn't be put back: {}", shown(*place), shown(aside), system_words(GetLastError()));
        }
#else
        fs::rename(aside, *place, ec);
        if (ec) return std::format("your old {} is at {}, and it couldn't be put back: {}", shown(*place), shown(aside), system_words(ec));
#endif
    }
    return {};
}

} // namespace common

// ---- the names (unpack_write.hpp) ----------------------------------------------------------

std::string_view placement_name(Placement placement) {
    switch (placement) {
    case Placement::folder: return "folder";
    case Placement::lone: return "lone";
    case Placement::rule_folder: return "rule-folder";
    }
    return "folder"; // not reached: every Placement is above
}

std::optional<Placement> parse_placement(std::string_view text) {
    for (const auto p : {Placement::folder, Placement::lone, Placement::rule_folder}) {
        if (text == placement_name(p)) return p;
    }
    return std::nullopt;
}

std::string_view fate_name(Fate fate) {
    switch (fate) {
    case Fate::keep: return "keep";
    case Fate::recycle: return "recycle";
    case Fate::remove: return "delete";
    }
    return "keep"; // not reached: every Fate is above
}

std::optional<Fate> parse_fate(std::string_view text) {
    for (const auto f : {Fate::keep, Fate::recycle, Fate::remove}) {
        if (text == fate_name(f)) return f;
    }
    return std::nullopt;
}

std::string_view stage_name(Stage stage) {
    switch (stage) {
    case Stage::sfv: return "sfv";
    case Stage::unpack: return "unpack";
    case Stage::move: return "move";
    }
    return "unpack"; // not reached: every Stage is above
}

std::optional<Stage> parse_stage(std::string_view text) {
    for (const auto s : {Stage::sfv, Stage::unpack, Stage::move}) {
        if (text == stage_name(s)) return s;
    }
    return std::nullopt;
}

std::string_view gone_name(Gone gone) {
    switch (gone) {
    case Gone::recycled: return "recycled";
    case Gone::deleted: return "deleted";
    case Gone::kept: return "kept";
    }
    return "kept"; // not reached: every Gone is above
}

std::string_view end_name(End end) {
    switch (end) {
    case End::done: return "done";
    case End::failed: return "failed";
    case End::cannot: return "cannot";
    case End::clash: return "clash";
    case End::cancelled: return "cancelled";
    }
    return "failed"; // not reached: every End is above
}

std::optional<End> parse_end(std::string_view text) {
    for (const auto e : {End::done, End::failed, End::cannot, End::clash, End::cancelled}) {
        if (text == end_name(e)) return e;
    }
    return std::nullopt;
}

// ---- the work folder (unpack_write.hpp) -----------------------------------------------------

fs::path work_folder(const fs::path& target, std::string_view base, const local::Mapping& mapping) {
    return target / util::path_from_utf8(local::name(std::string(base) + std::string(common::work_suffix), mapping));
}

bool is_work_folder(const fs::path& folder) {
    if (common::what_is(folder) != common::On::folder) return false;
    const fs::path marker = folder / common::marker_file;
    if (common::what_is(marker) != common::On::file) return false;
    std::error_code ec;
    constexpr std::uintmax_t most = std::uintmax_t{64} << 10U;
    if (fs::file_size(marker, ec) > most || ec) return false;
    const auto text = util::read_file(marker);
    if (!text) return false;
    const std::string_view t = *text;
    const auto first = t.find('\n');
    if (first == std::string_view::npos || t.substr(0, first) != common::marker_head) return false;
    const auto sealed = util::base64_decode(util::trim(t.substr(first + 1)));
    if (!sealed) return false;
    const auto name = util::unprotect_for_user(*sealed, common::marker_purpose);
    return name && *name == util::path_to_utf8(local::key(folder.filename()));
}

std::string remove_work_folder(const fs::path& folder) {
    if (common::what_is(folder) == common::On::none) return {};
    if (!is_work_folder(folder)) return std::format("{} isn't grab's work folder", common::shown(folder));
    if (auto why = common::put_back_asides(folder); !why.empty()) return why;
    return common::remove_tree(folder);
}

} // namespace grab::unpack
