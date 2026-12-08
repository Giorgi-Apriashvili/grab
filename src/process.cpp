#include "process.hpp"

#include "quote.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <utility>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace grab::proc {

#ifdef _WIN32

std::expected<std::filesystem::path, std::string> find_program(std::string_view argv0, bool pathext) {
    namespace fs = std::filesystem;
    if (argv0.empty()) return util::fail("empty command");
    const fs::path given = util::path_from_utf8(argv0);
    // With a folder (or drive) in it: what the configuration says, as CreateProcess would read it.
    if (given.has_parent_path() || given.has_root_name()) return given;

    std::vector<std::wstring> extensions;
    if (given.has_extension()) {
        extensions.emplace_back();
    } else if (pathext) {
        const auto list = util::getenv_utf8("PATHEXT").value_or(".COM;.EXE;.BAT;.CMD");
        for (const auto& e : util::split(list, ';')) {
            if (const auto ext = util::trim(e); ext.starts_with('.')) extensions.push_back(util::to_wide(ext));
        }
        if (extensions.empty()) extensions.emplace_back(L".exe");
    } else {
        extensions.emplace_back(L".exe");
    }

    // Not grab's own folder either: a portable copy may sit in the folder downloads go to. Its
    // own programs (rclone.exe, grab.exe) are always started by their full path.
    std::vector<fs::path> dirs;
    wchar_t buf[MAX_PATH];
    if (const UINT n = GetSystemDirectoryW(buf, MAX_PATH); n > 0 && n < MAX_PATH) dirs.emplace_back(buf);
    if (const UINT n = GetWindowsDirectoryW(buf, MAX_PATH); n > 0 && n < MAX_PATH) dirs.emplace_back(buf);
    for (const auto& entry : util::split(util::getenv_utf8("PATH").value_or(""), ';')) {
        auto dir = util::trim(entry);
        if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') dir = dir.substr(1, dir.size() - 2);
        const fs::path p = util::path_from_utf8(dir);
        if (!dir.empty() && p.is_absolute()) dirs.push_back(p); // ".", "bin": relative to the current folder
    }
    std::error_code ec;
    for (const auto& dir : dirs) {
        for (const auto& ext : extensions) {
            auto candidate = dir / given;
            candidate += ext;
            if (fs::is_regular_file(candidate, ec)) return candidate;
        }
    }
    return util::failf("cannot find {}{} in System32 or PATH", argv0, given.has_extension() ? "" : ".exe");
}

namespace {

// An entry's name: up to its '=', after the first character ("=C:=C:\x" entries, each drive's
// current folder, start with '=').
std::wstring_view name_of(std::wstring_view entry) {
    const auto eq = entry.find(L'=', 1);
    return entry.substr(0, eq == std::wstring_view::npos ? entry.size() : eq);
}

// As Windows compares variable names: ordinally, ignoring case by its own table.
int compare_names(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE);
}

// This process's environment, less what `extra` leaves out or replaces, plus extra.set, as a
// CreateProcess block sorted by name ignoring case, as Windows keeps one.
std::wstring environment_block(const Environment& extra) {
    std::vector<std::wstring> added;
    added.reserve(extra.set.size());
    for (const auto& [name, value] : extra.set) added.push_back(util::to_wide(name + "=" + value));
    std::vector<std::wstring> prefixes;
    prefixes.reserve(extra.without_prefix.size());
    for (const auto& p : extra.without_prefix) prefixes.push_back(util::to_wide(p));

    std::vector<std::wstring> entries;
    if (LPWCH all = GetEnvironmentStringsW(); all != nullptr) {
        for (const wchar_t* p = all; *p != L'\0'; p += std::wcslen(p) + 1) {
            const std::wstring_view entry(p);
            const auto name = name_of(entry);
            const bool replaced = std::ranges::any_of(added, [&](const std::wstring& a) {
                return compare_names(name, name_of(a)) == CSTR_EQUAL;
            });
            const bool left_out = std::ranges::any_of(prefixes, [&](const std::wstring& prefix) {
                return name.size() >= prefix.size() &&
                       compare_names(name.substr(0, prefix.size()), prefix) == CSTR_EQUAL;
            });
            if (!replaced && !left_out) entries.emplace_back(entry);
        }
        FreeEnvironmentStringsW(all);
    }
    entries.insert(entries.end(), std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
    std::ranges::stable_sort(entries, [](const std::wstring& a, const std::wstring& b) {
        return compare_names(name_of(a), name_of(b)) == CSTR_LESS_THAN;
    });

    std::wstring block;
    for (const auto& e : entries) {
        block.append(e);
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

} // namespace

std::wstring environment_without_rclone() {
    std::wstring block;
    LPWCH all = GetEnvironmentStringsW();
    if (all == nullptr) return std::wstring(2, L'\0');
    for (const wchar_t* p = all; *p != L'\0'; p += std::wcslen(p) + 1) {
        const std::wstring_view entry(p);
        if (util::to_lower(util::to_utf8(entry.substr(0, 7))) == "rclone_") continue;
        block.append(entry);
        block.push_back(L'\0');
    }
    FreeEnvironmentStringsW(all);
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

void drop_inherited_server_variables() {
    constexpr std::wstring_view prefix = L"RCLONE_CONFIG_";
    std::vector<std::wstring> names;
    if (LPWCH all = GetEnvironmentStringsW(); all != nullptr) {
        for (const wchar_t* p = all; *p != L'\0'; p += std::wcslen(p) + 1) {
            const auto name = name_of(p);
            if (name.size() > prefix.size() && compare_names(name.substr(0, prefix.size()), prefix) == CSTR_EQUAL) {
                names.emplace_back(name);
            }
        }
        FreeEnvironmentStringsW(all);
    }
    for (const auto& name : names) SetEnvironmentVariableW(name.c_str(), nullptr);
}

namespace {

BOOL WINAPI ignore_ctrl(DWORD type) {
    return (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) ? TRUE : FALSE;
}

// While a console child runs, grab itself ignores Ctrl+C; the child (an editor, the installer)
// receives it, cleans up, and grab reports the child's exit code.
struct CtrlGuard {
    bool active;
    explicit CtrlGuard(bool on = true) : active(on) {
        if (active) SetConsoleCtrlHandler(ignore_ctrl, TRUE);
    }
    ~CtrlGuard() {
        if (active) SetConsoleCtrlHandler(ignore_ctrl, FALSE);
    }
    CtrlGuard(const CtrlGuard&) = delete;
    CtrlGuard& operator=(const CtrlGuard&) = delete;
};

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE v) : h(v) {}
    ~Handle() { close(); }
    void close() {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nullptr;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};


// An inheritable anonymous pipe; the parent's end is made non-inheritable.
struct Pipe {
    Handle read;
    Handle write;
};

std::expected<void, std::string> make_pipe(Pipe& p, bool parent_reads, DWORD size = 0) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&p.read.h, &p.write.h, &sa, size)) {
        return util::failf("cannot create pipe: {}", util::error_message(GetLastError()));
    }
    SetHandleInformation(parent_reads ? p.read.h : p.write.h, HANDLE_FLAG_INHERIT, 0);
    return {};
}

std::expected<Handle*, std::string> open_null(Handle& h) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    h.h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                      OPEN_EXISTING, 0, nullptr);
    if (h.h == INVALID_HANDLE_VALUE) {
        return util::failf("cannot open NUL: {}", util::error_message(GetLastError()));
    }
    return &h;
}

// A running child inside its own Job object: terminating the job ends the child and
// everything it spawned; closing the job handle (kill-on-close) does the same if grab dies.
struct Child {
    Handle job;
    Handle process;
    Handle thread;
    Handle port; // the job's completion port, when a memory limit is set: its messages say it was hit
};

struct StdHandles {
    HANDLE in = nullptr;
    HANDLE out = nullptr;
    HANDLE err = nullptr;
    // True when all three are handles we created: then only they are inherited, which
    // keeps concurrently started children (GUI search + download) from holding each
    // other's pipe ends open.
    bool exclusive = false;
};

// `contain_descendants` false: only the child itself is in the job; programs it starts are
// not, so they outlive it (see RunOptions for run_inherit). The child sees this process's
// environment with `extra` (environment_block). `memory_limit`: RunOptions::memory_limit.
std::expected<void, std::string> launch(std::span<const std::string> argv, const StdHandles& std_h,
                                        bool no_window, Child& child, const Environment& extra,
                                        bool contain_descendants = true,
                                        std::optional<std::uint64_t> memory_limit = std::nullopt) {
    if (argv.empty()) return util::fail("empty command");

    child.job.h = CreateJobObjectW(nullptr, nullptr);
    if (child.job.h == nullptr) {
        return util::failf("cannot create job object: {}", util::error_message(GetLastError()));
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!contain_descendants) limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
    if (memory_limit) {
        // Each process in the job may commit this much. The job's completion port hears when one
        // asked for more (JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT), which memory_hit reads after it ends.
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = static_cast<SIZE_T>(*memory_limit);
        child.port.h = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
        if (child.port.h == nullptr) {
            return util::failf("cannot create a completion port: {}", util::error_message(GetLastError()));
        }
        JOBOBJECT_ASSOCIATE_COMPLETION_PORT port{.CompletionKey = child.job.h, .CompletionPort = child.port.h};
        if (!SetInformationJobObject(child.job.h, JobObjectAssociateCompletionPortInformation, &port, sizeof(port))) {
            return util::failf("cannot watch the job's memory: {}", util::error_message(GetLastError()));
        }
    }
    if (!SetInformationJobObject(child.job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        memory_limit) {
        return util::failf("cannot limit the job's memory: {}", util::error_message(GetLastError()));
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std_h.in;
    si.StartupInfo.hStdOutput = std_h.out;
    si.StartupInfo.hStdError = std_h.err;

    std::vector<char> attr_storage;
    HANDLE inherit_list[3] = {std_h.in, std_h.out, std_h.err};
    DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
    if (no_window) flags |= CREATE_NO_WINDOW;
    if (std_h.exclusive) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attr_storage.resize(size);
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
            return util::failf("cannot set up handle inheritance: {}",
                               util::error_message(GetLastError()));
        }
        // NUL may be passed for two of the three streams; list each handle once.
        std::size_t count = 1;
        if (std_h.out != std_h.in) inherit_list[count++] = std_h.out;
        if (std_h.err != std_h.in && std_h.err != std_h.out) inherit_list[count++] = std_h.err;
        if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       inherit_list, count * sizeof(HANDLE), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(si.lpAttributeList);
            return util::failf("cannot set up handle inheritance: {}",
                               util::error_message(GetLastError()));
        }
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    }

    const auto program = find_program(argv[0]);
    if (!program) {
        if (si.lpAttributeList != nullptr) DeleteProcThreadAttributeList(si.lpAttributeList);
        return util::fail(program.error());
    }
    std::wstring cmdline = util::to_wide(quote::windows_cmdline(argv));
    // The whole environment as it is needs no block of its own.
    const bool inherited = extra.set.empty() && extra.without_prefix.empty();
    std::wstring environment = inherited ? std::wstring() : environment_block(extra);
    PROCESS_INFORMATION pi{};
    // The program by its full path: Windows itself would look in the current folder first.
    const BOOL ok = CreateProcessW(program->c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags,
                                   inherited ? nullptr : environment.data(), nullptr, &si.StartupInfo, &pi);
    const DWORD create_error = GetLastError();
    if (si.lpAttributeList != nullptr) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) {
        return util::failf("cannot start '{}': {}", argv[0], util::error_message(create_error));
    }
    child.process.h = pi.hProcess;
    child.thread.h = pi.hThread;
    AssignProcessToJobObject(child.job.h, pi.hProcess); // before it can start grandchildren
    ResumeThread(pi.hThread);
    return {};
}

int wait_exit(Child& child) {
    WaitForSingleObject(child.process.h, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(child.process.h, &code);
    if (code == 0xC000013AU) return exit_stopped; // STATUS_CONTROL_C_EXIT
    return static_cast<int>(code);
}

// Whether the job's completion port heard that a process of it asked for more memory than its
// limit allows. After the child ended: Windows queues the message when the allocation fails.
bool memory_hit(const Child& child) {
    if (child.port.h == nullptr) return false;
    bool hit = false;
    DWORD message = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED data = nullptr;
    while (GetQueuedCompletionStatus(child.port.h, &message, &key, &data, 0)) {
        if (message == JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT) hit = true;
    }
    return hit;
}

// Reads a pipe to EOF, handing chunks to `sink`.
template <class Sink>
void drain(HANDLE pipe, Sink&& sink) {
    char buf[8192];
    DWORD n = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &n, nullptr) && n > 0) sink(std::string_view(buf, n));
}

} // namespace

std::expected<CaptureResult, std::string> run_capture(std::span<const std::string> argv,
                                                      const RunOptions& opts) {
    Pipe out;
    if (auto r = make_pipe(out, true); !r) return util::fail(r.error());
    Pipe err;
    Pipe in;
    Handle null_in;
    if (opts.input) {
        if (auto r = make_pipe(in, false); !r) return util::fail(r.error());
    }

    StdHandles std_h;
    std_h.out = out.write.h;
    if (opts.detached) {
        if (auto r = make_pipe(err, true); !r) return util::fail(r.error());
        if (!opts.input) {
            if (auto r = open_null(null_in); !r) return util::fail(r.error());
        }
        std_h.in = opts.input ? in.read.h : null_in.h;
        std_h.err = err.write.h;
        std_h.exclusive = true;
    } else {
        std_h.in = opts.input ? in.read.h : GetStdHandle(STD_INPUT_HANDLE);
        std_h.err = GetStdHandle(STD_ERROR_HANDLE);
    }

    CtrlGuard guard(!opts.detached);
    Child child;
    if (auto r = launch(argv, std_h, opts.detached, child, opts.environment, true, opts.memory_limit); !r) {
        return util::fail(r.error());
    }
    out.write.close(); // only the child holds the write ends now
    err.write.close();
    in.read.close();
    std::stop_callback on_stop(opts.stop, [&] { TerminateJobObject(child.job.h, exit_stopped); });

    // Feed stdin from a thread so a child that writes before reading cannot deadlock us.
    std::jthread writer;
    if (opts.input) {
        writer = std::jthread([&] {
            DWORD written = 0;
            const std::string& data = *opts.input;
            if (!data.empty()) {
                WriteFile(in.write.h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
            }
            in.write.close();
        });
    }

    CaptureResult result;
    std::jthread err_reader;
    if (opts.detached) {
        err_reader = std::jthread([&] { drain(err.read.h, [&](std::string_view s) { result.err += s; }); });
    }
    drain(out.read.h, [&](std::string_view s) {
        result.out += s;
        if (opts.on_output) opts.on_output(s);
    });
    if (err_reader.joinable()) err_reader.join();
    if (writer.joinable()) writer.join();
    result.exit_code = wait_exit(child); // a stopped job exits with exit_stopped
    result.memory_limit_hit = memory_hit(child);
    return result;
}

std::expected<int, std::string> run_inherit(std::span<const std::string> argv, bool contain_descendants) {
    const StdHandles std_h{GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                           GetStdHandle(STD_ERROR_HANDLE), false};
    CtrlGuard guard;
    Child child;
    if (auto r = launch(argv, std_h, false, child, Environment{}, contain_descendants); !r) {
        return util::fail(r.error());
    }
    return wait_exit(child);
}

Independent::~Independent() {
    if (handle_ != nullptr) CloseHandle(handle_);
}

Independent& Independent::operator=(Independent&& o) noexcept {
    if (this != &o) {
        if (handle_ != nullptr) CloseHandle(handle_);
        handle_ = std::exchange(o.handle_, nullptr);
    }
    return *this;
}

std::optional<int> Independent::wait(std::chrono::milliseconds timeout) {
    if (handle_ == nullptr) return -1;
    if (WaitForSingleObject(handle_, static_cast<DWORD>(timeout.count())) != WAIT_OBJECT_0) return std::nullopt;
    DWORD code = 0;
    GetExitCodeProcess(handle_, &code);
    return static_cast<int>(code);
}

std::expected<Independent, std::string> start_independent(std::span<const std::string> argv,
                                                         const std::filesystem::path& output) {
    if (argv.empty()) return util::fail("empty command");
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    Handle out(CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (out.h == INVALID_HANDLE_VALUE) {
        return util::failf("cannot create {}: {}", util::path_to_utf8(output), util::error_message(GetLastError()));
    }
    Handle in;
    if (auto r = open_null(in); !r) return util::fail(r.error());

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in.h;
    si.StartupInfo.hStdOutput = out.h;
    si.StartupInfo.hStdError = out.h;
    // Only these two are inherited, not whatever else this process has open.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> attr_storage(size);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
    HANDLE inherit_list[2] = {in.h, out.h};
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size) ||
        !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit_list,
                                   sizeof(inherit_list), nullptr, nullptr)) {
        return util::failf("cannot set up handle inheritance: {}", util::error_message(GetLastError()));
    }

    const auto program = find_program(argv[0]);
    if (!program) {
        DeleteProcThreadAttributeList(si.lpAttributeList);
        return util::fail(program.error());
    }
    std::wstring cmdline = util::to_wide(quote::windows_cmdline(argv));
    const DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    PROCESS_INFORMATION pi{};
    // Out of a job this process may be in (if that job allows it), so the program outlives it.
    BOOL ok = CreateProcessW(program->c_str(), cmdline.data(), nullptr, nullptr, TRUE,
                             flags | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si.StartupInfo, &pi);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
        ok = CreateProcessW(program->c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr,
                            &si.StartupInfo, &pi);
    }
    const DWORD create_error = GetLastError();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) return util::failf("cannot start '{}': {}", argv[0], util::error_message(create_error));
    CloseHandle(pi.hThread);
    Independent started;
    started.handle_ = pi.hProcess;
    return started;
}

#else // POSIX

std::expected<std::filesystem::path, std::string> find_program(std::string_view argv0, bool) {
    if (argv0.empty()) return util::fail("empty command");
    return util::path_from_utf8(argv0);
}

namespace {

struct SigintGuard {
    bool active;
    void (*previous)(int) = SIG_DFL;
    explicit SigintGuard(bool on = true) : active(on) {
        if (active) previous = std::signal(SIGINT, SIG_IGN);
    }
    ~SigintGuard() {
        if (active) std::signal(SIGINT, previous);
    }
    SigintGuard(const SigintGuard&) = delete;
    SigintGuard& operator=(const SigintGuard&) = delete;
};

int decode_status(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return status;
}

// Spawns in a new process group so a stop can signal the child and its descendants. The child
// sees this process's environment with `extra` (names compared exactly, as POSIX does).
std::expected<pid_t, std::string> spawn(std::span<const std::string> argv,
                                        posix_spawn_file_actions_t* actions, bool own_group,
                                        const Environment& extra) {
    if (argv.empty()) return util::fail("empty command");
    std::vector<char*> cargv;
    cargv.reserve(argv.size() + 1);
    for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
    cargv.push_back(nullptr);
    std::vector<std::string> added;
    added.reserve(extra.set.size());
    for (const auto& [name, value] : extra.set) added.push_back(name + "=" + value);
    std::vector<char*> env;
    for (char** e = environ; *e != nullptr; ++e) {
        const std::string_view entry(*e);
        const auto name = entry.substr(0, entry.find('='));
        if (std::ranges::any_of(extra.set, [&](const auto& v) { return v.first == name; })) continue;
        if (std::ranges::any_of(extra.without_prefix, [&](const std::string& p) { return name.starts_with(p); })) {
            continue;
        }
        env.push_back(*e);
    }
    for (auto& a : added) env.push_back(a.data());
    env.push_back(nullptr);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    if (own_group) {
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attr, 0);
    }
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, cargv[0], actions, &attr, cargv.data(), env.data());
    posix_spawnattr_destroy(&attr);
    if (rc != 0) return util::failf("cannot start '{}': {}", argv[0], std::strerror(rc));
    return pid;
}

int wait_pid(pid_t pid) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return decode_status(status);
}

template <class Sink>
void drain(int fd, Sink&& sink) {
    char buf[8192];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            sink(std::string_view(buf, static_cast<std::size_t>(n)));
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
}

} // namespace

std::expected<CaptureResult, std::string> run_capture(std::span<const std::string> argv,
                                                      const RunOptions& opts) {
    int out[2];
    int err[2] = {-1, -1};
    if (pipe(out) != 0) return util::failf("cannot create pipe: {}", std::strerror(errno));
    if (opts.detached && pipe(err) != 0) {
        close(out[0]);
        close(out[1]);
        return util::failf("cannot create pipe: {}", std::strerror(errno));
    }

    int in[2] = {-1, -1};
    if (opts.input && pipe(in) != 0) {
        close(out[0]);
        close(out[1]);
        if (opts.detached) {
            close(err[0]);
            close(err[1]);
        }
        return util::failf("cannot create pipe: {}", std::strerror(errno));
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, out[0]);
    posix_spawn_file_actions_addclose(&actions, out[1]);
    if (opts.input) {
        posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
        posix_spawn_file_actions_addclose(&actions, in[0]);
        posix_spawn_file_actions_addclose(&actions, in[1]);
    } else if (opts.detached) {
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    if (opts.detached) {
        posix_spawn_file_actions_adddup2(&actions, err[1], STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, err[0]);
        posix_spawn_file_actions_addclose(&actions, err[1]);
    }

    SigintGuard guard(!opts.detached);
    auto pid = spawn(argv, &actions, true, opts.environment);
    posix_spawn_file_actions_destroy(&actions);
    close(out[1]);
    if (opts.detached) close(err[1]);
    if (opts.input) close(in[0]);
    if (!pid) {
        close(out[0]);
        if (opts.detached) close(err[0]);
        if (opts.input) close(in[1]);
        return util::fail(pid.error());
    }
    std::stop_callback on_stop(opts.stop, [&] { kill(-*pid, SIGTERM); });

    std::jthread writer;
    if (opts.input) {
        writer = std::jthread([&] {
            const std::string& data = *opts.input;
            std::size_t done = 0;
            while (done < data.size()) {
                const ssize_t n = write(in[1], data.data() + done, data.size() - done);
                if (n > 0) {
                    done += static_cast<std::size_t>(n);
                } else if (errno != EINTR) {
                    break;
                }
            }
            close(in[1]);
        });
    }

    CaptureResult result;
    std::jthread err_reader;
    if (opts.detached) {
        err_reader = std::jthread([&] { drain(err[0], [&](std::string_view s) { result.err += s; }); });
    }
    drain(out[0], [&](std::string_view s) {
        result.out += s;
        if (opts.on_output) opts.on_output(s);
    });
    if (err_reader.joinable()) err_reader.join();
    if (writer.joinable()) writer.join();
    close(out[0]);
    if (opts.detached) close(err[0]);
    const int code = wait_pid(*pid);
    result.exit_code = opts.stop.stop_requested() ? exit_stopped : code;
    return result;
}

std::expected<int, std::string> run_inherit(std::span<const std::string> argv, bool /*contain_descendants*/) {
    SigintGuard guard;
    auto pid = spawn(argv, nullptr, false, Environment{});
    if (!pid) return util::fail(pid.error());
    return wait_pid(*pid);
}

Independent::~Independent() = default;

Independent& Independent::operator=(Independent&& o) noexcept {
    handle_ = std::exchange(o.handle_, nullptr);
    return *this;
}

std::optional<int> Independent::wait(std::chrono::milliseconds /*timeout*/) { return -1; }

std::expected<Independent, std::string> start_independent(std::span<const std::string> /*argv*/,
                                                         const std::filesystem::path& /*output*/) {
    return util::fail("starting an independent program is only implemented on Windows");
}

#endif

} // namespace grab::proc
