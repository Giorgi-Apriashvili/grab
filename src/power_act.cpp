// The one file that may name the calls which put the PC to sleep, hibernate it or shut it down
// (AFTER-DOWNLOAD.md 3.18): GetPwrCapabilities, SetSuspendState and the rest of powrprof, and
// InitiateShutdownW. grab.exe and grab-gui.exe compile it; grab_core and grab_tests never do, and
// the `power-guard` test (cmake/power_guard.cmake) fails when any other file under src/ or tests/
// names one of them. The real calls are compiled into release builds only: a debug build can't act
// at all.

#include "power_act.hpp"

#include "log.hpp"
#include "power.hpp"
#include "queue_end.hpp"
#include "util.hpp"

#include <atomic>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <powrprof.h> // IWYU pragma: keep (the PC's power states, sleep and hibernate)
#include <wtsapi32.h>
#endif

namespace grab::power {

namespace {

#ifndef NDEBUG
constexpr bool debug_build = true;
#else
constexpr bool debug_build = false;
#endif

#ifdef _WIN32

// Whether the shutdown privilege is in grab's token (looked for, not enabled: 3.13).
bool privilege_held() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    bool held = false;
    LUID luid{};
    DWORD size = 0;
    if (LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &luid)) {
        GetTokenInformation(token, TokenPrivileges, nullptr, 0, &size);
        std::vector<unsigned char> buffer(size);
        if (size > 0 && GetTokenInformation(token, TokenPrivileges, buffer.data(), size, &size)) {
            const auto* privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(buffer.data());
            for (DWORD k = 0; k < privileges->PrivilegeCount; ++k) {
                const LUID& l = privileges->Privileges[k].Luid; // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
                if (l.LowPart == luid.LowPart && l.HighPart == luid.HighPart) held = true;
            }
        }
    }
    CloseHandle(token);
    return held;
}

// Windows couldn't say who else is signed in: grab.log says why, once a run, so a greyed Shut down
// can be explained.
void sessions_unknown(const char* what, DWORD error) {
    static std::atomic<bool> told{false};
    if (!told.exchange(true)) log::write("power", {"can't tell who else is signed in", what, util::error_message(error)});
}

// Another session than this process's with a user in it, active or disconnected. Fails closed (3.13):
// when Windows can't say, someone is taken to be signed in, so Shut down can't end their session.
bool sessions_with_others() {
    DWORD mine = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &mine)) {
        sessions_unknown("ProcessIdToSessionId", GetLastError());
        return true;
    }
    PWTS_SESSION_INFOW list = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) {
        sessions_unknown("WTSEnumerateSessionsW", GetLastError());
        return true;
    }
    bool others = false;
    for (DWORD k = 0; k < count && !others; ++k) {
        const auto& s = list[k]; // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        // Session 0 is the services', never a user's.
        if (s.SessionId == mine || s.SessionId == 0 || (s.State != WTSActive && s.State != WTSDisconnected)) continue;
        LPWSTR user = nullptr;
        DWORD bytes = 0;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, s.SessionId, WTSUserName, &user, &bytes)) {
            others = user != nullptr && user[0] != L'\0';
            WTSFreeMemory(user);
        } else {
            // A session whose user can't be read counts as someone's.
            sessions_unknown("WTSQuerySessionInformationW", GetLastError());
            others = true;
        }
    }
    WTSFreeMemory(list);
    return others;
}

#ifdef NDEBUG
// The shutdown privilege enabled for this process, at the moment it acts; why not otherwise.
std::string enable_privilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return util::error_message(GetLastError());
    }
    TOKEN_PRIVILEGES p{};
    p.PrivilegeCount = 1;
    p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    std::string why;
    if (!LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &p.Privileges[0].Luid) ||
        !AdjustTokenPrivileges(token, FALSE, &p, 0, nullptr, nullptr)) {
        why = util::error_message(GetLastError());
    } else if (GetLastError() == ERROR_NOT_ALL_ASSIGNED) {
        why = std::string(no_right_words);
    }
    CloseHandle(token);
    return why;
}
#endif

#endif

// Debug builds' GRAB_TEST_POWER_CAPS and GRAB_TEST_POWER (3.18); release builds have neither.
std::optional<std::string> test_caps_text() {
#ifndef NDEBUG
    return util::getenv_utf8("GRAB_TEST_POWER_CAPS");
#else
    return std::nullopt;
#endif
}
std::optional<std::string> test_power_file() {
#ifndef NDEBUG
    return util::getenv_utf8("GRAB_TEST_POWER");
#else
    return std::nullopt;
#endif
}

} // namespace

Caps ask() {
    if (const auto list = test_caps_text()) return test_caps(*list);
    Caps c{.sleep_states = false,
           .modern_standby = false,
           .hibernate_state = false,
           .hiber_file = false,
           .privilege = false,
           .others = false,
           .shutdown = true};
#ifdef _WIN32
    SYSTEM_POWER_CAPABILITIES spc{};
    if (GetPwrCapabilities(&spc)) {
        c.sleep_states = spc.SystemS1 || spc.SystemS2 || spc.SystemS3;
        c.modern_standby = spc.AoAc != FALSE;
        c.hibernate_state = spc.SystemS4 != FALSE;
        c.hiber_file = spc.HiberFilePresent != FALSE;
    }
    c.privilege = privilege_held();
    c.others = sessions_with_others();
#endif
    return c;
}

bool others_signed_in() {
    if (const auto list = test_caps_text()) return test_caps(*list).others;
#ifdef _WIN32
    return sessions_with_others();
#else
    return false;
#endif
}

Acted act(queue_end::Action a) {
    const std::string what(queue_end::name(a));
    const Seam seam{.debug = debug_build, .no_power = util::getenv_utf8("GRAB_NO_POWER"), .test_power = test_power_file()};
    switch (way(seam)) {
    case Way::test_file: {
        std::ofstream out(util::path_from_utf8(*seam.test_power), std::ios::app | std::ios::binary);
        out << test_line(a, queue_end::Clock::now()) << '\n';
        log::write("power", {what, "not done: a debug build (its test file has the line)"});
        return Acted{.done = false, .seam = true, .refused = {}};
    }
    case Way::log_only:
        log::write("power", {what, debug_build ? "not done: a debug build" : "not done: GRAB_NO_POWER is set"});
        return Acted{.done = false, .seam = true, .refused = {}};
    case Way::act: break;
    }
#if defined(_WIN32) && defined(NDEBUG)
    if (a != queue_end::Action::sleep && a != queue_end::Action::hibernate && a != queue_end::Action::shutdown) {
        return Acted{.done = false, .seam = false, .refused = "not an action of the PC's"};
    }
    if (auto why = enable_privilege(); !why.empty()) {
        log::write("power", {what, "refused", why});
        return Acted{.done = false, .seam = false, .refused = std::move(why)};
    }
    log::write("power", {what, "now"});
    if (a == queue_end::Action::shutdown) {
        // Every program gets its say: one with unsaved work holds the shutdown at Windows' "closing
        // apps" page until someone answers. This is shutdown.exe /s without /f: InitiateShutdownW
        // with no SHUTDOWN_FORCE_* flag shuts this session down interactively.
        // ExitWindowsEx(EWX_POWEROFF | EWX_FORCEIFHUNG), used before, let no program veto on
        // Windows 11 26H2: the user's check (box-afterdl.ps1 step g, 2026-12-09) found a window
        // refusing WM_QUERYENDSESSION closed with no page and no veto in the event log, twice.
        // Others signed in make it fail (ERROR_SHUTDOWN_USERS_LOGGED_ON) instead of ending their
        // sessions.
        if (const DWORD error =
                InitiateShutdownW(nullptr, nullptr, 0, SHUTDOWN_POWEROFF,
                                  SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_MINOR_OTHER |
                                      SHTDN_REASON_FLAG_PLANNED);
            error != ERROR_SUCCESS) {
            std::string why = error == ERROR_SHUTDOWN_USERS_LOGGED_ON
                                  ? std::string("someone else is signed in to this PC")
                                  : util::error_message(error);
            log::write("power", {what, "refused", why});
            return Acted{.done = false, .seam = false, .refused = std::move(why)};
        }
        return Acted{.done = true, .seam = false, .refused = {}};
    }
    // Sleep or hibernate, with wake timers left working; returns once the PC wakes.
    if (!SetSuspendState(a == queue_end::Action::hibernate ? TRUE : FALSE, FALSE, FALSE)) {
        std::string why = util::error_message(GetLastError());
        log::write("power", {what, "refused", why});
        return Acted{.done = false, .seam = false, .refused = std::move(why)};
    }
    log::write("power", {what, "woke up"});
    return Acted{.done = true, .seam = false, .refused = {}};
#else
    // A debug build never gets here (way() says act for release builds only), and elsewhere there is
    // nothing to call.
    log::write("power", {what, "not done: this build can't"});
    return Acted{.done = false, .seam = true, .refused = {}};
#endif
}

} // namespace grab::power
