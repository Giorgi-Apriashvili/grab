#include "unpack_write.hpp"

#include "existing.hpp"
#include "local_name.hpp"
#include "sfv.hpp"
#include "space.hpp"
#include "trash.hpp"
#include "unpack.hpp"
#include "unpack_set.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::unpack {

namespace {

namespace fs = std::filesystem;
using Key = fs::path::string_type;

// The work folder's marker (is_work_folder): its file's name, its first line, and the purpose
// DPAPI mixes in.
constexpr std::string_view marker_file = "grab-unpack.marker";
constexpr std::string_view marker_head = "grab unpack work folder 1";
constexpr std::string_view marker_purpose = "grab unpack work folder";
constexpr std::string_view work_suffix = ".grabunpack";
// The clashes a Clashes event lists; the rest are counted.
constexpr std::size_t clashes_listed = 100;
// A file's bytes gathered before each write.
constexpr std::size_t write_block = std::size_t{1} << 20U;

std::string shown(const fs::path& p) {
    return util::path_to_utf8(p);
}

// a + b, or the largest number when that doesn't fit: headers may declare sizes up to 2^64 - 1, and a
// total that wrapped round would pass the bomb rule and the free-space check.
std::uint64_t add(std::uint64_t a, std::uint64_t b) {
    constexpr std::uint64_t most = std::numeric_limits<std::uint64_t>::max();
    return b > most - a ? most : a + b;
}

// The system's words without their last full stop, to go inside a sentence of grab's.
std::string inner(std::string words) {
    while (!words.empty() && (words.back() == '.' || words.back() == ' ')) words.pop_back();
    return words;
}
std::string system_words(unsigned long code) {
    return inner(util::error_message(code));
}
std::string system_words(const std::error_code& ec) {
    return inner(ec.message());
}

// "needs 74.0 MiB, 73.9 MiB free", in bytes when the two would read the same.
std::string need_and_free(std::uint64_t need, std::uint64_t free) {
    const std::string n = util::format_size(need);
    const std::string f = util::format_size(free);
    if (n != f) return std::format("needs {}, {} free", n, f);
    return std::format("needs {} bytes, {} bytes free", need, free);
}

// Why an unpack stops: thrown from the read's sink, and from the steps around it.
struct Stop {
    End end = End::failed;
    std::string message;
    std::string entry;
};

// --- what is on the disk ---

// What a path holds, without following a link.
enum class On {
    none,   // nothing
    file,   // a file (or something there that can't be looked at)
    folder, // a real folder
    link,   // a symbolic link, a junction or a mount point: a name for another place
};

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

// Whether `p` is a link (a junction, a symbolic link, a mount point) to a folder.
bool links_to_folder(const fs::path& p) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(p.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) return false;
    // The attributes are the link's own: whether what it names is a folder too.
    const HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool folder = GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
    CloseHandle(h);
    return folder;
#else
    std::error_code ec;
    return fs::is_directory(p, ec);
#endif
}

// A file's size and modified time (nanoseconds since 1970), or nothing when it isn't a plain file.
struct Stat {
    std::uint64_t size = 0;
    std::int64_t modified = 0;
};
std::optional<Stat> stat_of(const fs::path& p) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec) return std::nullopt;
    const auto written = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    const auto since_1970 = std::chrono::clock_cast<std::chrono::system_clock>(written).time_since_epoch();
    return Stat{.size = size, .modified = std::chrono::duration_cast<std::chrono::nanoseconds>(since_1970).count()};
}

// Removes `p` and everything below it, never following a link: a link (or junction) is removed
// itself. "" when it is gone, else the first error's words.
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

// --- files a Replace moved aside ---

// A Replace moves the file it replaces to the work folder's replaced\N first, and notes its place in
// replaced\N.from (the path as Windows holds it, UTF-16), so that an unpack killed in its move can be
// put right by the next one (or by the parent).
fs::path record_of(const fs::path& aside) {
    fs::path record = aside;
    record += ".from";
    return record;
}

// A file moved aside, and the place it came from.
struct Aside {
    fs::path file;
    fs::path place;
};

bool write_record(const Aside& aside) {
    const auto& wide = aside.place.native();
    std::string bytes(wide.size() * sizeof(wide[0]), '\0');
    std::memcpy(bytes.data(), wide.data(), bytes.size());
    return util::write_new_file(record_of(aside.file), bytes);
}

std::optional<fs::path> read_record(const fs::path& record) {
    const auto bytes = util::read_file(record);
    if (!bytes || bytes->empty() || bytes->size() % sizeof(fs::path::value_type) != 0) return std::nullopt;
    fs::path::string_type wide(bytes->size() / sizeof(fs::path::value_type), 0);
    std::memcpy(wide.data(), bytes->data(), bytes->size());
    return fs::path(wide);
}

// Puts each file a Replace moved aside in the work folder `work` back in its place when that is
// empty. Its place must be below the folder the work folder is in. "" when none is left aside, else
// why one stays: its place holds another file now, or it couldn't be moved.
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

// --- the work folder's marker ---

// The marker's text for a work folder named `name`: a first line, then `name` protected for this
// Windows user (DPAPI), in base64.
std::optional<std::string> marker_text(std::string_view name) {
    const auto sealed = util::protect_for_user(util::path_to_utf8(local::key(util::path_from_utf8(name))), marker_purpose);
    if (!sealed) return std::nullopt;
    return std::format("{}\n{}\n", marker_head, util::base64_encode(*sealed));
}

// --- names ---

// The parts of an entry's name, split on '/' and '\' with empty and "." parts dropped; nullopt when
// the name leaves its folder: absolute ("/x", "\x", and so "\\server\share" and "\\?\C:"), with a
// drive ("C:x", "C:\x"), or with a ".." part. A Windows-made release has none of those.
std::optional<std::vector<std::string>> safe_parts(std::string_view name) {
    if (name.starts_with('/') || name.starts_with('\\')) return std::nullopt;
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (name.size() >= 2 && letter(name[0]) && name[1] == ':') return std::nullopt;
    std::vector<std::string> parts;
    std::size_t from = 0;
    while (from <= name.size()) {
        const auto at = name.find_first_of("/\\", from);
        const std::string_view part = name.substr(from, at == std::string_view::npos ? std::string_view::npos : at - from);
        if (part == "..") return std::nullopt;
        if (!part.empty() && part != ".") parts.emplace_back(part);
        if (at == std::string_view::npos) break;
        from = at + 1;
    }
    return parts;
}

// --- the plan ---

// What becomes of one entry.
enum class Do {
    write,   // written into the work folder, then moved into place
    already, // a file of its name, size and time is there: not written
    skip,    // a clash the answer skipped
    link,    // a link in the archive: not written
    other,   // a device, a pipe or a socket: not written
    nothing, // a name of no parts ("." or "./"): nothing to do
};

struct Planned {
    Entry entry;        // as the headers pass read it
    Do what = Do::write;
    fs::path rel;       // its place below `into` (and below the work folder's files\)
    fs::path to;        // where it goes: into / rel, or a numbered name for Keep both
    bool replace = false; // a different file is there, and the answer was Replace
};

struct Plan {
    std::vector<Planned> entries;
    fs::path into;
    bool own_folder = false;
    std::uint64_t bytes = 0; // the sizes of the files written
    std::size_t files = 0;   // files written
    std::size_t already = 0;
    std::size_t skipped = 0;
    std::size_t links = 0;
    std::size_t other = 0;
    std::vector<Clash> clashes;
};

// A path's last part, in UTF-8.
std::string name_of(const fs::path& p) {
    return util::path_to_utf8(p.filename());
}

bool same_name(std::string_view a, std::string_view b) {
    return local::key(util::path_from_utf8(a)) == local::key(util::path_from_utf8(b));
}

Stop refuse(std::string message, std::string entry = {}) {
    return Stop{.end = End::failed, .message = std::move(message), .entry = std::move(entry)};
}

// Windows' longest name for one file or folder, in UTF-16 units, whatever the path's length.
constexpr std::size_t longest_name = 255;

// Refuses the archive when a part of `rel` (as it will be named on the disk) is longer than Windows
// allows: Windows would say only that the name is wrong, which reads as something being there.
void check_name_lengths(const fs::path& rel, const std::string& entry) {
    for (const auto& part : rel) {
        if (part.native().size() > longest_name) {
            throw refuse(std::format("Not unpacked: {} has a name longer than Windows allows ({} characters).", entry, longest_name), entry);
        }
    }
}

// --- writing one file ---

// A file of the work folder, written as the read hands its data on.
class OutFile {
public:
    OutFile() = default;
    OutFile(const OutFile&) = delete;
    OutFile& operator=(const OutFile&) = delete;
    OutFile(OutFile&&) = delete;
    OutFile& operator=(OutFile&&) = delete;
    ~OutFile() { drop(); }

    [[nodiscard]] bool is_open() const {
#ifdef _WIN32
        return h_ != INVALID_HANDLE_VALUE;
#else
        return f_ != nullptr;
#endif
    }

    // A new file at `p`; "" when it opened.
    std::string open(const fs::path& p) {
        path_ = p;
        buffer_.clear();
        buffer_.reserve(write_block);
#ifdef _WIN32
        h_ = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) return system_words(GetLastError());
#else
        f_ = std::fopen(p.c_str(), "wbx");
        if (f_ == nullptr) return "it couldn't be made";
#endif
        return {};
    }

    // "" when written (or kept for the next write). A block as big as the buffer goes straight out.
    std::string write(std::span<const std::byte> data) {
        if (buffer_.empty() && data.size() >= write_block) return put(data);
        buffer_.insert(buffer_.end(), data.begin(), data.end());
        return buffer_.size() >= write_block ? flush() : std::string();
    }

    // Writes what is left, gives the file `modified` (nanoseconds since 1970) when known, and closes
    // it; "" when all went.
    std::string close(std::optional<std::int64_t> modified) {
        std::string why = flush();
#ifdef _WIN32
        if (why.empty() && modified) {
            constexpr std::int64_t from_1601 = 116'444'736'000'000'000; // 1601 to 1970, in 100 ns steps
            const std::int64_t steps = *modified / 100 + from_1601;
            if (steps > 0) {
                const auto t = static_cast<std::uint64_t>(steps);
                const FILETIME ft{.dwLowDateTime = static_cast<DWORD>(t & 0xFFFFFFFFU), .dwHighDateTime = static_cast<DWORD>(t >> 32U)};
                if (!SetFileTime(h_, nullptr, nullptr, &ft)) why = system_words(GetLastError());
            }
        }
        if (!CloseHandle(h_) && why.empty()) why = system_words(GetLastError());
        h_ = INVALID_HANDLE_VALUE;
#else
        if (std::fclose(f_) != 0 && why.empty()) why = "it couldn't be closed";
        f_ = nullptr;
        if (why.empty() && modified) {
            std::error_code ec;
            const auto at = std::chrono::clock_cast<fs::file_time_type::clock>(
                std::chrono::system_clock::time_point(std::chrono::duration_cast<std::chrono::system_clock::duration>(
                    std::chrono::nanoseconds(*modified))));
            fs::last_write_time(path_, at, ec);
        }
#endif
        return why;
    }

private:
    std::string flush() {
        std::string why = put(buffer_);
        buffer_.clear();
        return why;
    }

    // Writes all of `data` to the file: "" when it went.
    std::string put(std::span<const std::byte> data) {
        std::size_t at = 0;
        while (at < data.size()) {
#ifdef _WIN32
            const auto n = static_cast<DWORD>(std::min<std::size_t>(data.size() - at, write_block));
            DWORD written = 0;
            if (!WriteFile(h_, data.data() + at, n, &written, nullptr) || written == 0) {
                return system_words(GetLastError());
            }
#else
            const std::size_t written = std::fwrite(data.data() + at, 1, data.size() - at, f_);
            if (written == 0) return "it couldn't be written";
#endif
            at += written;
        }
        return {};
    }

    void drop() {
#ifdef _WIN32
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
#else
        if (f_ != nullptr) std::fclose(f_);
        f_ = nullptr;
#endif
    }

    fs::path path_;
    std::vector<std::byte> buffer_;
#ifdef _WIN32
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    std::FILE* f_ = nullptr;
#endif
};

// The work folder while run() owns it: removed when it goes, unless the move took it over.
class WorkFolder {
public:
    explicit WorkFolder(fs::path path) : path_(std::move(path)) {}
    WorkFolder(const WorkFolder&) = delete;
    WorkFolder& operator=(const WorkFolder&) = delete;
    WorkFolder(WorkFolder&&) = delete;
    WorkFolder& operator=(WorkFolder&&) = delete;
    ~WorkFolder() {
        try {
            if (made_) static_cast<void>(remove_tree(path_));
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab: a work folder was left behind\n", stderr);
        }
    }

    [[nodiscard]] const fs::path& path() const { return path_; }
    [[nodiscard]] fs::path files() const { return path_ / "files"; }
    [[nodiscard]] fs::path replaced() const { return path_ / "replaced"; }

    // Makes it, with its marker and files\: "" when it is there.
    std::string make() {
        std::error_code ec;
        if (!fs::create_directory(path_, ec)) {
            return ec ? system_words(ec) : std::string("something of its name is there already");
        }
        made_ = true;
        const auto text = marker_text(util::path_to_utf8(path_.filename()));
        if (!text) return "its marker couldn't be sealed for this user";
        if (!util::write_new_file(path_ / marker_file, *text)) return "its marker couldn't be written";
        fs::create_directory(files(), ec);
        if (ec) return system_words(ec);
        fs::create_directory(replaced(), ec);
        return ec ? system_words(ec) : std::string();
    }

    // Removes it now: "" when it went.
    std::string remove() {
        if (!made_) return {};
        made_ = false;
        return remove_tree(path_);
    }

    // Leaves it where it is: it holds a file that couldn't be put back.
    void keep() { made_ = false; }

private:
    fs::path path_;
    bool made_ = false;
};

// --- the run ---

class Run {
public:
    Run(const Request& request, const Seams& seams) : rq_(request), seams_(seams) {}

    Unpacked go();

private:
    void say(const Event& e) const {
        if (seams_.event) seams_.event(e);
    }
    [[nodiscard]] bool cancelled() const { return seams_.cancel != nullptr && seams_.cancel->load(); }
    [[nodiscard]] std::optional<std::uint64_t> free_bytes() const {
        return seams_.disk.free_bytes ? seams_.disk.free_bytes(target_) : space::free_bytes(target_);
    }
    [[nodiscard]] std::string drive_of(const fs::path& p) const {
        return seams_.disk.drive_of ? seams_.disk.drive_of(p) : space::drive_of(p);
    }
    // Whether the set unpacking to `unpacked` bytes is a bomb (3.6): more than its parts' size times
    // the ratio, and more than the floor.
    [[nodiscard]] bool bomb(std::uint64_t unpacked) const {
        const Limits& limits = seams_.limits;
        constexpr std::uint64_t all = std::numeric_limits<std::uint64_t>::max();
        const std::uint64_t most = limits.ratio != 0 && parts_bytes_ > all / limits.ratio ? all : parts_bytes_ * limits.ratio;
        return unpacked > most && unpacked > limits.floor;
    }
    // A bomb's refusal: "Not unpacked: 1.0 MiB would unpack to 4.2 TiB."
    [[nodiscard]] Stop bomb_stop(std::uint64_t unpacked, std::string entry = {}) const;

    void check_request();
    void find_set();
    void clear_leftover() const;
    void check_sfv();
    std::vector<Entry> read_headers();
    void plan_names(std::vector<Entry> entries);
    void plan_place();
    void check_ways() const;
    void plan_clashes();
    void check_places() const;
    void check_bomb(const std::vector<Entry>& entries) const;
    void check_room() const;
    void write_all(WorkFolder& work);
    void move_into_place(WorkFolder& work);
    void archives_fate(Unpacked& out);
    [[nodiscard]] std::string done_words(const Unpacked& out, const std::string& kept_why) const;

    // Progress, a few times a second at most, and always its last (once).
    void progress(Stage stage, std::uint64_t done, std::uint64_t total) {
        const auto now = std::chrono::steady_clock::now();
        const Progress p{.stage = stage, .done = done, .total = total};
        const bool same = said_ && said_->stage == stage && said_->done == done && said_->total == total;
        const bool last = done >= total && !same;
        if (!last && last_progress_ && now - *last_progress_ < seams_.limits.progress_every) return;
        last_progress_ = now;
        said_ = p;
        say(p);
    }
    // The last progress again, at the same pace: the read may have taken every byte while thousands
    // of small files are still being written, and the parent stops a child that says nothing.
    void keep_alive() {
        if (said_) progress(said_->stage, said_->done, said_->total);
    }

    const Request& rq_;
    const Seams& seams_;
    fs::path target_;                // the request's target, without a last separator
    fs::path folder_;                // the parts' folder
    std::vector<std::string> names_; // the parts' names, in order
    std::string base_;               // the set's base name
    std::uint64_t parts_bytes_ = 0;  // the parts' sizes added up
    bool sfv_passed_ = false;
    std::vector<std::optional<sfv::Parsed>> sfv_; // each .sfv of the request, when it could be read
    std::vector<std::string> damaged_;
    std::vector<std::string> missing_;
    std::string no_end_;                  // the data pass's Result::no_end
    Plan plan_;
    fs::path work_path_;
    std::vector<Placed> placed_;
    std::optional<std::chrono::steady_clock::time_point> last_progress_;
    std::optional<Progress> said_; // the last Progress said
};

Stop Run::bomb_stop(std::uint64_t unpacked, std::string entry) const {
    return refuse(std::format("Not unpacked: {} would unpack to {}.", util::format_size(parts_bytes_), util::format_size(unpacked)),
                  std::move(entry));
}

void Run::check_request() {
    if (rq_.parts.empty()) throw refuse("Unpack failed: the request names no parts.");
    if (!rq_.target.is_absolute()) throw refuse("Unpack failed: the folder to unpack into isn't a full path.");
    target_ = rq_.target.lexically_normal();
    if (!target_.has_filename() && target_.has_relative_path()) target_ = target_.parent_path();
    // The target itself may be a link to a folder (a Downloads folder moved by a junction, a drive
    // mounted as a folder): the user chose it. Links below it are refused (check_ways).
    switch (what_is(target_)) {
    case On::folder: break;
    case On::link:
        if (links_to_folder(target_)) break;
        throw refuse(std::format("Unpack failed: the folder to unpack into is a link to a place that isn't there: {}.", shown(target_)));
    case On::none:
    case On::file: throw refuse(std::format("Unpack failed: the folder to unpack into isn't there: {}.", shown(target_)));
    }
    const fs::path folder = rq_.parts.front().path.parent_path();
    const auto in_folder = [&](const Source& s) {
        return s.path.is_absolute() && s.path.has_filename() && local::key(s.path.parent_path()) == local::key(folder);
    };
    if (!std::ranges::all_of(rq_.parts, in_folder) || !std::ranges::all_of(rq_.sfv, in_folder)) {
        throw refuse("Unpack failed: the set's parts and its .sfv must be full paths in one folder.");
    }
}

void Run::find_set() {
    folder_ = rq_.parts.front().path.parent_path();
    std::vector<unpack_set::Listed> listed;
    for (const auto& p : rq_.parts) {
        names_.push_back(name_of(p.path));
        listed.push_back(unpack_set::Listed{.path = names_.back(), .sfv_names = {}});
        std::error_code ec;
        const auto size = fs::file_size(p.path, ec);
        if (!ec) parts_bytes_ += size;
    }
    for (const auto& s : rq_.sfv) {
        auto loaded = sfv::load(s.path);
        std::vector<std::string> names;
        if (loaded) {
            for (const auto& line : loaded->lines) names.push_back(line.name);
            sfv_.emplace_back(std::move(*loaded));
        } else {
            sfv_.emplace_back(std::nullopt);
        }
        listed.push_back(unpack_set::Listed{.path = name_of(s.path), .sfv_names = std::move(names)});
    }
    // The folder's other files too: a part the request left out (show.z01 beside show.zip, show.r00
    // beside show.rar) makes the set the folder holds another than the one given.
    std::set<Key> given;
    for (const auto& l : listed) given.insert(local::key(util::path_from_utf8(l.path)));
    std::error_code ec;
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        if (what_is(it->path()) != On::file) continue;
        if (given.insert(local::key(it->path().filename())).second) {
            listed.push_back(unpack_set::Listed{.path = name_of(it->path()), .sfv_names = {}});
        }
    }
    const auto sets = unpack_set::find(listed);
    const auto it = std::ranges::find_if(sets, [&](const unpack_set::Set& set) {
        return std::ranges::any_of(set.parts, [&](const unpack_set::Part& p) { return p.on_disk && same_name(p.name, names_.front()); });
    });
    if (it == sets.end()) throw refuse(std::format("Unpack failed: {} isn't a part of an archive set grab unpacks.", names_.front()));
    base_ = it->base;
    for (const auto& part : it->parts) {
        if (!part.on_disk) missing_.push_back(part.name);
    }
    if (const auto why = unpack_set::problem(*it); !why.empty()) {
        const bool split_zip = it->naming == unpack_set::Naming::split_zip;
        throw Stop{.end = split_zip ? End::cannot : End::failed,
                   .message = split_zip ? "Can't unpack: split zip archives (.z01) aren't supported. Unpack it with 7-Zip or WinRAR."
                                        : std::format("Unpack failed: {}.", why),
                   .entry = {}};
    }
    // The parts given are exactly the set's, in its order.
    const bool same = it->parts.size() == names_.size() &&
                      std::ranges::equal(it->parts, names_, [](const unpack_set::Part& p, const std::string& n) { return same_name(p.name, n); });
    if (!same) throw refuse("Unpack failed: the parts given aren't one archive set in its order.");
}

void Run::clear_leftover() const {
    switch (what_is(work_path_)) {
    case On::none: return;
    case On::folder:
        if (is_work_folder(work_path_)) {
            // An unpack killed in its move may have left a file a Replace moved aside: back in its
            // place first, never removed with the folder.
            if (const auto why = put_back_asides(work_path_); !why.empty()) {
                throw refuse(std::format("Not unpacked: grab's work folder from an earlier unpack holds a file of yours: {}. Move it where you want it, then unpack again.", why));
            }
            if (const auto why = remove_tree(work_path_); !why.empty()) {
                throw refuse(std::format("Unpack failed: grab's work folder from an earlier unpack couldn't be removed ({}).", why));
            }
            return;
        }
        break;
    case On::file:
    case On::link: break;
    }
    throw refuse(std::format("Not unpacked: {} is in the way, and it isn't grab's work folder.", shown(work_path_)));
}

void Run::check_sfv() {
    sfv_passed_ = rq_.sfv_passed;
    if (sfv_passed_ || rq_.sfv.empty()) return;
    std::vector<sfv::Line> lines;
    for (const auto& parsed : sfv_) {
        if (parsed) lines.insert(lines.end(), parsed->lines.begin(), parsed->lines.end());
    }
    if (lines.empty()) return;
    std::vector<unpack_set::Part> parts;
    for (const auto& n : names_) parts.push_back(unpack_set::Part{.name = n, .on_disk = true});
    const sfv::Check check = sfv::check(folder_, parts, lines,
                                        sfv::Options{.cancel = seams_.cancel, .progress = [this](std::uint64_t done, std::uint64_t total) {
                                                         progress(Stage::sfv, done, total);
                                                     }});
    if (check.cancelled) throw Stop{.end = End::cancelled, .message = "The unpack was cancelled. Nothing was written.", .entry = {}};
    last_progress_.reset();
    // A part that differs, is missing or can't be read fails the set; one the .sfv doesn't name only
    // leaves it unproven.
    for (const auto& p : check.parts) {
        if (p.state == sfv::State::differs) damaged_.push_back(p.name);
        if (p.state == sfv::State::missing) missing_.push_back(p.name);
    }
    for (const auto& p : check.parts) {
        if (p.state != sfv::State::differs && p.state != sfv::State::missing && p.state != sfv::State::unreadable) continue;
        const sfv::Check one{.parts = {p}, .cancelled = false};
        throw refuse(std::format("Unpack failed: {}.", sfv::problem(one)));
    }
    sfv_passed_ = sfv::passed(check);
}

// Why a read failed, as a whole sentence.
Stop read_stop(const Result& r) {
    switch (r.outcome) {
    case Outcome::clean: break;
    case Outcome::cancelled:
        return Stop{.end = End::cancelled, .message = "The unpack was cancelled. Nothing was written.", .entry = r.entry};
    case Outcome::unsupported:
        return Stop{.end = End::cannot, .message = std::format("Can't unpack: {}. The archives are kept.", r.message), .entry = r.entry};
    case Outcome::damaged: break;
    }
    const std::string_view m = r.message;
    const bool about_parts = m.starts_with("a part ") || m.starts_with("the set's first part") || m.starts_with("it goes on into") ||
                             m.ends_with("yet more parts follow it") || m.starts_with("nothing inside");
    std::string why = about_parts ? std::string(m) : std::format("the archive is damaged ({})", m);
    if (!r.entry.empty()) why += std::format(", in {}", r.entry);
    return refuse(std::format("Unpack failed: {}.", why), r.entry);
}

std::vector<Entry> Run::read_headers() {
    std::vector<Entry> entries;
    const std::size_t most = seams_.limits.entries;
    const Sink sink{.entry =
                        [&](const Entry& e) {
                            if (entries.size() >= most) {
                                throw refuse(std::format("Not unpacked: it holds more than {} entries.", most));
                            }
                            entries.push_back(e);
                        },
                    .data = {},
                    .progress = {}};
    std::vector<fs::path> parts;
    for (const auto& p : rq_.parts) parts.push_back(p.path);
    const Result r = read_set(parts, sink, Options{.pass = Pass::headers, .sfv_passed = sfv_passed_, .cancel = seams_.cancel});
    if (r.outcome != Outcome::clean) throw read_stop(r);
    return entries;
}

void Run::plan_names(std::vector<Entry> entries) {
    // Names first: one that leaves the folder refuses the whole archive, before anything else.
    std::vector<std::optional<std::vector<std::string>>> parts;
    parts.reserve(entries.size());
    for (const auto& e : entries) {
        auto p = safe_parts(e.name);
        if (!p) {
            throw refuse(std::format("Not unpacked: the archive names a file outside its folder ({}). Nothing was written.", e.name), e.name);
        }
        parts.push_back(std::move(p));
    }
    // Every file's place and every folder on the way, as Windows compares names (folder::settle_names'
    // rule): a file whose name an earlier file or any folder has gets the next free number.
    std::vector<fs::path> rels(entries.size());
    std::set<Key> taken;
    std::set<Key> file_names;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto kind = entries[i].kind;
        const auto& names = parts[i];
        if ((kind != Kind::file && kind != Kind::folder) || !names || names->empty()) continue;
        fs::path rel;
        for (const auto& part : *names) rel /= util::path_from_utf8(local::name(part, rq_.mapping));
        rels[i] = rel;
        for (auto up = kind == Kind::folder ? rel : rel.parent_path(); !up.empty(); up = up.parent_path()) taken.insert(local::key(up));
        if (kind == Kind::file) file_names.insert(local::key(rel));
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        Entry& e = entries[i];
        Planned p{.entry = std::move(e), .what = Do::write, .rel = rels[i], .to = {}, .replace = false};
        if (p.entry.kind == Kind::link) {
            p.what = Do::link;
            ++plan_.links;
        } else if (p.entry.kind == Kind::other) {
            p.what = Do::other;
            ++plan_.other;
        } else if (p.rel.empty()) {
            // A folder of no name is the top itself; a file of none ("." or "./") can't be placed, and
            // dropping it would make an unpack that lost a file look whole.
            if (p.entry.kind == Kind::file) throw refuse("Not unpacked: the archive holds a file with no name.", p.entry.name);
            p.what = Do::nothing;
        } else if (p.entry.kind == Kind::file && !taken.insert(local::key(p.rel)).second) {
            const std::string name = util::path_to_utf8(p.rel.filename());
            bool given = false;
            for (int n = 2; n < 1000 && !given; ++n) {
                auto numbered = p.rel.parent_path() / util::path_from_utf8(existing::numbered(name, n));
                const auto k = local::key(numbered);
                if (file_names.contains(k) || !taken.insert(k).second) continue;
                p.rel = std::move(numbered);
                given = true;
            }
            if (!given) throw refuse(std::format("Unpack failed: no free name for {}: other files of the archive have its name on Windows.", p.entry.name), p.entry.name);
        }
        plan_.entries.push_back(std::move(p));
    }
    const bool any_file = std::ranges::any_of(plan_.entries, [](const Planned& p) { return p.entry.kind == Kind::file && p.what == Do::write; });
    if (!any_file) throw refuse("Unpack failed: nothing inside.");
    for (const auto& p : plan_.entries) {
        if (p.what == Do::write) check_name_lengths(p.rel, p.entry.name);
    }
}

void Run::plan_place() {
    // Decision 2: beside the archive, unless a lone one (or one at the top of a Save-to rule's own
    // folder) holds several things at its top.
    std::set<Key> tops;
    for (const auto& p : plan_.entries) {
        if (p.what == Do::write) tops.insert(local::key(*p.rel.begin()));
    }
    const bool lone = rq_.placement != Placement::folder;
    plan_.into = target_;
    if (lone && tops.size() > 1) {
        const std::string name = local::name(base_, rq_.mapping);
        fs::path own = target_ / util::path_from_utf8(name);
        // A file of that name: " (2)" and on. A folder: into it, its files meeting the clash rule.
        for (int n = 2; n < 1000 && what_is(own) != On::none && what_is(own) != On::folder; ++n) {
            if (what_is(own) == On::link) {
                throw refuse(std::format("Not unpacked: {} is a link to another place.", shown(own)));
            }
            own = target_ / util::path_from_utf8(std::format("{} ({})", name, n));
        }
        if (what_is(own) == On::file) throw refuse(std::format("Unpack failed: no free name for the folder {}.", shown(own)));
        check_name_lengths(own.filename(), base_);
        plan_.into = own;
        plan_.own_folder = true;
    }
    // The work folder sits beside what is unpacked: an entry of its name at the top would meet it.
    if (!plan_.own_folder) {
        const Key work = local::key(work_path_.filename());
        for (const auto& p : plan_.entries) {
            if (p.what == Do::write && local::key(*p.rel.begin()) == work) {
                throw refuse(std::format("Not unpacked: the archive holds {}, the name of grab's own work folder.", p.entry.name), p.entry.name);
            }
        }
    }
    for (auto& p : plan_.entries) {
        if (p.what == Do::write) p.to = plan_.into / p.rel;
    }
}

void Run::check_ways() const {
    // Every folder on an entry's way below the target that is there already must be a real folder:
    // a link or a junction there would take the files to another place.
    std::set<Key> looked;
    const auto look = [&](const fs::path& folder) {
        if (!looked.insert(local::key(folder)).second) return;
        switch (what_is(folder)) {
        case On::none:
        case On::folder: return;
        case On::link: throw refuse(std::format("Not unpacked: {} is a link to another place.", shown(folder)));
        case On::file: throw refuse(std::format("Not unpacked: {} is a file, where the archive has a folder.", shown(folder)));
        }
    };
    if (plan_.own_folder) look(plan_.into);
    for (const auto& p : plan_.entries) {
        if (p.what != Do::write) continue;
        fs::path at = plan_.into;
        const fs::path way = p.entry.kind == Kind::folder ? p.rel : p.rel.parent_path();
        for (const auto& part : way) {
            at /= part;
            look(at);
        }
    }
}

void Run::check_places() const {
    // Each place once more, as joined and after Keep both named it: below the target (the name
    // rules make it so), and short enough, as is its place in the work folder, before anything is
    // written.
    const bool long_on = seams_.long_paths.value_or(util::long_paths());
    for (const auto& p : plan_.entries) {
        if (p.what != Do::write) continue;
        const fs::path below = p.to.lexically_normal().lexically_relative(target_);
        if (below.empty() || below.is_absolute() || below.has_root_name() || *below.begin() == "..") {
            throw refuse(std::format("Not unpacked: the archive names a file outside its folder ({}). Nothing was written.", p.entry.name),
                         p.entry.name);
        }
        check_name_lengths(below, p.entry.name);
        for (const auto& path : {p.to, fs::path(work_path_ / "files" / p.rel)}) {
            if (auto why = util::too_long(path, 0, long_on)) throw refuse(std::format("Not unpacked: {}.", *why), p.entry.name);
        }
    }
}

void Run::plan_clashes() {
    std::set<Key> own_files; // the set's parts and .sfv: an entry may land on one, but never replace it
    for (const auto& p : rq_.parts) own_files.insert(local::key(p.path));
    for (const auto& p : rq_.sfv) own_files.insert(local::key(p.path));
    std::set<Key> planned;
    for (const auto& p : plan_.entries) {
        if (p.what == Do::write) planned.insert(local::key(p.to));
    }
    for (auto& p : plan_.entries) {
        if (p.what != Do::write || p.entry.kind != Kind::file) continue;
        const On there = what_is(p.to);
        if (there == On::none) continue;
        const auto s = there == On::file ? stat_of(p.to) : std::nullopt;
        // The same size and time (2 s for FAT): already there, as a download's mark_existing takes it.
        constexpr std::int64_t slack = 2'000'000'000;
        if (s && p.entry.size && s->size == *p.entry.size && p.entry.modified &&
            std::max(s->modified, *p.entry.modified) - std::min(s->modified, *p.entry.modified) <= slack) {
            p.what = Do::already;
            ++plan_.already;
            continue;
        }
        const auto seconds = [](std::optional<std::int64_t> ns) {
            return ns ? std::optional<std::int64_t>(*ns / 1'000'000'000) : std::nullopt;
        };
        plan_.clashes.push_back(Clash{.entry = p.entry.name,
                                      .path = p.to,
                                      .size = p.entry.size.value_or(0),
                                      .modified = seconds(p.entry.modified),
                                      .folder = there == On::folder,
                                      .there_size = s ? s->size : 0,
                                      .there_modified = s ? seconds(s->modified) : std::nullopt});
        switch (rq_.existing) {
        case existing::Choice::ask: break;
        case existing::Choice::skip:
            p.what = Do::skip;
            ++plan_.skipped;
            break;
        case existing::Choice::replace:
            if (there == On::folder) {
                throw refuse(std::format("Unpack failed: {} is a folder, so grab won't replace it with a file.", shown(p.to)), p.entry.name);
            }
            if (own_files.contains(local::key(p.to))) {
                throw refuse(std::format("Unpack failed: {} is one of the set's own archives, so grab won't replace it.", shown(p.to)),
                             p.entry.name);
            }
            p.replace = true;
            break;
        case existing::Choice::keep_both: {
            // "name (2).ext": the first number free on the disk and among the files to come.
            const std::string name = util::path_to_utf8(p.to.filename());
            bool given = false;
            for (int n = 2; n < 1000 && !given; ++n) {
                auto numbered = p.to.parent_path() / util::path_from_utf8(existing::numbered(name, n));
                if (what_is(numbered) != On::none || !planned.insert(local::key(numbered)).second) continue;
                p.to = std::move(numbered);
                given = true;
            }
            if (!given) throw refuse(std::format("Unpack failed: no free name beside {}.", shown(p.to)), p.entry.name);
            break;
        }
        }
    }
    if (rq_.existing == existing::Choice::ask && !plan_.clashes.empty()) {
        Clashes listed{.files = {}, .more = 0};
        const std::size_t n = plan_.clashes.size();
        listed.files.assign(plan_.clashes.begin(), plan_.clashes.begin() + static_cast<std::ptrdiff_t>(std::min(n, clashes_listed)));
        listed.more = n - listed.files.size();
        say(listed);
        throw Stop{.end = End::clash,
                   .message = n == 1 ? std::string("1 file from the archive is already there, and it differs.")
                                     : std::format("{} files from the archive are already there, and they differ.", n),
                   .entry = {}};
    }
    for (const auto& p : plan_.entries) {
        if (p.what != Do::write || p.entry.kind != Kind::file) continue;
        ++plan_.files;
        plan_.bytes = add(plan_.bytes, p.entry.size.value_or(0));
    }
}

void Run::check_bomb(const std::vector<Entry>& entries) const {
    // The bomb rule, for the whole set, on the sizes the headers give (3.6), before anything else
    // looks at the entries. A total past 2^64 counts as 2^64 - 1: a bomb.
    std::uint64_t declared = 0;
    for (const auto& e : entries) {
        if (e.kind == Kind::file && e.size) declared = add(declared, *e.size);
    }
    if (bomb(declared)) throw bomb_stop(declared);
}

void Run::check_room() const {
    // The files to write and the reserve, on the target's drive (the work folder is on it too).
    const std::uint64_t need = add(plan_.bytes, seams_.limits.reserve);
    if (const auto free = free_bytes(); free && *free < need) {
        throw refuse(std::format("Not enough space on {} to unpack: {}.", drive_of(target_), need_and_free(need, *free)));
    }
}

void Run::write_all(WorkFolder& work) {
    const fs::path files = work.files();
    std::size_t next = 0;
    const Planned* current = nullptr;
    std::uint64_t written = 0;  // the current entry's bytes so far
    std::uint64_t unsized = 0;  // bytes of entries whose headers give no size, so far
    std::uint64_t looked = 0;   // `unsized` when the free space was last looked at
    std::uint64_t declared = 0; // the sizes the headers give
    for (const auto& p : plan_.entries) declared = add(declared, p.entry.size.value_or(0));
    OutFile out;
    const auto finish = [&] {
        if (!out.is_open()) return;
        if (auto why = out.close(current->entry.modified); !why.empty()) {
            throw refuse(std::format("Unpack failed: {} couldn't be written: {}.", shown(files / current->rel), why), current->entry.name);
        }
    };
    const Sink sink{
        .entry =
            [&](const Entry& e) {
                finish();
                // The data pass reads the entries the headers pass did, in its order.
                if (next >= plan_.entries.size() || plan_.entries[next].entry.name != e.name || plan_.entries[next].entry.kind != e.kind) {
                    throw refuse("Unpack failed: the archive read differently the second time.", e.name);
                }
                current = &plan_.entries[next++];
                written = 0;
                keep_alive();
                if (current->what != Do::write) return;
                std::error_code ec;
                const fs::path at = files / current->rel;
                fs::create_directories(current->entry.kind == Kind::folder ? at : at.parent_path(), ec);
                if (ec) throw refuse(std::format("Unpack failed: {} couldn't be made: {}.", shown(at), system_words(ec)), e.name);
                if (current->entry.kind != Kind::file) return;
                if (auto why = out.open(at); !why.empty()) {
                    throw refuse(std::format("Unpack failed: {} couldn't be made: {}.", shown(at), why), e.name);
                }
            },
        .data =
            [&](std::span<const std::byte> block) {
                if (current == nullptr) return;
                written += block.size();
                // An entry that writes more than it declared is damaged; one that declares nothing is
                // held to the bomb rule and the free space as it grows.
                if (current->entry.size && written > *current->entry.size) {
                    throw refuse(std::format("Unpack failed: the archive is damaged ({} holds more data than its header gives).", current->entry.name),
                                 current->entry.name);
                }
                keep_alive();
                if (!current->entry.size) {
                    unsized += block.size();
                    if (bomb(add(declared, unsized))) throw bomb_stop(add(declared, unsized), current->entry.name);
                    if (unsized - looked >= seams_.limits.space_every) {
                        looked = unsized;
                        if (const auto free = free_bytes(); free && *free < seams_.limits.reserve) {
                            throw refuse(std::format("Not enough space on {} to unpack: {} has no size in its header, and it filled the drive.",
                                                     drive_of(target_), current->entry.name),
                                         current->entry.name);
                        }
                    }
                }
                if (!out.is_open()) return;
                if (auto why = out.write(block); !why.empty()) {
                    throw refuse(std::format("Unpack failed: {} couldn't be written: {}.", shown(files / current->rel), why), current->entry.name);
                }
            },
        .progress = [&](std::uint64_t done, std::uint64_t total) { progress(Stage::unpack, done, total); }};
    std::vector<fs::path> parts;
    for (const auto& p : rq_.parts) parts.push_back(p.path);
    const Result r = read_set(parts, sink, Options{.pass = Pass::data, .sfv_passed = sfv_passed_, .cancel = seams_.cancel});
    if (r.outcome != Outcome::clean) throw read_stop(r);
    finish();
    if (next != plan_.entries.size()) throw refuse("Unpack failed: the archive read differently the second time.");
    no_end_ = r.no_end;
}

void Run::move_into_place(WorkFolder& work) {
    // Folders first, each made one level at a time so a failure can take back those it made.
    struct Moved {
        fs::path from;
        fs::path to;
        fs::path aside; // the file a Replace moved out of the way, in the work folder
    };
    std::vector<fs::path> made;
    std::vector<Moved> moved;
    std::size_t asides = 0;
    // A rename that never replaces what is at `to`: "" when it went, else the system's words.
    const auto rename = [](const fs::path& from, const fs::path& to) -> std::string {
#ifdef _WIN32
        if (MoveFileExW(from.c_str(), to.c_str(), 0)) return {};
        return system_words(GetLastError());
#else
        if (what_is(to) != On::none) return "something is there";
        std::error_code ec;
        fs::rename(from, to, ec);
        return ec ? system_words(ec) : std::string();
#endif
    };
    // A failure takes back what was done, newest first: each new file to the work folder, each
    // replaced one to its place, then the folders made. `half` is the file whose old one was moved
    // aside, but which didn't go in itself. Whatever can't be taken back stays where it is, the work
    // folder (with any old file still in it) too, and the words say where.
    const auto back = [&](const std::string& why, const Moved* half = nullptr) {
        std::vector<std::string> left;
        const auto undo = [&](const Moved& m, bool placed) {
            if (placed) {
                if (auto e = rename(m.to, m.from); !e.empty()) {
                    left.push_back(std::format("the new {} stays in place ({})", shown(m.to), e));
                    if (!m.aside.empty()) left.push_back(std::format("your old one is at {}", shown(m.aside)));
                    return;
                }
            }
            if (m.aside.empty()) return;
            if (auto e = rename(m.aside, m.to); !e.empty()) {
                left.push_back(std::format("your old {} is at {} ({})", shown(m.to), shown(m.aside), e));
            }
        };
        if (half != nullptr) undo(*half, false);
        for (auto it = moved.rbegin(); it != moved.rend(); ++it) undo(*it, true);
        for (auto it = made.rbegin(); it != made.rend(); ++it) {
            std::error_code ec;
            fs::remove(*it, ec); // only an empty folder goes
        }
        if (left.empty()) return refuse(std::format("Unpack failed: {} Nothing was changed.", why));
        work.keep();
        return refuse(std::format("Unpack failed: {} Not everything could be put back: {}.", why, util::join(left, "; ")));
    };
    const auto make_way = [&](const fs::path& folder) {
        // From the target down: each folder there must be a real one; the rest are made.
        fs::path at = target_;
        for (const auto& part : folder.lexically_relative(target_)) {
            if (part == ".") continue;
            at /= part;
            switch (what_is(at)) {
            case On::folder: continue;
            case On::link: throw back(std::format("{} is a link to another place.", shown(at)));
            case On::file: throw back(std::format("{} is a file, where the archive has a folder.", shown(at)));
            case On::none: break;
            }
            std::error_code ec;
            if (!fs::create_directory(at, ec)) {
                throw back(std::format("{} couldn't be made: {}.", shown(at), ec ? system_words(ec) : std::string("something is there")));
            }
            made.push_back(at);
        }
    };
    make_way(plan_.into);
    for (const auto& p : plan_.entries) {
        if (p.what != Do::write) continue;
        if (p.entry.kind == Kind::folder) make_way(p.to);
        else make_way(p.to.parent_path());
    }
    std::uint64_t done = 0;
    for (const auto& p : plan_.entries) {
        if (p.what != Do::write || p.entry.kind != Kind::file) continue;
        Moved m{.from = work.files() / p.rel, .to = p.to, .aside = {}};
        // Replace, only now that every new file is complete and checked: the old one out of the way
        // first (a rename moves a link itself, never what it points to), its place noted so a kill
        // between the two renames leaves it for the next unpack to put back.
        if (p.replace) {
            switch (what_is(p.to)) {
            case On::none: break;
            case On::folder: throw back(std::format("{} is a folder now, so grab won't replace it with a file.", shown(p.to)));
            case On::file:
            case On::link: {
                const fs::path aside = work.replaced() / std::to_string(asides++);
                if (!write_record(Aside{.file = aside, .place = p.to})) throw back(std::format("{} couldn't be replaced: grab couldn't note where it goes back.", shown(p.to)));
                if (auto e = rename(p.to, aside); !e.empty()) throw back(std::format("{} couldn't be replaced: {}.", shown(p.to), e));
                m.aside = aside;
                break;
            }
            }
        }
        if (auto e = rename(m.from, m.to); !e.empty()) throw back(std::format("{} couldn't be moved into place: {}.", shown(p.to), e), &m);
        moved.push_back(std::move(m));
        placed_.push_back(Placed{.path = p.to, .size = p.entry.size.value_or(0)});
        progress(Stage::move, ++done, plan_.files);
    }
}

void Run::archives_fate(Unpacked& out) {
    if (rq_.fate == Fate::keep) return;
    // Which archive files may go: every part grab's own, or none goes (a part your own keeps them
    // all), and an .sfv grab brought whose every name is a part of this set.
    for (std::size_t i = 0; i < rq_.parts.size(); ++i) {
        if (!rq_.parts[i].own) {
            out.message += std::format(" The archives were kept: {} wasn't downloaded by grab.", names_[i]);
            return;
        }
    }
    std::vector<fs::path> going;
    for (const auto& p : rq_.parts) going.push_back(p.path);
    std::size_t sfv_going = 0;
    for (std::size_t i = 0; i < rq_.sfv.size() && i < sfv_.size(); ++i) {
        // An .sfv that names anything but this set's parts, has lines it couldn't read, or couldn't be
        // read itself stays.
        const auto& parsed = sfv_[i];
        const bool all_parts = parsed && !parsed->lines.empty() && parsed->ignored == 0 && std::ranges::all_of(parsed->lines, [&](const sfv::Line& line) {
            return std::ranges::any_of(names_, [&](const std::string& part) { return same_name(part, line.name); });
        });
        if (rq_.sfv[i].own && all_parts) {
            going.push_back(rq_.sfv[i].path);
            ++sfv_going;
        }
    }
    std::vector<trash::Gone> gone;
    try {
        gone = rq_.fate == Fate::remove ? trash::remove(going)
               : seams_.recycle         ? seams_.recycle(going)
                                        : std::vector<trash::Gone>(going.size(), trash::Gone{.stayed = trash::Stayed::no_bin, .why = {}, .bin = {}});
    } catch (const std::exception& e) {
        // The files are in place: a Recycle Bin that couldn't be asked (its thread couldn't start)
        // keeps the archives.
        gone.assign(going.size(), trash::Gone{.stayed = trash::Stayed::failed, .why = std::format("the Recycle Bin couldn't be asked ({})", e.what()), .bin = {}});
    }
    std::string first_why;
    const std::string drive = drive_of(going.front());
    for (std::size_t i = 0; i < going.size(); ++i) {
        const trash::Gone g = i < gone.size() ? gone[i] : trash::Gone{.stayed = trash::Stayed::failed, .why = "it wasn't asked about", .bin = {}};
        if (g.stayed == trash::Stayed::no) {
            ++out.removed;
            const bool in_bin = rq_.fate == Fate::recycle && g.why.empty();
            say(Archive{.path = going[i], .gone = in_bin ? Gone::recycled : Gone::deleted, .why = g.why});
            continue;
        }
        ++out.kept;
        const std::string why = trash::stayed_words(g, drive);
        if (first_why.empty()) first_why = std::format("{}: {}", name_of(going[i]), why);
        say(Archive{.path = going[i], .gone = Gone::kept, .why = why});
    }
    const std::size_t parts = rq_.parts.size();
    const std::string what = sfv_going > 0 ? std::format("{} and the .sfv", parts == 1 ? "The archive" : std::format("The {} archives", parts))
                                           : (parts == 1 ? std::string("The archive") : std::format("The {} archives", parts));
    if (out.kept == 0) {
        out.message += std::format(" {} {}.", what, rq_.fate == Fate::recycle ? "went to the Recycle Bin" : going.size() == 1 ? "was deleted" : "were deleted");
    } else if (out.removed == 0) {
        // Every file stayed for the same reason when the bin can't take them; say it once.
        const bool bin = rq_.fate == Fate::recycle && std::ranges::all_of(gone, [](const trash::Gone& g) {
                             return g.stayed == trash::Stayed::no_bin || g.stayed == trash::Stayed::too_big;
                         });
        if (bin && !gone.empty()) {
            out.message += gone.front().stayed == trash::Stayed::no_bin ? std::format(" The archives were kept: {} has no Recycle Bin.", drive)
                                                                        : std::format(" The archives were kept: they don't fit in {}'s Recycle Bin.", drive);
        } else {
            out.message += std::format(" The archives were kept: {}.", first_why);
        }
    } else {
        out.message += std::format(" {} of the {} archive files {}; {} stayed ({}).", out.removed, going.size(),
                                   rq_.fate == Fate::recycle ? "went to the Recycle Bin" : "were deleted", out.kept, first_why);
    }
}

std::string Run::done_words(const Unpacked& out, const std::string& kept_why) const {
    const std::size_t parts = rq_.parts.size();
    std::string words = std::format("Unpacked {} ({}{}{}): {} {}, {}, into {}.", base_, parts, parts == 1 ? " part" : " parts",
                                    sfv_passed_ ? ", checked against its .sfv" : "", out.files, out.files == 1 ? "file" : "files",
                                    util::format_size(out.bytes), shown(out.into));
    if (!kept_why.empty()) words += " " + kept_why;
    return words;
}

Unpacked Run::go() {
    Unpacked out{.end = End::failed,
                 .message = {},
                 .good = false,
                 .entry = {},
                 .files = 0,
                 .bytes = 0,
                 .into = {},
                 .single = {},
                 .already = 0,
                 .skipped = 0,
                 .links = 0,
                 .other = 0,
                 .removed = 0,
                 .kept = 0,
                 .damaged = {},
                 .missing = {}};
    const auto stopped = [&](Stop stop) {
        out.end = stop.end;
        out.message = std::move(stop.message);
        out.entry = std::move(stop.entry);
        out.damaged = damaged_;
        out.missing = missing_;
        out.already = plan_.already;
        out.skipped = plan_.skipped;
        out.links = plan_.links;
        out.other = plan_.other;
        return out;
    };
    try {
        check_request();
        find_set();
        work_path_ = work_folder(target_, base_, rq_.mapping);
        clear_leftover();
        check_sfv();
        if (cancelled()) throw Stop{.end = End::cancelled, .message = "The unpack was cancelled. Nothing was written.", .entry = {}};
        auto entries = read_headers();
        check_bomb(entries);
        plan_names(std::move(entries));
        plan_place();
        check_ways();
        plan_clashes();
        check_places();
        check_room();
        say(Headers{.entries = plan_.entries.size(),
                    .files = static_cast<std::size_t>(std::ranges::count_if(plan_.entries, [](const Planned& p) { return p.entry.kind == Kind::file; })),
                    .folders = static_cast<std::size_t>(std::ranges::count_if(plan_.entries, [](const Planned& p) { return p.entry.kind == Kind::folder; })),
                    .links = plan_.links,
                    .other = plan_.other,
                    .bytes = plan_.bytes,
                    .into = plan_.into,
                    .own_folder = plan_.own_folder});

        WorkFolder work(work_path_);
        if (auto why = work.make(); !why.empty()) {
            throw refuse(std::format("Unpack failed: grab's work folder {} couldn't be made: {}.", shown(work_path_), why));
        }
        say(Work{.path = work_path_});
        write_all(work);
        if (cancelled()) throw Stop{.end = End::cancelled, .message = "The unpack was cancelled. Nothing was written.", .entry = {}};
        move_into_place(work);
        static_cast<void>(work.remove()); // a work folder that won't go is removed by the next unpack
    } catch (Stop& stop) {
        return stopped(std::move(stop));
    }

    for (const auto& p : placed_) say(p);
    out.end = End::done;
    out.files = placed_.size();
    for (const auto& p : placed_) out.bytes += p.size;
    out.into = plan_.into;
    if (placed_.size() == 1 && plan_.files == 1 && plan_.already == 0 && plan_.skipped == 0) out.single = placed_.front().path;
    out.already = plan_.already;
    out.skipped = plan_.skipped;
    out.links = plan_.links;
    out.other = plan_.other;
    out.damaged = damaged_;
    out.missing = missing_;

    // A good unpack (3.5): the read clean to its end with every part read (read_set saw to both),
    // each file its header's size, at least one file out and every file placed, nothing skipped,
    // and the set's end proven (an end marker, or a passing .sfv).
    std::string kept_why;
    if (!no_end_.empty()) {
        out.message = std::format("Unpacked, but {} has no end marker, so grab can't tell the set is whole. The archives were kept.", no_end_);
        return out;
    }
    const auto count = [](std::size_t n, std::string_view one, std::string_view many) {
        return std::format("{} {}", n, n == 1 ? one : many);
    };
    if (out.already > 0) {
        kept_why = std::format("{} already there, so the archives were kept.", count(out.already, "file was", "files were"));
    } else if (out.skipped > 0) {
        kept_why = std::format("{} skipped, so the archives were kept.", count(out.skipped, "file was", "files were"));
    } else if (out.links > 0 && out.other > 0) {
        kept_why = std::format("{} links and special files were skipped, so the archives were kept.", out.links + out.other);
    } else if (out.links > 0) {
        kept_why = std::format("{} skipped, so the archives were kept.", count(out.links, "link was", "links were"));
    } else if (out.other > 0) {
        kept_why = std::format("{} skipped, so the archives were kept.", count(out.other, "special file was", "special files were"));
    }
    out.good = kept_why.empty() && out.files > 0;
    out.message = done_words(out, kept_why);
    if (out.good) archives_fate(out);
    return out;
}

} // namespace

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

Seams real_seams() {
    return Seams{.disk = space::real_disk(),
                 .recycle = [](std::span<const fs::path> files) { return trash::recycle(files); },
                 .cancel = nullptr,
                 .event = {},
                 .limits = Limits{},
                 .long_paths = std::nullopt};
}

Unpacked run(const Request& request, const Seams& seams) {
    return Run(request, seams).go();
}

fs::path work_folder(const fs::path& target, std::string_view base, const local::Mapping& mapping) {
    return target / util::path_from_utf8(local::name(std::string(base) + std::string(work_suffix), mapping));
}

bool is_work_folder(const fs::path& folder) {
    if (what_is(folder) != On::folder) return false;
    const fs::path marker = folder / marker_file;
    if (what_is(marker) != On::file) return false;
    std::error_code ec;
    constexpr std::uintmax_t most = std::uintmax_t{64} << 10U;
    if (fs::file_size(marker, ec) > most || ec) return false;
    const auto text = util::read_file(marker);
    if (!text) return false;
    const std::string_view t = *text;
    const auto first = t.find('\n');
    if (first == std::string_view::npos || t.substr(0, first) != marker_head) return false;
    const auto sealed = util::base64_decode(util::trim(t.substr(first + 1)));
    if (!sealed) return false;
    const auto name = util::unprotect_for_user(*sealed, marker_purpose);
    return name && *name == util::path_to_utf8(local::key(folder.filename()));
}

std::string remove_work_folder(const fs::path& folder) {
    if (what_is(folder) == On::none) return {};
    if (!is_work_folder(folder)) return std::format("{} isn't grab's work folder", shown(folder));
    if (auto why = put_back_asides(folder); !why.empty()) return why;
    return remove_tree(folder);
}

} // namespace grab::unpack
