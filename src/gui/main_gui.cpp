// grab-gui: a WebView2 window over the same engine as the grab CLI.

#include "app.hpp"
#include "config.hpp"
#include "gui_state.hpp"
#include "log.hpp"
#include "power.hpp"
#include "power_act.hpp"
#include "preview_jobs.hpp"
#include "process.hpp"
#include "queue_end.hpp"
#include "schedule.hpp"
#include "server_files.hpp"
#include "tray.hpp"
#include "update.hpp"
#include "util.hpp"
#include "webview.hpp"
#include "window_size.hpp"

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <WebView2.h>
#include <windowsx.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <ios>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using namespace grab;

namespace {

constexpr const wchar_t* window_class = update::gui_window_class;
constexpr wchar_t instance_mutex[] = L"Local\\grab.gui.single-instance.";
constexpr wchar_t instance_slot[] = L"Local\\grab.gui.window-handle.";
constexpr UINT wm_post_json = WM_APP + 1; // lParam: std::string*
constexpr UINT wm_run = WM_APP + 2;       // lParam: std::function<void()>*
constexpr UINT wm_show = WM_APP + 3;      // from a second launch: bring the window back
constexpr UINT wm_quit = WM_APP + 4;      // App::Host::quit, once the call that asked has returned (G138)
constexpr UINT wm_power_done = WM_APP + 5; // a queue-end act came back (Globals::power_done)
constexpr UINT_PTR timer_tray = 1;        // every second: the tray tooltip and the speed schedule
constexpr UINT_PTR timer_exit = 2;        // fallback exit when a notification never reports back
constexpr UINT_PTR timer_flush = 3;       // every 250 ms: the queue's changes to the page (App::flush)
constexpr UINT id_show = 1;               // tray menu
constexpr UINT id_quit = 2;
// The tray menu's queue-end entries (AFTER-DOWNLOAD.md 3.14): "When the queue ends" choices, 10 plus
// the action (queue_end::Action: 10 Do nothing, 11 Close grab, 12 Sleep, 13 Hibernate, 14 Shut down),
// and during a countdown its Cancel and Now.
constexpr UINT id_when_first = 10;
constexpr UINT id_when_last = id_when_first + static_cast<UINT>(queue_end::Action::shutdown);
constexpr UINT id_when_cancel = 20;
constexpr UINT id_when_now = 21;
// The slot's value while its window is closing: this bit and the closing process's id, so a second
// launch meanwhile waits for it to end and then starts, instead of showing a window about to go.
// A window handle never has it (handles fit in 32 bits).
constexpr std::uint64_t slot_closing = std::uint64_t{1} << 63;
// The longest a closing window takes: a stopped copy's piece and cleanup (App::close, at most
// close_piece_most and 5 s), then update::gui_exit_deadline, and a margin.
constexpr auto closing_most = server_files::close_piece_most + std::chrono::seconds(5) + update::gui_exit_deadline +
                              std::chrono::seconds(10);

// A queue-end act's outcome, from its thread to the UI thread (on_power, wm_power_done).
struct PowerDone {
    queue_end::Action action = queue_end::Action::none;
    power::Acted acted;
    bool leave_after = false; // closed to the tray before the countdown: grab leaves after it
};

struct Globals {
    HWND hwnd = nullptr;
    gui::WebViewHost webview;
    std::unique_ptr<gui::App> app;
    gui::TrayIcon tray;
    UINT wm_taskbar_created = 0;
    UINT wm_close_for_update = 0; // update::gui_close_request
    std::wstring tip;
    bool in_tray = false;         // closed while downloads ran: hidden, not quit
    bool exit_after_notice = false; // the queue drained in the tray: quit once the toast is gone
    // A queue-end countdown brought the window out of the tray: after the act grab leaves, as it would
    // have (AFTER-DOWNLOAD.md 3.13); Cancel keeps it.
    bool shown_for_countdown = false;
    // While grab is busy or counts down to its queue-end act, and Keep awake is on (3.16).
    power::KeepAwakeFor keep_awake;
    std::mutex power_mutex;                // guards power_done
    std::optional<PowerDone> power_done;   // set by the act's thread, taken by wm_power_done
    std::uint64_t last_notice = 0;  // GetTickCount64() of the last notification
    std::uint64_t* published = nullptr; // the instance slot (wWinMain): this window, or slot_closing
} g;

// Ignore "notification gone" events this soon after showing one: they belong to the
// notification it replaced, and the new one has not been seen yet.
constexpr std::uint64_t notice_min_ms = 2000;

// Downloads or uploads running or queued, a Move, a failure waiting to be tried again, or a change
// to a server's files still going: closing the window leaves grab-gui working in the tray, and it
// leaves by itself once none is left.
bool keeps_running() { return g.app && grab::keeps_running(g.app->tray_status()); }

// A queue-end choice is armed (AFTER-DOWNLOAD.md 3.14): its countdown, not the last download's end,
// decides when grab leaves the tray.
bool armed() { return g.app && g.app->when_done().action != queue_end::Action::none; }

bool may_exit_now() {
    return g.exit_after_notice && g.in_tray && g.app && !keeps_running() && !armed() &&
           GetTickCount64() - g.last_notice >= notice_min_ms;
}

#ifndef NDEBUG
// Debug builds, GRAB_TEST_TRAY=<file> (AFTER-DOWNLOAD.md chunk 4a's live checks): the tray tip's
// changes and the notifications as lines in that file ("tip<tab>…", "notify<tab>title<tab>text"), and
// wm_test_tray, posted to the test window: wparam 0 adds the tray menu as it would open ("menu<tab>…",
// each entry with its id, * checked, ~ greyed), another wparam runs that menu entry as if chosen (not
// Quit). The real menu would take the foreground from whoever is at the PC. With GRAB_TEST_NO_TOAST=1
// too, a notification is only its line there: none pops up over whoever is at the PC (a queue of 20
// failing, ADD-SERVER.md chunk 1b).
constexpr UINT wm_test_tray = WM_APP + 30;
const std::optional<std::string>& tray_test_file() {
    static const auto file = util::getenv_utf8("GRAB_TEST_TRAY");
    return file;
}
void tray_test_line(const std::string& line) {
    const auto& file = tray_test_file();
    if (!file || file->empty()) return;
    std::ofstream out(util::path_from_utf8(*file), std::ios::app | std::ios::binary);
    out << line << '\n';
}
#endif

void notify(std::wstring_view title, std::wstring_view text, bool error) {
    g.last_notice = GetTickCount64();
#ifndef NDEBUG
    tray_test_line(std::format("notify\t{}\t{}", log::escape(util::to_utf8(title)), log::escape(util::to_utf8(text))));
    static const bool silent = tray_test_file() && util::getenv_utf8("GRAB_TEST_NO_TOAST").value_or("") == "1";
    if (silent) return;
#endif
    g.tray.notify(title, text, error);
}


bool system_uses_dark_theme() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value == 0;
}

// Matches the page's --bg colors so there is no white flash before it paints.
COLORREF background_color(bool dark) { return dark ? RGB(0x1b, 0x1d, 0x21) : RGB(0xf6, 0xf7, 0xf9); }

// Settings → Appearance (GuiState::theme); Auto before the App is there.
std::string current_theme() { return g.app ? g.app->state().theme : "auto"; }

// The page's prefers-color-scheme for a theme: Auto leaves it to WebView2, which follows Windows.
COREWEBVIEW2_PREFERRED_COLOR_SCHEME color_scheme(std::string_view theme) {
    if (theme == "light") return COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT;
    if (theme == "dark") return COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK;
    return COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO;
}

// The title bar, the window's own background (seen before the page paints) and the page follow
// the theme: at the start, when it is chosen, and under Auto when Windows' changes.
void apply_theme(HWND hwnd) {
    const std::string mode = current_theme();
    // A runtime that refused the scheme leaves the page on Windows': so is the rest then.
    const bool system = system_uses_dark_theme();
    const bool dark = g.webview.follows_theme() ? theme_is_dark(mode, system) : system;
    const BOOL on = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof(on));
    // The class's brush was made for Windows' theme, before gui.json was read.
    const auto brush = reinterpret_cast<LONG_PTR>(CreateSolidBrush(background_color(dark)));
    if (auto* old = reinterpret_cast<HBRUSH>(SetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND, brush))) DeleteObject(old);
    g.webview.set_background(background_color(dark));
    g.webview.set_color_scheme(color_scheme(mode));
}

void post_to_ui(UINT msg, void* payload, auto&& destroy) {
    if (g.hwnd == nullptr || !PostMessageW(g.hwnd, msg, 0, reinterpret_cast<LPARAM>(payload))) {
        destroy();
    }
}

void remember_placement(HWND hwnd) {
    if (!g.app) return;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd, &wp)) return;
    const RECT& r = wp.rcNormalPosition; // the restored size, even when maximized
    g.app->state().window = WindowPlacement{r.left, r.top, r.right - r.left, r.bottom - r.top,
                                            wp.showCmd == SW_SHOWMAXIMIZED};
    g.app->save_state();
}

void show_webview_error(HWND hwnd, HRESULT hr) {
    const bool missing_runtime = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    const std::wstring text =
        missing_runtime
            ? L"grab-gui needs the Microsoft Edge WebView2 Runtime, which is not installed.\n\n"
              L"Install it from https://go.microsoft.com/fwlink/p/?LinkId=2124703 and start "
              L"grab-gui again. Open the download page now?"
            : std::format(L"The WebView2 control could not start (error 0x{:08X}).", static_cast<unsigned long>(hr));
    const int answer = MessageBoxW(hwnd, text.c_str(), L"grab",
                                   (missing_runtime ? MB_YESNO : MB_OK) | MB_ICONERROR);
    if (missing_runtime && answer == IDYES) {
        ShellExecuteW(nullptr, L"open", L"https://go.microsoft.com/fwlink/p/?LinkId=2124703",
                      nullptr, nullptr, SW_SHOWNORMAL);
    }
    DestroyWindow(hwnd);
}

void show_window(HWND hwnd) {
    g.in_tray = false;
    g.exit_after_notice = false;
    KillTimer(hwnd, timer_exit);
    if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

// The last resort once grab-gui is leaving, its queue and settings saved: whatever still holds the
// exit after update::gui_exit_deadline, the process ends then. An installer's Restart Manager gives
// up on a program that takes more than about 30 s (and the update with it), and `grab update`
// waits for it.
void end_by_deadline() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            std::this_thread::sleep_for(update::gui_exit_deadline);
            TerminateProcess(GetCurrentProcess(), 0);
        }).detach();
    });
}

// Leaves now, even with downloads running: saved first (the window's place here, the rest in
// App::close), then every thread told to stop and every connection cut, so the joins in WM_DESTROY
// take moments (RCLONE-REPLACEMENT.md, Phase 9 chunk E).
void quit(HWND hwnd) {
    if (!g.in_tray) remember_placement(hwnd);
    // A launch from now on waits for this process to end rather than asking a window that is going.
    if (g.published != nullptr) *g.published = slot_closing | GetCurrentProcessId();
    // A change to a server's files stopped by this may take its copy-data piece's time to end and
    // clean up (App::close): the window goes first, so nothing looks stuck meanwhile.
    if (g.app && !g.app->running_change().empty()) ShowWindow(hwnd, SW_HIDE);
    if (g.app) g.app->close();
    end_by_deadline();
    DestroyWindow(hwnd);
}

// "grab", "grab: 2 downloading, 43%", "grab: copying holiday" (gui_state's tray_tip), with the
// queue-end choice: "grab: 2 downloading, 43%; then sleep", "grab: going to sleep in 0:45".
std::wstring tray_tip() {
    if (!g.app) return L"grab";
    const auto w = g.app->when_done();
    return util::to_wide(queue_end::tip(grab::tray_tip(g.app->tray_status()), w.action, w.counting, w.seconds));
}

void refresh_tray_tip() {
    std::wstring tip = tray_tip();
    if (tip != g.tip) {
        g.tip = tip;
        g.tray.set_tip(g.tip);
#ifndef NDEBUG
        tray_test_line("tip\t" + log::escape(util::to_utf8(g.tip)));
#endif
    }
}

// Everything is done while the window is closed: leave once the notification has been seen, or
// after a minute if Windows never reports back (e.g. do not disturb). Not while a queue-end choice is
// armed: its countdown brings the window back, then acts.
void leave_when_done(HWND hwnd) {
    if (!g.in_tray || !g.app || keeps_running() || armed()) return;
    g.exit_after_notice = true;
    SetTimer(hwnd, timer_exit, 60'000, nullptr);
}

// UI thread: a download finished or failed; `quiet`: told by another's notification already (a refused
// login ends a server's whole queue, and is told once).
void on_download_finished(HWND hwnd, const std::string& name, bool ok, const std::string& error, bool up, bool quiet) {
    const bool in_front = IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd;
    if (!in_front && !quiet) {
        const std::wstring wname = util::to_wide(name);
        const wchar_t* title = up ? (ok ? L"Uploaded" : L"Upload failed") : (ok ? L"Downloaded" : L"Download failed");
        notify(title, ok ? wname : wname + L"\n" + util::to_wide(error), !ok);
    }
    refresh_tray_tip();
    leave_when_done(hwnd);
}

// UI thread: When done's Move a download's notification waited for ended, or won't run
// (AFTER-DOWNLOAD.md section 9): "Downloaded and moved", or "Downloaded; not moved" and why.
// No title: the last Move waiting or running ended with nothing to say (grab leaves the tray once
// nothing else keeps it there).
void on_move_finished(HWND hwnd, const std::string& title, const std::string& text, bool ok) {
    const bool in_front = IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd;
    if (!in_front && !title.empty()) notify(util::to_wide(title), util::to_wide(text), !ok);
    refresh_tray_tip();
    leave_when_done(hwnd);
}

// UI thread: a change to a server's files from Browse ended. In the tray it says so, and grab
// leaves once nothing else keeps it there, as after the last download.
void on_change_finished(HWND hwnd, const std::string& what, bool ok, const std::string& said) {
    if (g.in_tray) notify(ok ? L"Done" : L"Failed", util::to_wide(said.empty() ? what : what + "\n" + said), !ok);
    refresh_tray_tip();
    leave_when_done(hwnd);
}

// The PC kept awake while grab is busy or counts down to its queue-end act, and Keep awake is on
// (AFTER-DOWNLOAD.md 3.16: App::awake_reason), and released otherwise; grab.log says each time it
// turns on or off, and why (power::KeepAwakeFor). Asked as busy() changes, after each change to the
// queue-end choice or its countdown (on_when_done) and when Keep awake is switched.
void follow_awake() { g.keep_awake.follow(g.app ? g.app->awake_reason() : std::wstring()); }

// A queue-end countdown started (3.15): the window comes out of the tray, or up from the taskbar,
// without taking the focus (Windows doesn't let a program in the background take it); its taskbar
// button flashes instead.
void show_for_countdown(HWND hwnd) {
    if (g.in_tray) {
        g.in_tray = false;
        g.shown_for_countdown = true;
    }
    g.exit_after_notice = false;
    KillTimer(hwnd, timer_exit);
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) return;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    FLASHWINFO flash{.cbSize = sizeof(FLASHWINFO), .hwnd = hwnd, .dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG, .uCount = 0, .dwTimeout = 0};
    FlashWindowEx(&flash);
}

// UI thread: the queue-end choice or its countdown changed (App::Host::when_done): the tip follows;
// a countdown's start brings the window out and, unless it was in front already (the page shows the
// countdown over everything there), says so in a notification; a refusal is said when the window
// isn't in front.
void on_when_done(HWND hwnd, const gui::App::WhenDone& w) {
    follow_awake(); // a countdown started, stopped, cancelled or dropped, or another action chosen in one
    refresh_tray_tip();
    const bool in_front = IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd;
    if (!w.error.empty() && !in_front) notify(L"grab", util::to_wide(w.error), true);
    if (w.started && w.counting) {
        show_for_countdown(hwnd);
        if (!in_front) {
            std::string text = queue_end::summary_words(w.summary);
            for (const auto& note : queue_end::notes(w.summary)) text += "\n" + note;
            notify(util::to_wide("grab: " + queue_end::going(*w.counting, w.seconds)), util::to_wide(text), false);
        }
    }
    if (w.action != queue_end::Action::none) {
        // Armed: the countdown decides when grab leaves the tray, not the last download's end.
        g.exit_after_notice = false;
        KillTimer(hwnd, timer_exit);
        return;
    }
    if (!w.counting) {
        // Cancelled or dropped: whoever is at the PC keeps the window; closed to the tray, grab leaves
        // once nothing runs, as before.
        g.shown_for_countdown = false;
        leave_when_done(hwnd);
    }
}

// UI thread: the act came back (on_power's thread): refused by Windows, said on the page, in the log and
// a notification; else, after a sleep (the PC woke up) or the debug and GRAB_NO_POWER line, grab closed
// to the tray before the countdown leaves as it would have. After Shut down Windows ends the session,
// and grab quits through WM_ENDSESSION.
void on_power_done(HWND hwnd, queue_end::Action a, const power::Acted& acted, bool leave_after) {
    if (!acted.refused.empty()) {
        if (g.app) g.app->power_refused(a, acted.refused);
        return;
    }
    if (a == queue_end::Action::shutdown) return;
    if (leave_after && g.app && !keeps_running()) quit(hwnd);
}

// UI thread: the queue ended and its countdown reached 0, or its Now (App::Host::power; 3.13), with
// the queue and gui.json saved. The keep-awake request goes first. Close grab is a real quit; Sleep,
// Hibernate and Shut down run on a short thread of their own (Windows tells every window the PC is
// going to sleep, and this one must be free to answer; a sleep returns once the PC wakes).
void on_power(HWND hwnd, queue_end::Action a) {
    const bool leave_after = std::exchange(g.shown_for_countdown, false);
    g.keep_awake.follow({}); // let go first: grab holds nothing across the act
    if (a == queue_end::Action::close) {
        PostMessageW(hwnd, wm_quit, 0, 0);
        return;
    }
    // The window by value: g.hwnd is the UI thread's (cleared in WM_DESTROY), and posting to a window
    // gone by the time a sleep returns just fails.
    std::thread([a, leave_after, hwnd] {
        try {
            PowerDone done{.action = a, .acted = power::act(a), .leave_after = leave_after};
            {
                std::scoped_lock lock(g.power_mutex);
                g.power_done = std::move(done);
            }
            PostMessageW(hwnd, wm_power_done, 0, 0);
        } catch (...) {
            // No memory left to say how it went: the act itself was made or refused by then.
            log::write("power", {queue_end::name(a), "grab couldn't tell how it went"});
        }
    }).detach();
}

// The tray menu (3.14): during a countdown its Cancel and Now first; Show grab; "When the queue ends"
// with the choices this PC offers (Shut down greyed while someone else is signed in, looked at as the
// menu opens), the one set checked; Quit.
HMENU tray_menu() {
    HMENU menu = CreatePopupMenu();
    const auto w = g.app ? g.app->when_done() : gui::App::WhenDone{};
    if (w.counting) {
        AppendMenuW(menu, MF_STRING, id_when_cancel, util::to_wide(queue_end::cancel_words(*w.counting)).c_str());
        AppendMenuW(menu, MF_STRING, id_when_now, util::to_wide(queue_end::now_words(*w.counting)).c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, id_show, L"Show grab");
    HMENU when = CreatePopupMenu();
    const auto offers = g.app ? g.app->power_offers(true) : power::offers(power::Caps{});
    for (const auto a : {queue_end::Action::none, queue_end::Action::close, queue_end::Action::sleep, queue_end::Action::hibernate,
                         queue_end::Action::shutdown}) {
        const auto o = power::offer(offers, a);
        if (!o.offered) continue;
        std::wstring text = util::to_wide(std::string(queue_end::label(a)));
        if (!o.ready) text += L" (someone else is signed in)";
        MENUITEMINFOW item{.cbSize = sizeof(MENUITEMINFOW),
                           .fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING,
                           .fType = MFT_STRING | MFT_RADIOCHECK,
                           .fState = static_cast<UINT>((a == w.action ? MFS_CHECKED : MFS_UNCHECKED) |
                                                       (o.ready ? MFS_ENABLED : MFS_DISABLED)),
                           .wID = id_when_first + static_cast<UINT>(a),
                           .hSubMenu = nullptr,
                           .hbmpChecked = nullptr,
                           .hbmpUnchecked = nullptr,
                           .dwItemData = 0,
                           .dwTypeData = text.data(),
                           .cch = static_cast<UINT>(text.size()),
                           .hbmpItem = nullptr};
        InsertMenuItemW(when, static_cast<UINT>(GetMenuItemCount(when)), TRUE, &item);
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(when), L"When the queue ends");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, id_quit, L"Quit");
    SetMenuDefaultItem(menu, id_show, FALSE);
    return menu;
}

// What the tray menu's entry `cmd` does: the window, Quit (asking first while something runs), or the
// queue's end, which works without the page (its Cancel, too, if WebView2 is gone: 3.15).
void run_tray_command(HWND hwnd, UINT cmd) {
    if (cmd == id_show) {
        show_window(hwnd);
    } else if (cmd == id_quit) {
        const std::string question = g.app ? grab::quit_question(g.app->tray_status()) : std::string();
        if (!question.empty() &&
            MessageBoxW(hwnd, util::to_wide(question).c_str(), L"grab", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }
        quit(hwnd);
    } else if (!g.app) {
        return;
    } else if (cmd == id_when_cancel) {
        g.app->cancel_when_done();
    } else if (cmd == id_when_now) {
        g.app->when_done_now();
    } else if (cmd >= id_when_first && cmd <= id_when_last) {
        g.app->choose_when_done(static_cast<queue_end::Action>(cmd - id_when_first));
    }
}

void show_tray_menu(HWND hwnd, POINT at) {
    HMENU menu = tray_menu();
    SetForegroundWindow(hwnd); // so the menu closes when clicking elsewhere
    const UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, hwnd, nullptr);
    DestroyMenu(menu); // its submenu with it
    PostMessageW(hwnd, WM_NULL, 0, 0);
    run_tray_command(hwnd, cmd);
}

#ifndef NDEBUG
// The menu as wm_test_tray writes it: "Show grab#1 | When the queue ends [*Do nothing#10 | Sleep#12] |
// - | Quit#2" (* checked, ~ greyed, - a separator).
std::string describe_menu(HMENU menu) {
    std::string out;
    const int n = GetMenuItemCount(menu);
    for (int k = 0; k < n; ++k) {
        std::array<wchar_t, 256> text{};
        MENUITEMINFOW item{.cbSize = sizeof(MENUITEMINFOW),
                           .fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING | MIIM_SUBMENU,
                           .fType = 0,
                           .fState = 0,
                           .wID = 0,
                           .hSubMenu = nullptr,
                           .hbmpChecked = nullptr,
                           .hbmpUnchecked = nullptr,
                           .dwItemData = 0,
                           .dwTypeData = text.data(),
                           .cch = static_cast<UINT>(text.size() - 1),
                           .hbmpItem = nullptr};
        if (!GetMenuItemInfoW(menu, static_cast<UINT>(k), TRUE, &item)) continue;
        if (!out.empty()) out += " | ";
        if ((item.fType & MFT_SEPARATOR) != 0) {
            out += "-";
            continue;
        }
        if ((item.fState & MFS_CHECKED) != 0) out += "*";
        if ((item.fState & MFS_DISABLED) != 0) out += "~";
        out += util::to_utf8(text.data());
        if (item.hSubMenu != nullptr) out += " [" + describe_menu(item.hSubMenu) + "]";
        else out += std::format("#{}", item.wID);
    }
    return out;
}
#endif

LRESULT on_tray_event(HWND hwnd, WPARAM wparam, LPARAM lparam) {
    switch (LOWORD(lparam)) {
    case NIN_SELECT:
    case NIN_KEYSELECT:
    case NIN_BALLOONUSERCLICK:
        show_window(hwnd);
        break;
    case WM_CONTEXTMENU:
        show_tray_menu(hwnd, POINT{GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)});
        break;
    case NIN_BALLOONTIMEOUT:
    case NIN_BALLOONHIDE:
        if (may_exit_now()) quit(hwnd);
        break;
    default:
        break;
    }
    return 0;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == g.wm_taskbar_created && msg != 0) {
        g.tray.readd(); // Explorer restarted
        return 0;
    }
    if (msg == g.wm_close_for_update && msg != 0) {
        // `grab update` replaces grab-gui and starts it again afterwards: running and queued
        // downloads go on there.
        if (g.app) g.app->will_restart();
        quit(hwnd);
        return 0;
    }
    switch (msg) {
    case gui::TrayIcon::callback_message:
        return on_tray_event(hwnd, wparam, lparam);
    case wm_show:
        show_window(hwnd);
        return 0;
    case wm_quit:
        quit(hwnd);
        return 0;
    case wm_power_done: {
        std::optional<PowerDone> done;
        {
            std::scoped_lock lock(g.power_mutex);
            done = std::exchange(g.power_done, std::nullopt);
        }
        if (done) on_power_done(hwnd, done->action, done->acted, done->leave_after);
        return 0;
    }
#ifndef NDEBUG
    case wm_test_tray:
        if (const auto& file = tray_test_file(); !file || file->empty()) return 0;
        if (wparam == 0) {
            HMENU menu = tray_menu();
            tray_test_line("menu\t" + describe_menu(menu));
            DestroyMenu(menu);
        } else if (wparam != id_quit) {
            run_tray_command(hwnd, static_cast<UINT>(wparam));
        }
        return 0;
#endif
    case WM_POWERBROADCAST:
        // The PC is going to sleep, by anyone's hand: a queue-end countdown never acts late (3.15).
        if (wparam == PBT_APMSUSPEND && g.app) g.app->suspending();
        return TRUE;
    case WM_TIMER:
        if (wparam == timer_tray) {
            if (g.app) g.app->tick();
            refresh_tray_tip(); // after the tick: a countdown's seconds as they stand now
            // Again just past the next whole second, so a speed schedule's minute applies at once.
            SetTimer(hwnd, timer_tray, static_cast<UINT>(schedule::to_next_second().count()), nullptr);
        } else if (wparam == timer_flush) {
            if (g.app) g.app->flush();
        } else if (wparam == timer_exit) {
            KillTimer(hwnd, timer_exit);
            if (may_exit_now()) quit(hwnd);
        }
        return 0;
    case WM_SIZE: {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        g.webview.resize(bounds);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
        // Never more than the work area of the window's monitor: Windows holds even a maximized
        // window to this minimum, which would put its bottom under the taskbar on a small screen.
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        int work_w = 0;
        int work_h = 0;
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            work_w = monitor.rcWork.right - monitor.rcWork.left;
            work_h = monitor.rcWork.bottom - monitor.rcWork.top;
        }
        info->ptMinTrackSize = {window_size::min_px(window_size::min_width, dpi, work_w),
                                window_size::min_px(window_size::min_height, dpi, work_h)};
        return 0;
    }
    case WM_SETFOCUS:
        g.webview.focus();
        return 0;
    case WM_SETTINGCHANGE:
        if (lparam != 0 && std::wstring_view(reinterpret_cast<const wchar_t*>(lparam)) == L"ImmersiveColorSet") {
            apply_theme(hwnd);
        }
        // Region settings changed the date or time format: the page's "Like Windows" follows.
        if (lparam != 0 && std::wstring_view(reinterpret_cast<const wchar_t*>(lparam)) == L"intl" && g.app) {
            g.app->locale_changed();
        }
        break;
    case wm_post_json: {
        std::unique_ptr<std::string> json(reinterpret_cast<std::string*>(lparam));
        g.webview.post_json(*json);
        return 0;
    }
    case wm_run: {
        std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(lparam));
        (*fn)();
        return 0;
    }
    case WM_CLOSE:
        if (keeps_running()) {
            // Downloads, uploads and a change to a server's files keep going in the tray; grab
            // leaves by itself when they are done.
            remember_placement(hwnd);
            ShowWindow(hwnd, SW_HIDE);
            g.app->window_hidden();
            if (!g.in_tray) {
                g.in_tray = true;
                const auto notice = grab::tray_notice(g.app->tray_status());
                notify(util::to_wide(notice.title), util::to_wide(notice.text), false);
            }
            return 0;
        }
        quit(hwnd);
        return 0;
    // Logoff, shutdown, or an installer closing grab-gui through the Restart Manager
    // (ENDSESSION_CLOSEAPP): agree, then exit at once (quit). Running downloads stop where they
    // are and keep their partial files; an installer update starts grab-gui again afterwards. Asked
    // already, a queue-end choice and its countdown are dropped (3.15): nothing sleeps or hibernates the
    // PC while another program holds up someone's restart or sign-out.
    case WM_QUERYENDSESSION:
        if (g.app) g.app->session_ending();
        return TRUE;
    case WM_ENDSESSION:
        if (wparam) {
            if (g.app) g.app->will_end_session();
            quit(hwnd);
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, timer_tray);
        KillTimer(hwnd, timer_flush);
        KillTimer(hwnd, timer_exit);
        g.keep_awake.follow({}); // the keep-awake request released
        g.app.reset(); // joins the worker threads (told to stop by App::close) while the window still exists
        g.tray.remove();
        g.webview.close();
        g.hwnd = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// A monitor's work area and DPI, for the window's size (window_size.hpp).
struct MonitorArea {
    window_size::Area work;
    int dpi = 96;
};

MonitorArea monitor_area(HMONITOR monitor) {
    MonitorArea out;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor != nullptr && GetMonitorInfoW(monitor, &info)) {
        out.work = {info.rcWork.left, info.rcWork.top, info.rcWork.right, info.rcWork.bottom};
    }
    UINT x = 0;
    UINT y = 0;
    const bool known = monitor != nullptr && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y));
    out.dpi = static_cast<int>(known ? x : GetDpiForSystem());
    return out;
}

// Restores the saved placement if it is still on a connected monitor. A window an earlier grab
// saved smaller than today's default grows once (window_size::grown_once). Returns whether
// gui.json's layout changed, to be saved: from now on the window keeps the size it is given.
bool place_window(HWND hwnd, GuiState& state, int& show) {
    if (state.window) {
        const auto& w = *state.window;
        RECT r{w.x, w.y, w.x + w.width, w.y + w.height};
        if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != nullptr) {
            WINDOWPLACEMENT wp{};
            wp.length = sizeof(wp);
            wp.rcNormalPosition = r;
            wp.showCmd = SW_HIDE;
            SetWindowPlacement(hwnd, &wp);
            if (w.maximized) show = SW_SHOWMAXIMIZED;
            // Grown in screen coordinates (rcNormalPosition's are the workspace's), on the
            // monitor it is now on, at that monitor's DPI.
            RECT now{};
            if (state.layout < window_size::layout && GetWindowRect(hwnd, &now)) {
                const auto area = monitor_area(MonitorFromRect(&now, MONITOR_DEFAULTTONEAREST));
                const WindowPlacement before{now.left, now.top, now.right - now.left, now.bottom - now.top,
                                             w.maximized};
                const auto grown = window_size::grown_once(before, state.layout, area.work, area.dpi);
                if (grown != before && SetWindowPos(hwnd, nullptr, grown.x, grown.y, grown.width, grown.height,
                                                    SWP_NOZORDER | SWP_NOACTIVATE)) {
                    // Saved at once with the layout, so a window that doesn't close normally keeps it.
                    if (GetWindowPlacement(hwnd, &wp)) {
                        const RECT& n = wp.rcNormalPosition;
                        state.window =
                            WindowPlacement{n.left, n.top, n.right - n.left, n.bottom - n.top, before.maximized};
                    }
                }
            }
        }
    }
    if (state.layout >= window_size::layout) return false;
    state.layout = window_size::layout;
    return true;
}

// Whether `p` (the process --restart names) is the old window that started this one, before it is
// waited for and ended. Its PID may already be another program's, once the old window left before
// this one got here (or a hand-typed one): that one was created after this process, or runs
// another program.
bool is_old_window(HANDLE p) {
    FILETIME created{};
    FILETIME mine{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(p, &created, &exited, &kernel, &user) ||
        !GetProcessTimes(GetCurrentProcess(), &mine, &exited, &kernel, &user) ||
        CompareFileTime(&created, &mine) >= 0) {
        return false;
    }
    std::wstring image(32768, L'\0');
    auto size = static_cast<DWORD>(image.size());
    if (QueryFullProcessImageNameW(p, 0, image.data(), &size) == 0) return false;
    image.resize(size);
    const std::filesystem::path program(image);
    const auto name = util::to_lower(util::path_to_utf8(program.filename()));
    if (name != "grab-gui.exe" && name != "grab-gui.exe.old") return false;
    const auto here = util::self_exe_path().parent_path();
    std::error_code ec;
    return update::same_dir(util::path_to_utf8(program.parent_path()), util::path_to_utf8(here)) ||
           std::filesystem::equivalent(program.parent_path(), here, ec);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command_line, int show) {
    // Before any thread starts: server secrets a 0.19 window left in the environment it handed on.
    proc::drop_inherited_server_variables();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // One window per configuration (%APPDATA%\grab, or GRAB_CONFIG's folder): a second launch
    // brings that window to the front, even from the tray. Its handle is published in a small
    // named shared-memory slot next to the mutex.
    const std::wstring key = util::to_wide(config_key(default_grab_config_path().parent_path()));
    HANDLE mutex = CreateMutexW(nullptr, TRUE, (std::wstring(instance_mutex) + key).c_str());
    bool already_running = mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS;
    // "--restart PID": started by an update's "Restart grab" while the old window (PID) is
    // closing. Wait until that process is gone, not merely its lock, so the programs it ran can
    // be deleted next, instead of handing over to it. It ends within update::gui_exit_deadline; one
    // still there after gui_exit_wait (a grab 0.20 window, which has no deadline and took a minute
    // with a login stuck) is ended here: it asked for this restart and saved its queue first.
    if (const auto restart = std::wstring_view(command_line).find(L"--restart"); restart != std::wstring_view::npos) {
        const DWORD old_pid = static_cast<DWORD>(std::wcstoul(command_line + restart + 9, nullptr, 10));
        constexpr DWORD access = SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION;
        if (HANDLE old = old_pid != 0 ? OpenProcess(access, FALSE, old_pid) : nullptr; old != nullptr) {
            const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(update::gui_exit_wait);
            if (is_old_window(old) && WaitForSingleObject(old, static_cast<DWORD>(wait.count())) == WAIT_TIMEOUT) {
                TerminateProcess(old, 1);
                WaitForSingleObject(old, 5000);
            }
            CloseHandle(old);
        }
        // Gone, it left the lock behind (abandoned); held, it is another window's, which takes over.
        if (already_running) {
            const DWORD waited = WaitForSingleObject(mutex, 5000);
            already_running = waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED;
        }
    }
    HANDLE slot = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(std::uint64_t),
                                     (std::wstring(instance_slot) + key).c_str());
    auto* published = slot != nullptr
                          ? static_cast<std::uint64_t*>(MapViewOfFile(slot, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(std::uint64_t)))
                          : nullptr;
    // The window there is closing (quit: a stopped copy may take up to its piece's time): wait for
    // that process to end, then start here, as after a restart.
    if (already_running && published != nullptr && (*published & slot_closing) != 0) {
        const auto pid = static_cast<DWORD>(*published & 0xffff'ffffU);
        if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, pid); old != nullptr) {
            const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(closing_most);
            WaitForSingleObject(old, static_cast<DWORD>(wait.count()));
            CloseHandle(old);
        }
        const DWORD waited = WaitForSingleObject(mutex, 5000);
        already_running = waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED;
    }
    if (already_running) {
        if (published != nullptr && *published != 0 && (*published & slot_closing) == 0) {
            HWND existing = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(*published));
            DWORD pid = 0;
            GetWindowThreadProcessId(existing, &pid);
            AllowSetForegroundWindow(pid); // this launch owns the foreground; hand it over
            PostMessageW(existing, wm_show, 0, 0);
        }
        return 0;
    }

    // An update replaced programs while they ran; the old ones can go now that this is the only
    // grab-gui (one restarted after a portable update waited for the old window above), and so can
    // the rclone.exe grab 0.20 and earlier shipped.
    update::clean_up_at_start();

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    // Windows' theme for now: apply_theme follows Settings → Appearance once gui.json is read.
    const bool dark = system_uses_dark_theme();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, L"APP_ICON");
    if (wc.hIcon == nullptr) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = CreateSolidBrush(background_color(dark));
    wc.lpszClassName = window_class;
    RegisterClassExW(&wc);

    g.wm_close_for_update = RegisterWindowMessageW(update::gui_close_request);
    // Without a saved place (or with one on a monitor gone since), the window opens at the
    // default size in the middle of the primary monitor's work area.
    const auto primary = monitor_area(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    const auto initial = window_size::default_window(primary.work, primary.dpi);
    g.hwnd = CreateWindowExW(0, window_class, L"grab", WS_OVERLAPPEDWINDOW, initial.x, initial.y, initial.width,
                             initial.height, nullptr, nullptr, instance, nullptr);
    if (g.hwnd == nullptr) return 1;
    if (published != nullptr) *published = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(g.hwnd));
    g.published = published;

    gui::App::Host host;
    host.hwnd = g.hwnd;
    host.post = [](std::string json) {
        auto* payload = new std::string(std::move(json));
        post_to_ui(wm_post_json, payload, [payload] { delete payload; });
    };
    host.defer = [](std::function<void()> fn) {
        auto* payload = new std::function<void()>(std::move(fn));
        post_to_ui(wm_run, payload, [payload] { delete payload; });
    };
    host.on_finished = [defer = host.defer](const std::string& name, bool ok, const std::string& error, bool up, bool quiet) {
        defer([name = std::string(name), ok, error = std::string(error), up, quiet] {
            if (g.hwnd != nullptr) on_download_finished(g.hwnd, name, ok, error, up, quiet);
        });
    };
    host.on_move_ended = [defer = host.defer](const std::string& title, const std::string& text, bool ok) {
        defer([title, text, ok] {
            if (g.hwnd != nullptr) on_move_finished(g.hwnd, title, text, ok);
        });
    };
    host.on_change_ended = [defer = host.defer](const std::string& what, bool ok, const std::string& said) {
        defer([what, ok, said] {
            if (g.hwnd != nullptr) on_change_finished(g.hwnd, what, ok, said);
        });
    };
    // Posted: App's teardown must not run inside the App call that asked for it (review G138).
    host.quit = [] {
        if (g.hwnd != nullptr) PostMessageW(g.hwnd, wm_quit, 0, 0);
    };
    host.theme_changed = [] {
        if (g.hwnd != nullptr) apply_theme(g.hwnd);
    };
    host.webview_version = [] { return g.webview.browser_version(); };
    // The queue's end (AFTER-DOWNLOAD.md part B), all on the UI thread: the act, keep-awake, the tray.
    host.power = [](queue_end::Action a) {
        if (g.hwnd != nullptr) on_power(g.hwnd, a);
    };
    host.busy_changed = [](bool) { follow_awake(); };
    host.when_done = [](const gui::App::WhenDone& w) {
        if (g.hwnd != nullptr) on_when_done(g.hwnd, w);
    };
    g.app = std::make_unique<gui::App>(std::move(host), default_grab_config_path(),
                                       state_dir(default_grab_config_path()) / "gui.json");

    if (place_window(g.hwnd, g.app->state(), show)) g.app->save_state();
    apply_theme(g.hwnd);
    ShowWindow(g.hwnd, show);
    UpdateWindow(g.hwnd);

    // Lets an installer's Restart Manager start grab-gui again after an update; not after a
    // crash, hang or reboot.
    RegisterApplicationRestart(L"", RESTART_NO_CRASH | RESTART_NO_HANG | RESTART_NO_REBOOT);

    g.wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    auto icon = [&](int metric) {
        const int size = GetSystemMetricsForDpi(metric, GetDpiForWindow(g.hwnd));
        return static_cast<HICON>(LoadImageW(instance, L"APP_ICON", IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
    };
    g.tip = L"grab";
    g.tray.add(g.hwnd, icon(SM_CXSMICON), icon(SM_CXICON), g.tip);
    SetTimer(g.hwnd, timer_tray, 1000, nullptr);
    SetTimer(g.hwnd, timer_flush, 250, nullptr);

    gui::WebViewHost::Options options;
    // %LOCALAPPDATA% read as UTF-8 (G140): read in the ANSI code page, a profile folder such as
    // C:\Users\გიორგი became C:\Users\áƒ’..., which can't be created, and the window never opened.
    options.user_data_dir = (util::local_data_home() / "grab" / "WebView2").wstring();
    options.dev_ui_dir = util::to_wide(util::getenv_utf8("GRAB_UI_DIR").value_or(""));
#ifndef NDEBUG
    options.dev_tools = true;
#endif
    // The saved theme from the first paint on (apply_theme set the rest above).
    options.background = background_color(theme_is_dark(current_theme(), system_uses_dark_theme()));
    options.color_scheme = color_scheme(current_theme());
    options.profile_name = util::to_wide(webview_profile(default_grab_config_path()));
    // The viewer's previews come from the app, which answers on a worker thread.
    options.on_preview = [](const std::string& url, std::function<void(gui::WebResource)> reply) {
        if (g.app) g.app->preview_request(url, std::move(reply));
        else reply(preview::failed(503, "not ready"));
    };
    options.defer = [](std::function<void()> fn) {
        auto* payload = new std::function<void()>(std::move(fn));
        post_to_ui(wm_run, payload, [payload] { delete payload; });
    };
    g.webview.start(
        g.hwnd, std::move(options), [](const std::string& json, std::vector<std::filesystem::path> paths) {
            if (g.app) g.app->on_message(json, std::move(paths));
        },
        [](HRESULT hr) {
            if (FAILED(hr)) show_webview_error(g.hwnd, hr);
            // Now it is known whether the runtime took the colour scheme (follows_theme).
            else apply_theme(g.hwnd);
        });

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    g.published = nullptr;
    if (published != nullptr) UnmapViewOfFile(published);
    if (slot != nullptr) CloseHandle(slot);
    if (mutex != nullptr) CloseHandle(mutex);
    return static_cast<int>(msg.wParam);
}
