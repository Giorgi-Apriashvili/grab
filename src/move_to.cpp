#include "move_to.hpp"

#include "existing.hpp"
#include "local_name.hpp"
#include "space.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::move_to {

namespace fs = std::filesystem;

namespace {

std::string shown(const fs::path& p) { return util::path_to_utf8(p); }

// The system's words without their last full stop, to go inside a sentence of grab's.
std::string inner(std::string words) {
    while (!words.empty() && (words.back() == '.' || words.back() == ' ')) words.pop_back();
    return words;
}
std::string system_words(unsigned long code) { return inner(util::error_message(code)); }
std::string system_words(const std::error_code& ec) { return inner(ec.message()); }

} // namespace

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

namespace {

// A path as Windows compares it, without a separator at its end.
fs::path::string_type key_of(const fs::path& p) {
    auto k = local::key(p.lexically_normal());
    while (k.size() > 1 && (k.back() == static_cast<fs::path::value_type>('\\') || k.back() == static_cast<fs::path::value_type>('/'))) {
        k.pop_back();
    }
    return k;
}

// Debug builds: GRAB_TEST_MOVE_COPY makes every move a copy (look's same_volume, run's rename).
bool copy_always() {
#ifndef NDEBUG
    const auto v = util::getenv_utf8("GRAB_TEST_MOVE_COPY");
    return v && !v->empty() && *v != "0";
#else
    return false;
#endif
}

#ifdef _WIN32
// The volume a path is on (its serial number), following a link to a folder; nullopt: can't tell.
std::optional<DWORD> volume_of(const fs::path& p) {
    const HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(h, &info);
    CloseHandle(h);
    if (ok == FALSE) return std::nullopt;
    return info.dwVolumeSerialNumber;
}

// What Windows opens at a path, following links: its volume and its number there (FILE_ID_INFO where the
// file system gives it, else the older 64-bit index).
struct Id {
    std::uint64_t volume = 0;
    std::array<unsigned char, 16> file = {};
    bool operator==(const Id&) const = default;
};
std::optional<Id> id_of(const fs::path& p) {
    const HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    std::optional<Id> id;
    FILE_ID_INFO info{};
    if (GetFileInformationByHandleEx(h, FileIdInfo, &info, sizeof(info)) != FALSE) {
        id = Id{.volume = info.VolumeSerialNumber, .file = {}};
        std::ranges::copy(info.FileId.Identifier, id->file.begin());
    } else if (BY_HANDLE_FILE_INFORMATION old{}; GetFileInformationByHandle(h, &old) != FALSE) {
        id = Id{.volume = old.dwVolumeSerialNumber, .file = {}};
        const std::uint64_t index = (std::uint64_t{old.nFileIndexHigh} << 32) | old.nFileIndexLow;
        for (std::size_t k = 0; k < 8; ++k) id->file.at(k) = static_cast<unsigned char>(index >> (8 * k));
    }
    CloseHandle(h);
    return id;
}
#endif

// Whether two paths are one place: by their text as Windows compares names, else by what Windows opens
// there (a subst or mapped drive, a junction, an 8.3 name, a hard link).
bool same_place(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    if (key_of(a) == key_of(b)) return true;
#ifdef _WIN32
    const auto x = id_of(a);
    const auto y = id_of(b);
    return x && y && *x == *y;
#else
    return false;
#endif
}

// A folder's files summed, and whether it holds a link (never followed).
void measure(const fs::path& dir, Look& l) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::none, ec), end; !ec && it != end; it.increment(ec)) {
        l.deepest = std::max(l.deepest, it->path().lexically_relative(dir).native().size() + 1);
        const auto on = what_is(it->path());
        if (on == On::link) {
            l.links = true;
            it.disable_recursion_pending();
        } else if (on == On::file) {
            std::error_code size_ec;
            const auto size = fs::file_size(it->path(), size_ec);
            if (!size_ec) l.bytes += size;
        }
    }
}

// "name (2).ext" for a file, "name (2)" for a folder.
std::string numbered(const std::string& name, int n, bool folder) {
    return folder ? std::format("{} ({})", name, n) : existing::numbered(name, n);
}

// What a copy reports as it goes, and whether it is to stop.
struct Copying {
    const std::function<void(Progress)>* progress = nullptr;
    const std::stop_token* stop = nullptr;
    std::uint64_t before = 0; // the files copied before this one
    std::uint64_t total = 0;
    // Debug builds: GRAB_TEST_MOVE_HOLD's percent and file, once.
    std::optional<std::uint64_t> hold_at;
    fs::path hold_file;
};

void report(Copying& c, std::uint64_t done) {
#ifndef NDEBUG
    if (c.hold_at && done * 100 >= *c.hold_at * c.total) {
        c.hold_at.reset();
        while (!c.stop->stop_requested()) {
            std::error_code ec;
            if (fs::exists(c.hold_file, ec)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
#endif
    if (c.progress != nullptr && *c.progress) (*c.progress)(Progress{.done = std::min(done, c.total), .total = c.total});
}

#ifdef _WIN32
DWORD CALLBACK on_copy(LARGE_INTEGER /*file_size*/, LARGE_INTEGER transferred, LARGE_INTEGER /*stream_size*/,
                       LARGE_INTEGER /*stream_transferred*/, DWORD /*stream*/, DWORD /*reason*/, HANDLE /*source*/,
                       HANDLE /*destination*/, LPVOID data) {
    auto& c = *static_cast<Copying*>(data);
    if (c.stop->stop_requested()) return PROGRESS_CANCEL;
    report(c, c.before + static_cast<std::uint64_t>(transferred.QuadPart));
    return c.stop->stop_requested() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}
#endif

// How one step of a copy or a merge went.
struct Went {
    bool stopped = false;
    bool other_volume = false; // a rename Windows refused across volumes before anything moved
    bool partly = false;       // a merge that failed midway: some of the files are in the target
    std::string why;           // failed: what went wrong, in a sentence's middle
    [[nodiscard]] bool ok() const { return !stopped && !other_volume && why.empty(); }
};

Went fail(std::string why) { return Went{.stopped = false, .other_volume = false, .partly = false, .why = std::move(why)}; }
Went stopped() { return Went{.stopped = true, .other_volume = false, .partly = false, .why = {}}; }
Went other_volume() { return Went{.stopped = false, .other_volume = true, .partly = false, .why = {}}; }

// `src` copied to `dst` (which isn't there), its size checked.
Went copy_file(const fs::path& src, const fs::path& dst, Copying& c) {
    std::error_code ec;
    const auto size = fs::file_size(src, ec);
    if (ec) return fail(std::format("{} can't be read: {}", shown(src), system_words(ec)));
#ifdef _WIN32
    BOOL cancel = FALSE;
    if (CopyFileExW(src.c_str(), dst.c_str(), on_copy, &c, &cancel, COPY_FILE_FAIL_IF_EXISTS) == FALSE) {
        const DWORD e = GetLastError();
        if (e == ERROR_REQUEST_ABORTED || c.stop->stop_requested()) return stopped();
        return fail(std::format("{} couldn't be copied: {}", shown(src), system_words(e)));
    }
#else
    if (c.stop->stop_requested()) return stopped();
    fs::copy_file(src, dst, ec);
    if (ec) return fail(std::format("{} couldn't be copied: {}", shown(src), system_words(ec)));
#endif
    const auto copied = fs::file_size(dst, ec);
    if (ec || copied != size) return fail(std::format("the copy of {} came out at {} bytes, not {}", shown(src), ec ? 0 : copied, size));
    c.before += size;
    report(c, c.before);
    return {};
}

// `from` renamed to `to`; with `replace`, over the file there.
Went rename(const fs::path& from, const fs::path& to, bool replace) {
#ifdef _WIN32
    if (MoveFileExW(from.c_str(), to.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0) == FALSE) {
        const DWORD e = GetLastError();
        if (e == ERROR_NOT_SAME_DEVICE) return other_volume();
        return fail(std::format("{} couldn't be moved: {}", shown(from), system_words(e)));
    }
#else
    std::error_code ec;
    if (!replace && fs::exists(fs::symlink_status(to, ec))) return fail(std::format("{} is there already", shown(to)));
    fs::rename(from, to, ec);
    if (ec == std::errc::cross_device_link) return other_volume();
    if (ec) return fail(std::format("{} couldn't be moved: {}", shown(from), system_words(ec)));
#endif
    return {};
}

// Whether the file `p` can be replaced: its read-only mark cleared (as remove_tree does), and nothing
// holding it open. "" when it can, else why not.
std::string replaceable(const fs::path& p) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(p.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) != 0U) {
        SetFileAttributesW(p.c_str(), attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    }
    const HANDLE h = CreateFileW(p.c_str(), DELETE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return system_words(GetLastError());
    CloseHandle(h);
#else
    (void)p;
#endif
    return {};
}

// A folder's files and folders below it (paths relative to it), as a walk finds them now.
struct Tree {
    std::vector<fs::path> folders; // a folder before the folders inside it
    std::vector<fs::path> files;   // links among them, never followed
    std::string why;               // it can't be read: why
};
Tree walk(const fs::path& dir) {
    Tree t;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::none, ec), end; !ec && it != end; it.increment(ec)) {
        const auto rel = it->path().lexically_relative(dir);
        const auto on = what_is(it->path());
        if (on == On::folder) t.folders.push_back(rel);
        else t.files.push_back(rel);
        if (on == On::link) it.disable_recursion_pending();
    }
    if (ec) t.why = std::format("{} can't be read: {}", shown(dir), system_words(ec));
    return t;
}

// The old place emptied of what was moved out of it: `dir`'s `folders`, the deepest first, and `dir`
// itself, each only once empty. What came into it meanwhile stays: how many files that is.
std::size_t remove_emptied(const fs::path& dir, const std::vector<fs::path>& folders) {
    std::error_code ec;
    for (auto it = folders.rbegin(); it != folders.rend(); ++it) fs::remove(dir / *it, ec);
    fs::remove(dir, ec);
    if (what_is(dir) != On::folder) return 0;
    std::size_t stayed = 0;
    for (const auto& rel : walk(dir).files) stayed += rel.empty() ? 0 : 1;
    return stayed;
}

// The folder `src`'s files moved into the folder `dst` at their places, a file there replaced, the
// folders they need made; nothing else in `dst` is touched. Every file there to be replaced is checked
// first, so nothing moves when one can't be. Then `src`'s folders go once empty (`stayed`: the files
// that came into it meanwhile, which stay).
Went merge(const fs::path& src, const fs::path& dst, std::size_t& stayed) {
    const Tree t = walk(src);
    if (!t.why.empty()) return fail(t.why);
    for (const auto& rel : t.folders) {
        const auto on = what_is(dst / rel);
        if (on != On::folder && on != On::none) return fail(std::format("{} is a file", shown(dst / rel)));
    }
    for (const auto& rel : t.files) {
        const auto there = dst / rel;
        const auto on = what_is(there);
        if (on == On::folder || on == On::link) return fail(std::format("{} is a folder", shown(there)));
        if (on == On::file) {
            if (auto why = replaceable(there); !why.empty()) return fail(std::format("{} can't be replaced: {}", shown(there), why));
        }
    }
    for (const auto& rel : t.folders) {
        if (what_is(dst / rel) == On::folder) continue;
        std::error_code ec;
        fs::create_directory(dst / rel, ec);
        if (ec) return fail(std::format("{} couldn't be made: {}", shown(dst / rel), system_words(ec)));
    }
    std::size_t moved = 0;
    for (const auto& rel : t.files) {
        const Went went = rename(src / rel, dst / rel, true);
        if (went.ok()) {
            ++moved;
            continue;
        }
        if (moved == 0) return went; // nothing moved yet: as if not begun
        return Went{.stopped = false,
                    .other_volume = false,
                    .partly = true,
                    .why = std::format("{} of {} files are in {}; the rest stayed in {}: {}", moved, t.files.size(), shown(dst),
                                       shown(src), went.other_volume ? std::string("the rest is on another drive") : went.why)};
    }
    stayed = remove_emptied(src, t.folders);
    return {};
}

Moved failed(std::string why) { return Moved{.end = End::failed, .to = {}, .why = std::move(why), .partly = false, .left = {}}; }

// Moved, with what stayed in the old place said.
Moved done(const fs::path& to, const fs::path& from, std::size_t stayed, const std::string& why) {
    std::string note;
    if (!why.empty()) note = std::format("Moved, but {} couldn't be removed from its old place: {}.", shown(from.filename()), why);
    else if (stayed > 0) note = std::format("Moved, but {} other file{} stayed in {}.", stayed, stayed == 1 ? "" : "s", shown(from));
    return Moved{.end = End::done, .to = to, .why = std::move(note), .partly = false, .left = {}};
}

} // namespace

Look look(const fs::path& from, const fs::path& folder) {
    Look l;
    l.from = what_is(from);
    std::error_code ec;
    l.folder_there = fs::is_directory(folder, ec);
    // By what Windows opens there, not only by the text (Look's words).
    l.here = same_place(from.parent_path(), folder);
    for (fs::path up = folder; !up.empty(); up = up.parent_path()) {
        if (same_place(up, from)) {
            l.inside = true;
            break;
        }
        if (!up.has_relative_path()) break; // its drive's root
    }
    if (l.from == On::file) {
        const auto size = fs::file_size(from, ec);
        if (!ec) l.bytes = size;
    } else if (l.from == On::folder) {
        measure(from, l);
    }
    l.long_paths = util::long_paths();
    if (l.folder_there) {
        l.at_name = what_is(folder / from.filename());
        l.alias = !l.here && l.at_name != On::none && same_place(folder / from.filename(), from);
        l.free = space::free_bytes(folder);
#ifdef _WIN32
        const auto a = volume_of(from);
        const auto b = volume_of(folder);
        l.same_volume = !a || !b || *a == *b;
#endif
    }
    l.drive = space::drive_of(folder);
    if (copy_always()) l.same_volume = false;
    return l;
}

Plan plan(const fs::path& from, const fs::path& folder, const Look& look, existing::Choice answer, std::string_view token,
          const std::function<bool(const fs::path&)>& taken) {
    Plan p;
    p.bytes = look.bytes;
    const std::string name = util::path_to_utf8(from.filename());
    const auto refuse = [&](std::string why) {
        p.step = Step::refuse;
        p.why = std::move(why);
        return p;
    };
    if (look.from == On::none) return refuse(std::format("Not moved: {} isn't there any more.", name));
    if (look.from == On::link) return refuse(std::format("Not moved: {} is a link to another place.", name));
    if (!look.folder_there) return refuse(std::format("Not moved: {} isn't there.", shown(folder)));
    if (look.here) {
        p.step = Step::here;
        p.to = from;
        return p;
    }
    if (look.inside) return refuse(std::format("Not moved: {} is inside it.", shown(folder)));
    if (look.alias) return refuse(std::format("Not moved: {} in {} is this same file under another name.", name, shown(folder)));
    const bool is_folder = look.from == On::folder;
    p.to = folder / from.filename();
    if (look.at_name != On::none) {
        switch (answer) {
        case existing::Choice::ask:
            p.step = Step::ask;
            return p;
        case existing::Choice::skip:
            p.step = Step::skip;
            p.why = std::format("Not moved: {} is already in {}, and Skip kept that one.", name, shown(folder));
            return p;
        case existing::Choice::keep_both: {
            bool found = false;
            for (int n = 2; n < 1000 && !found; ++n) {
                const auto next = folder / util::path_from_utf8(numbered(name, n, is_folder));
                if (taken && taken(next)) continue;
                p.to = next;
                found = true;
            }
            if (!found) return refuse(std::format("Not moved: {} has no free name like {} left.", shown(folder), name));
            break;
        }
        case existing::Choice::replace:
            if (look.at_name == On::link) return refuse(std::format("Not moved: {} is a link to another place.", shown(p.to)));
            if ((look.at_name == On::folder) != is_folder) {
                return refuse(std::format("Not moved: {} is a {}.", shown(p.to), look.at_name == On::folder ? "folder" : "file"));
            }
            p.replace = true;
            break;
        }
    }
    // Too long for Windows here (long paths off): said now, in plain words, not as "path not found" midway.
    if (auto why = util::too_long(p.to, look.deepest, look.long_paths)) return refuse(std::format("Not moved: {}.", *why));
    p.temp = temp_of(folder, from.filename(), token);
    if (!look.same_volume) {
        if (look.links) return refuse("Not moved: it holds a link, which grab doesn't copy to another drive.");
        if (auto why = util::too_long(p.temp, look.deepest, look.long_paths)) return refuse(std::format("Not moved: {}.", *why));
        if (look.free && look.bytes + reserve > *look.free) {
            return refuse(std::format("Not moved: {}.", space::shortage(look.drive, look.bytes + reserve, *look.free)));
        }
        p.way = Way::copy;
    }
    p.step = Step::move;
    return p;
}

std::string new_token() {
    std::random_device rd;
    return std::format("{:08x}", rd());
}

fs::path temp_of(const fs::path& folder, const fs::path& name, std::string_view token) {
    fs::path temp = folder / name;
    temp += util::path_from_utf8(std::format(".{}.grabmove", token));
    return temp;
}

bool is_temp(const fs::path& temp, const fs::path& folder) {
    const std::string name = util::path_to_utf8(temp.filename());
    return !folder.empty() && key_of(temp.parent_path()) == key_of(folder) && name.size() > 9 && name.ends_with(".grabmove");
}

Moved run(const fs::path& from, const Plan& plan, const std::function<void(Progress)>& progress, const std::stop_token& stop) {
    if (plan.step != Step::move) return failed(plan.why.empty() ? std::string("Not moved.") : plan.why);
    if (stop.stop_requested()) return Moved{.end = End::stopped, .to = {}, .why = {}, .partly = false, .left = {}};
    const bool folder = what_is(from) == On::folder;
    if (plan.way == Way::rename && !copy_always()) {
        std::size_t stayed = 0;
        const Went went = folder && plan.replace ? merge(from, plan.to, stayed) : rename(from, plan.to, plan.replace);
        if (went.ok()) return done(plan.to, from, stayed, {});
        if (went.partly) return Moved{.end = End::failed, .to = {}, .why = std::format("Partly moved: {}.", went.why), .partly = true, .left = {}};
        if (!went.other_volume) return failed(std::format("Not moved: {}.", went.why));
        // Windows says another volume after all: a copy, once it fits.
        const auto free = space::free_bytes(plan.to.parent_path());
        if (free && plan.bytes + reserve > *free) {
            return failed(std::format("Not moved: {}.", space::shortage(space::drive_of(plan.to.parent_path()), plan.bytes + reserve, *free)));
        }
    }
    Copying c{.progress = &progress, .stop = &stop, .before = 0, .total = plan.bytes, .hold_at = std::nullopt, .hold_file = {}};
#ifndef NDEBUG
    if (const auto hold = util::getenv_utf8("GRAB_TEST_MOVE_HOLD")) {
        if (const auto colon = hold->find(':'); colon != std::string::npos) {
            int percent = 0;
            for (const char ch : hold->substr(0, colon)) percent = ch >= '0' && ch <= '9' ? percent * 10 + (ch - '0') : percent;
            c.hold_at = static_cast<std::uint64_t>(std::clamp(percent, 0, 100));
            c.hold_file = util::path_from_utf8(hold->substr(colon + 1));
        }
    }
#endif
    report(c, 0);
    // Into the temp: every file copied and its size checked, or nothing left behind. What was copied is
    // what leaves the old place at the end, and nothing else.
    Went went;
    std::vector<fs::path> copied;
    Tree tree;
    if (!folder) {
        went = copy_file(from, plan.temp, c);
        copied.push_back(from);
    } else {
        tree = walk(from);
        std::error_code ec;
        fs::create_directory(plan.temp, ec);
        if (!tree.why.empty()) went = fail(tree.why);
        else if (ec) went = fail(std::format("{} couldn't be made: {}", shown(plan.temp), system_words(ec)));
        for (std::size_t k = 0; went.ok() && k < tree.folders.size(); ++k) {
            fs::create_directory(plan.temp / tree.folders[k], ec);
            if (ec) went = fail(std::format("{} couldn't be made: {}", shown(plan.temp / tree.folders[k]), system_words(ec)));
        }
        for (std::size_t k = 0; went.ok() && k < tree.files.size(); ++k) {
            const auto& rel = tree.files[k];
            if (what_is(from / rel) == On::link) {
                went = fail(std::format("{} is a link, which grab doesn't copy to another drive", shown(from / rel)));
                break;
            }
            went = copy_file(from / rel, plan.temp / rel, c);
            if (went.ok()) copied.push_back(from / rel);
        }
    }
    if (went.ok() && stop.stop_requested()) went.stopped = true;
    // Into place: renamed (over the file replaced, or merged into the folder there).
    if (went.ok()) {
        std::size_t stayed = 0;
        went = folder && plan.replace ? merge(plan.temp, plan.to, stayed) : rename(plan.temp, plan.to, plan.replace);
        if (went.partly) {
            // The original is whole still: only some of the copies went in.
            went.partly = false;
            went.why = std::format("its copy went in only partly ({})", went.why);
        }
    }
    if (!went.ok()) {
        fs::path left;
        if (auto why = remove_tree(plan.temp); !why.empty()) {
            left = plan.temp;
            if (!went.stopped) went.why += std::format("; its temp copy couldn't be removed: {}", why);
        }
        if (went.stopped) return Moved{.end = End::stopped, .to = {}, .why = {}, .partly = false, .left = left};
        if (went.other_volume) went.why = std::format("{} couldn't be put in place", shown(plan.temp));
        return Moved{.end = End::failed, .to = {}, .why = std::format("Not moved: {}.", went.why), .partly = false, .left = left};
    }
    // Only now does the original go: what was copied, then its folders once empty. Never when the place
    // it went to is the original itself under another name.
    if (same_place(from, plan.to)) return done(plan.to, from, 0, {});
    std::string why;
    for (const auto& f : copied) {
        if (auto w = remove_tree(f); !w.empty() && why.empty()) why = std::move(w);
    }
    return done(plan.to, from, folder ? remove_emptied(from, tree.folders) : 0, why);
}

} // namespace grab::move_to
