#include "log.hpp"

#include "config.hpp"
#include "ini.hpp"
#include "local_name.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#else
#include <ctime>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace grab::log {

namespace {

// What this process writes with: set by configure, read by every write (copied under the lock,
// so a write never holds it while it waits for the file).
struct State {
    Settings settings;
    std::filesystem::path grab_conf;
    std::string program = "grab";
    std::function<void(const std::string&)> handler;
    std::string error;    // why the last write failed; "" when it worked
    bool failing = false; // said once per run of failures
    // While it fails: when the last try failed (the next one waits retry_pause from then), and the
    // lines not written since, which the first line that works again counts.
    std::chrono::steady_clock::time_point failed_at;
    std::uint64_t dropped = 0;
};
std::mutex state_mutex;
State& state() {
    static State s; // made on first use, not at load (nothing to throw before main)
    return s;
}
std::atomic<std::uint64_t> cap_override{0}; // set_cap; 0: file_cap or GRAB_TEST_LOG_CAP
// After a failed write the next try waits this long (set_retry_pause): a log on a share that is
// away costs the threads that log one timeout in a while, not one for every line.
std::atomic<std::int64_t> retry_pause_ms{30'000};

// The 16 hex digits of the FNV-1a of the lower-cased absolute path (as config_key hashes a
// folder): the mutex's name, the same in both programs for the same file.
std::string path_hash(const std::filesystem::path& file) {
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(file, ec);
    std::uint64_t h = 1469598103934665603ULL;
    for (const char ch : util::to_lower(util::path_to_utf8(absolute))) {
        h = (h ^ static_cast<std::uint64_t>(static_cast<unsigned char>(ch))) * 1099511628211ULL;
    }
    return std::format("{:016x}", h);
}

#ifdef _WIN32
// The longest a line waits for the file's mutex: another writer holds it for one line, or for a
// rotation (a few renames).
constexpr DWORD lock_wait_ms = 2'000;
#else
std::mutex process_mutex; // one process here: the tests' two writers are threads
#endif

// The file's mutex, held while a line is appended, the file rotated or cleared: one writer at a
// time across the window and the commands. An abandoned one (a writer that crashed holding it)
// is taken over.
class FileMutex {
public:
    explicit FileMutex(const std::filesystem::path& file) {
#ifdef _WIN32
        const std::wstring name = L"Local\\grab-log-" + util::to_wide(path_hash(file));
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_ == nullptr) return;
        const DWORD waited = WaitForSingleObject(handle_, lock_wait_ms);
        held_ = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
        if (!held_) {
            CloseHandle(handle_);
            handle_ = nullptr;
        }
#else
        (void)file;
        process_mutex.lock();
        held_ = true;
#endif
    }
    ~FileMutex() {
#ifdef _WIN32
        if (held_) ReleaseMutex(handle_);
        if (handle_ != nullptr) CloseHandle(handle_);
#else
        if (held_) process_mutex.unlock();
#endif
    }
    FileMutex(const FileMutex&) = delete;
    FileMutex& operator=(const FileMutex&) = delete;
    [[nodiscard]] bool held() const { return held_; }

private:
#ifdef _WIN32
    HANDLE handle_ = nullptr;
#endif
    bool held_ = false;
};

#ifdef _WIN32
std::string last_error() { return util::error_message(GetLastError()); }
#else
std::string last_error() { return util::error_message(static_cast<unsigned long>(errno)); }
#endif

// Appends `line` to `file` in one write (FILE_APPEND_DATA: at the end, wherever that is by then),
// making its folder; the file is shared for reading, writing and deleting, so the other program
// can append, rotate or clear it between two lines.
std::expected<void, std::string> append(const std::filesystem::path& file, std::string_view line) {
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) return util::failf("can't make {}: {}", util::path_to_utf8(file.parent_path()), ec.message());
#ifdef _WIN32
    const HANDLE h = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return util::failf("can't open {}: {}", util::path_to_utf8(file), last_error());
    DWORD written = 0;
    const bool ok = WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) && written == line.size();
    const std::string why = ok ? std::string() : last_error();
    CloseHandle(h);
    if (!ok) return util::failf("can't write {}: {}", util::path_to_utf8(file), why);
    return {};
#else
    const int fd = ::open(file.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return util::failf("can't open {}: {}", util::path_to_utf8(file), last_error());
    const ssize_t n = ::write(fd, line.data(), line.size());
    const std::string why = n == static_cast<ssize_t>(line.size()) ? std::string() : last_error();
    ::close(fd);
    if (!why.empty()) return util::failf("can't write {}: {}", util::path_to_utf8(file), why);
    return {};
#endif
}

// Whether `p` is a file: not a folder of that name, nor a link to anything.
bool is_file(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::symlink_status(p, ec));
}

// Whether anything at all has the name `p`.
bool taken(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::symlink_status(p, ec));
}

// How many older files rotation has made beside `file`: its .1, .2, ... counted until the first
// number that isn't there. Only these are grab's: a file with another number in that place (a
// dated copy grab.20261130.log, a .7 past a gap) is somebody else's and is never touched, and
// nothing here reads the folder.
int older_run(const std::filesystem::path& file) {
    int n = 0;
    while (is_file(rotated(file, n + 1))) ++n;
    return n;
}

// Whether `file` can be renamed or deleted now: not while another program holds it open without
// sharing that (a viewer following the log). Asked before a rotation touches the older files.
bool can_move(const std::filesystem::path& file) {
#ifdef _WIN32
    const HANDLE h = CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
#else
    (void)file;
#endif
    return true;
}

// `file` becomes its .1, the older ones (older_run) move up one, and with `keep` of them the rest
// go (0: none stays and the file is simply dropped; -1: every one stays). Under the file's mutex.
// A step that fails ends the rotation there with no file lost: the lines go on into `file`, and
// the next line past the cap tries again (a gap this leaves in the numbers closes then).
void rotate(const std::filesystem::path& file, int keep) {
    if (!can_move(file)) return;
    std::error_code ec;
    const int run = older_run(file);
    // Those at and past the number kept (a larger keep before, or this rotation's last).
    if (keep != unlimited_keep) {
        for (int k = run; k >= std::max(keep, 1); --k) {
            if (!std::filesystem::remove(rotated(file, k), ec)) return;
        }
    }
    if (keep == 0) {
        std::filesystem::remove(file, ec);
        return;
    }
    // Top down, and never onto a name that is taken (a folder called grab.3.log).
    const int top = keep == unlimited_keep ? run : std::min(run, keep - 1);
    for (int k = top; k >= 1; --k) {
        if (taken(rotated(file, k + 1))) return;
        std::filesystem::rename(rotated(file, k), rotated(file, k + 1), ec);
        if (ec) return;
    }
    if (taken(rotated(file, 1))) return;
    std::filesystem::rename(file, rotated(file, 1), ec);
}

// A write that failed: keeps the error for status(), counts the line as not written, starts the
// pause before the next try, and tells the handler once per run of failures. Never called while
// the file's mutex is held (the handler prints, or posts to the window).
void report(const std::string& why) {
    std::function<void(const std::string&)> handler;
    {
        const std::scoped_lock lock(state_mutex);
        state().error = why;
        state().failed_at = std::chrono::steady_clock::now();
        ++state().dropped;
        if (state().failing) return;
        state().failing = true;
        handler = state().handler;
    }
    if (handler) handler(why);
}

// A write that worked, its line having said of `counted` lines that they weren't written: after
// a failure the handler is told that the log works again (an empty why).
void worked(std::uint64_t counted) {
    std::function<void(const std::string&)> handler;
    {
        const std::scoped_lock lock(state_mutex);
        state().error.clear();
        state().dropped -= std::min(state().dropped, counted);
        if (!state().failing) return;
        state().failing = false;
        handler = state().handler;
    }
    if (handler) handler({});
}

// What a failure inside the log itself says (no memory, a path that can't be said): to the
// handler like any other, and nothing at all when even that throws.
void report_thrown(const char* what) noexcept {
    try {
        report(what);
    } catch (...) { // the log never ends what grab was doing
        return;
    }
}

// The same for a function that answers with an error: the words when there is memory for them.
std::unexpected<std::string> thrown(const char* what) noexcept {
    try {
        return std::unexpected(std::string(what));
    } catch (...) {
        return std::unexpected(std::string());
    }
}

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

#ifdef _WIN32
std::string pid_text() { return std::to_string(GetCurrentProcessId()); }
#else
std::string pid_text() { return std::to_string(getpid()); }
#endif

} // namespace

Settings settings_of(const GrabDefaults& defaults) {
    return Settings{.on = defaults.log,
                    .file = defaults.log_file.value_or(std::filesystem::path{}),
                    .keep = defaults.log_keep.value_or(default_keep)};
}

std::filesystem::path default_file(const std::filesystem::path& grab_conf) {
    auto dir = util::local_data_home() / "grab" / "logs";
    if (const auto own = config_folder_name(grab_conf)) dir /= util::path_from_utf8(*own);
    return dir / "grab.log";
}

std::filesystem::path file_for(const Settings& settings, const std::filesystem::path& grab_conf) {
    return settings.file.empty() ? default_file(grab_conf) : settings.file;
}

std::filesystem::path rotated(const std::filesystem::path& file, int k) {
    // The name's parts as they are, with no conversion on the way (a name Windows allows needn't
    // be UTF-16 that converts).
    std::filesystem::path name = file.stem();
    name += ".";
    name += std::to_string(k);
    name += file.extension();
    return file.parent_path() / name;
}

std::vector<std::filesystem::path> own_files(const std::filesystem::path& file) {
    std::vector<std::filesystem::path> out;
    if (is_file(file)) out.push_back(file);
    const int run = older_run(file);
    for (int k = 1; k <= run; ++k) out.push_back(rotated(file, k));
    return out;
}

std::string escape(std::string_view field) {
    std::string out;
    out.reserve(field.size());
    for (const char c : field) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default:
            if (const auto b = static_cast<unsigned char>(c); b < 0x20 || b == 0x7f) out += std::format("\\x{:02x}", b);
            else out += c;
        }
    }
    // Then what is past ASCII: the controls there shown, and a byte that isn't UTF-8 as \xNN (after
    // the pass above, so that backslash stays one).
    return local::log_visible(out);
}

std::string time_text(std::int64_t unix_ms) {
    const std::int64_t secs = unix_ms >= 0 ? unix_ms / 1000 : (unix_ms - 999) / 1000;
    const int ms = static_cast<int>(unix_ms - secs * 1000);
#ifdef _WIN32
    // The local time and the offset Windows applies to this instant (its zone and DST as now).
    ULARGE_INTEGER utc;
    utc.QuadPart = static_cast<std::uint64_t>(secs + 11644473600LL) * 10'000'000ULL;
    FILETIME ft{.dwLowDateTime = utc.LowPart, .dwHighDateTime = utc.HighPart};
    FILETIME local{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return std::format("{}.{:03}", secs, ms);
    ULARGE_INTEGER l;
    l.LowPart = local.dwLowDateTime;
    l.HighPart = local.dwHighDateTime;
    const auto offset_min = static_cast<std::int64_t>((static_cast<std::int64_t>(l.QuadPart) - static_cast<std::int64_t>(utc.QuadPart)) /
                                                      600'000'000LL);
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} {}{:02}:{:02}", st.wYear, st.wMonth, st.wDay, st.wHour,
                       st.wMinute, st.wSecond, ms, offset_min < 0 ? '-' : '+', std::abs(offset_min) / 60,
                       std::abs(offset_min) % 60);
#else
    const std::time_t t = secs;
    std::tm tm{};
    localtime_r(&t, &tm);
    const long offset_min = tm.tm_gmtoff / 60;
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} {}{:02}:{:02}", tm.tm_year + 1900, tm.tm_mon + 1,
                       tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ms, offset_min < 0 ? '-' : '+',
                       std::abs(offset_min) / 60, std::abs(offset_min) % 60);
#endif
}

void set_program(std::string_view tag) {
    const std::scoped_lock lock(state_mutex);
    state().program = std::string(tag);
}

void configure(const Settings& settings, const std::filesystem::path& grab_conf) {
    const std::scoped_lock lock(state_mutex);
    const bool same_file = file_for(state().settings, state().grab_conf) == file_for(settings, grab_conf);
    state().settings = settings;
    state().grab_conf = grab_conf;
    if (!same_file || !settings.on) {
        state().error.clear();
        state().failing = false; // a failure is said again for another file
        state().dropped = 0;
    }
}

void apply(const std::filesystem::path& grab_conf) {
    Settings s;
    if (auto doc = ini::parse_file(grab_conf)) {
        if (auto cfg = parse_grab_config(*doc)) s = settings_of(cfg->defaults);
    }
    configure(s, grab_conf);
}

Settings settings() {
    const std::scoped_lock lock(state_mutex);
    return state().settings;
}

bool on() {
    const std::scoped_lock lock(state_mutex);
    return state().settings.on;
}

std::filesystem::path file() {
    const std::scoped_lock lock(state_mutex);
    return file_for(state().settings, state().grab_conf);
}

Status status() noexcept {
    Status out;
    try {
        {
            const std::scoped_lock lock(state_mutex);
            out.path = file_for(state().settings, state().grab_conf);
            out.error = state().error;
        }
        // Not while it fails: a file on a share that is away would make every look wait for it.
        if (!out.error.empty()) return out;
        std::error_code ec;
        const auto size = std::filesystem::file_size(out.path, ec);
        out.bytes = ec ? 0 : size;
    } catch (...) { // no memory: the status as far as it got
        out.bytes = 0;
    }
    return out;
}

void on_failure(std::function<void(const std::string& why)> handler) {
    const std::scoped_lock lock(state_mutex);
    state().handler = std::move(handler);
}

namespace {

// write(), which catches what this throws.
void write_line(std::string_view event, const std::vector<std::string>& fields) {
    Settings s;
    std::filesystem::path target;
    std::string head;
    std::uint64_t dropped = 0;
    {
        const std::scoped_lock lock(state_mutex);
        if (!state().settings.on) return;
        // After a failure the lines are dropped until the pause is over; then one tries again.
        if (state().failing &&
            std::chrono::steady_clock::now() - state().failed_at < std::chrono::milliseconds(retry_pause_ms.load())) {
            ++state().dropped;
            return;
        }
        s = state().settings;
        target = file_for(s, state().grab_conf);
        head = std::format("{}\t{} {}\t", time_text(now_ms()), state().program, pid_text());
        dropped = state().dropped;
    }
    std::string line;
    // The gap, said by the first line after it.
    if (dropped > 0) {
        line = std::format("{}log\t{} line{} not written: the log couldn't be written\n", head, dropped, dropped == 1 ? "" : "s");
    }
    line += head;
    line += escape(event);
    for (const auto& f : fields) {
        line += '\t';
        line += escape(f);
    }
    line += '\n';
    std::string why;
    {
        const FileMutex held(target);
        if (!held.held()) {
            why = "the log's lock couldn't be taken";
        } else {
            // Past the cap this line would cross, the file becomes .1 first; a line alone bigger
            // than the cap still goes into a fresh file.
            std::error_code ec;
            const auto size = std::filesystem::file_size(target, ec);
            if (!ec && size > 0 && size + line.size() > cap()) rotate(target, s.keep);
            if (auto appended = append(target, line); !appended) why = appended.error();
        }
    }
    if (!why.empty()) return report(why);
    worked(dropped);
}

} // namespace

void write(std::string_view event, std::initializer_list<std::string_view> fields) noexcept {
    try {
        std::vector<std::string> copied;
        copied.reserve(fields.size());
        for (const auto f : fields) copied.emplace_back(f);
        write_line(event, copied);
    } catch (const std::exception& e) {
        report_thrown(e.what());
    } catch (...) {
        report_thrown("an unknown error");
    }
}

void write(std::string_view event, const std::vector<std::string>& fields) noexcept {
    try {
        write_line(event, fields);
    } catch (const std::exception& e) {
        report_thrown(e.what());
    } catch (...) {
        report_thrown("an unknown error");
    }
}

std::expected<void, std::string> probe(const std::filesystem::path& file) noexcept {
    try {
        std::error_code ec;
        const bool existed = std::filesystem::exists(file, ec);
        if (existed && !std::filesystem::is_regular_file(file, ec)) {
            return util::failf("{} isn't a file", util::path_to_utf8(file));
        }
        const FileMutex held(file);
        auto appended = append(file, {});
        if (!appended) return util::fail(appended.error());
        if (!existed && std::filesystem::file_size(file, ec) == 0) std::filesystem::remove(file, ec); // made by the probe
        return {};
    } catch (const std::exception& e) {
        return thrown(e.what());
    } catch (...) {
        return thrown("an unknown error");
    }
}

std::expected<int, std::string> clear() noexcept {
    try {
        return clear(file());
    } catch (const std::exception& e) {
        return thrown(e.what());
    } catch (...) {
        return thrown("an unknown error");
    }
}

std::expected<int, std::string> clear(const std::filesystem::path& file) noexcept {
    try {
        const FileMutex held(file);
        if (!held.held()) return util::fail("the log's lock couldn't be taken");
        int deleted = 0;
        std::string first_error;
        for (const auto& p : own_files(file)) {
            std::error_code ec;
            if (std::filesystem::remove(p, ec)) {
                ++deleted;
            } else if (first_error.empty()) {
                first_error = std::format("{}: {}", util::path_to_utf8(p.filename()), ec.message());
            }
        }
        if (!first_error.empty()) return util::fail(first_error);
        return deleted;
    } catch (const std::exception& e) {
        return thrown(e.what());
    } catch (...) {
        return thrown("an unknown error");
    }
}

std::uint64_t cap() {
    if (const auto set = cap_override.load(); set > 0) return set;
    static const std::uint64_t from_env = [] {
        std::uint64_t n = 0;
        if (const auto env = util::getenv_utf8("GRAB_TEST_LOG_CAP")) {
            if (std::from_chars(env->data(), env->data() + env->size(), n).ec != std::errc{}) n = 0;
        }
        return n;
    }();
    return from_env > 0 ? from_env : file_cap;
}

void set_cap(std::uint64_t bytes) { cap_override = bytes; }

void set_retry_pause(std::chrono::milliseconds pause) { retry_pause_ms = pause.count(); }

} // namespace grab::log
