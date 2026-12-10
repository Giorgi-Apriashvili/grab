#pragma once

// What this PC can do when the queue ends, and what grab asks of Windows while it works
// (AFTER-DOWNLOAD.md 3.13, 3.16, 3.18). Nothing here can change the PC's power state: the act and the
// two questions to Windows (its power capabilities and the signed-in sessions) are in
// src/power_act.cpp, which only the two programs compile (never grab_core, so never grab_tests), and
// the `power-guard` test fails if any other source names a call that could.
//
// - Caps: the answers, as a struct the tests fill by hand; offers() turns them into the choices shown.
// - way(): how an act goes, by the seam (3.18): a debug build never acts (a line in GRAB_TEST_POWER's
//   file, else grab.log), and GRAB_NO_POWER stops any build (a line in grab.log).
// - BusyMark: Local\grab-busy, held while a grab program is busy, so another grab's queue end waits
//   (3.12).
// - KeepAwake: the request that keeps the PC from sleeping for being idle while grab is busy (3.16),
//   or counts down to its queue-end act; awake_reason says which, KeepAwakeFor follows it.

#include "queue_end.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace grab::power {

// What Windows says of this PC and of grab's account.
struct Caps {
    bool sleep_states = false;    // it has a sleep state (S1, S2 or S3)
    bool modern_standby = false;  // it uses Modern Standby
    bool hibernate_state = false; // it has a hibernate state (S4)
    bool hiber_file = false;      // and hibernation is on (its file is there)
    bool privilege = false;       // grab's account may shut the PC down (the privilege is in its token)
    bool others = false;          // someone else is signed in to this PC now
    bool shutdown = true;         // it can shut down (every PC can; only GRAB_TEST_POWER_CAPS says not)
    bool operator==(const Caps&) const = default;
};

// One action as the choices show it: offered (shown at all), ready (can be chosen now; greyed when
// offered but not ready), and why not (the tooltip in its place).
struct Offer {
    bool offered = false;
    bool ready = false;
    std::string why;
    bool operator==(const Offer&) const = default;
};
struct Offers {
    Offer sleep;
    Offer hibernate;
    Offer shutdown;
    bool operator==(const Offers&) const = default;
};
// Sleep needs a sleep state; Hibernate a hibernate state with hibernation on; all three the privilege;
// Shut down nobody else signed in (else greyed). Do nothing and Close grab are always there.
[[nodiscard]] Offers offers(const Caps& c);
// The offer of `a` (Do nothing and Close grab: always offered and ready).
[[nodiscard]] Offer offer(const Offers& o, queue_end::Action a);

inline constexpr std::string_view no_right_words = "Windows doesn't let this account shut down or sleep the PC.";
inline constexpr std::string_view standby_words = "This PC uses Modern Standby; grab can't put it to sleep.";
inline constexpr std::string_view no_sleep_words = "This PC can't sleep.";
inline constexpr std::string_view hibernation_off_words = "Hibernation is off on this PC.";
inline constexpr std::string_view no_hibernate_words = "This PC can't hibernate.";
inline constexpr std::string_view someone_else_words = "Someone else is signed in to this PC, so grab won't shut it down.";
inline constexpr std::string_view no_shutdown_words = "This PC can't shut down."; // GRAB_TEST_POWER_CAPS only

// Debug builds' GRAB_TEST_POWER_CAPS (3.18): the actions this PC "can" do, by name, comma-separated
// ("sleep,hibernate,shutdown"; "" none), with the account's right to them; "others" adds someone else
// signed in, "standby" Modern Standby, "noright" takes the right away. Unknown words are ignored.
[[nodiscard]] Caps test_caps(std::string_view list);

// How an act goes (3.18's locks), from the build and the environment.
enum class Way {
    act,       // a release build without GRAB_NO_POWER: the real call
    test_file, // a debug build with GRAB_TEST_POWER: one line in that file
    log_only,  // a debug build without it, or GRAB_NO_POWER: one line in grab.log
};
struct Seam {
    bool debug = false;
    std::optional<std::string> no_power;   // GRAB_NO_POWER
    std::optional<std::string> test_power; // GRAB_TEST_POWER (read by debug builds only)
};
[[nodiscard]] Way way(const Seam& seam);
// Whether GRAB_NO_POWER says nothing acts: any value but "" and "0".
[[nodiscard]] bool no_power(const std::optional<std::string>& value);
// The test file's line: "sleep 2026-12-04T23:10:05" (local time).
[[nodiscard]] std::string test_line(queue_end::Action a, queue_end::Clock::time_point when);

// Local\grab-busy (3.12): each grab program holds a handle to it while it is busy, and closes it
// when it isn't. Nobody waits on it or owns it: only whether it exists is used, and Windows keeps it
// for as long as any handle to it is open, so a grab that crashes or is killed takes its part with it.
inline constexpr std::wstring_view busy_mark_name = L"Local\\grab-busy";
class BusyMark {
public:
    explicit BusyMark(std::wstring name = std::wstring(busy_mark_name)) : name_(std::move(name)) {}
    ~BusyMark();
    BusyMark(const BusyMark&) = delete;
    BusyMark& operator=(const BusyMark&) = delete;
    // Busy: the handle is opened (made when no other grab holds one), else closed.
    void hold(bool busy);
    [[nodiscard]] bool held() const { return handle_ != nullptr; }
    // Whether another grab holds it now. Asked only while this one doesn't (false while it does).
    [[nodiscard]] bool other() const;

private:
    std::wstring name_;
    void* handle_ = nullptr;
};

// Keep-awake's reason while grab is busy (3.16): transfers, a Move, a Browse change, an update.
inline constexpr std::wstring_view busy_reason = L"grab is downloading";

// Keep-awake (3.16): a power request that the system stays on (never the display: the screen may
// turn off), with a reason Windows shows in `powercfg /requests`. It can't stop a sleep someone
// starts (the lid, the power button, Start).
class KeepAwake {
public:
    explicit KeepAwake(std::wstring reason = std::wstring(busy_reason)) : reason_(std::move(reason)) {}
    ~KeepAwake();
    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;
    // On or off. Whether it changed; `failed` says why turning it on didn't work (it stays off).
    bool set(bool on, std::string* failed = nullptr);
    [[nodiscard]] bool on() const { return on_; }

private:
    std::wstring reason_;
    void* request_ = nullptr;
    bool on_ = false;
};

// Why grab keeps the PC awake now, as `powercfg /requests` shows it; "" when it doesn't. Only with
// Settings' Keep the PC awake on (`keep_awake`): while grab is busy, busy_reason; else while a
// queue-end countdown runs (`counting`: its action), "grab is counting down to sleep" ("... to
// close", "... to hibernate", "... to shut down"), so Windows' own idle sleep can't cut it short (on
// waking, grab would drop the choice: 3.15). The act itself is never held (the caller lets go first).
[[nodiscard]] std::wstring awake_reason(bool keep_awake, bool busy, std::optional<queue_end::Action> counting);

// The keep-awake request for one reason at a time (awake_reason's): the window's, busy or counting
// down, and the grab command's countdown. A new reason's request goes on before the old one's goes
// off, so the PC is never left without one between them (the queue ending into its countdown, busy
// again during one, another action chosen during one); "" lets go. grab.log says each change:
// "power keep awake on <reason>", "... off <reason>", "... failed <why>" (nothing is held then; the
// next change tries again).
class KeepAwakeFor {
public:
    // Turns the request for `reason` on or off: whether it changed, and why turning it on failed. By
    // default a KeepAwake per reason (Windows keeps a request's reason from its making); the tests
    // pass their own.
    using Request = std::function<bool(const std::wstring& reason, bool on, std::string* failed)>;
    explicit KeepAwakeFor(Request request = {});
    ~KeepAwakeFor();
    KeepAwakeFor(const KeepAwakeFor&) = delete;
    KeepAwakeFor& operator=(const KeepAwakeFor&) = delete;
    void follow(const std::wstring& reason);
    // The reason followed now ("" none).
    [[nodiscard]] const std::wstring& reason() const { return reason_; }

private:
    Request request_;
    std::map<std::wstring, KeepAwake, std::less<>> made_; // the default Request's, one per reason
    std::wstring reason_;
};

} // namespace grab::power
