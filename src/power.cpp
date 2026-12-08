#include "power.hpp"

#include "queue_end.hpp"
#include "util.hpp"

#include <chrono>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::power {

Offers offers(const Caps& c) {
    if (!c.privilege) {
        const Offer none{.offered = false, .ready = false, .why = std::string(no_right_words)};
        return Offers{.sleep = none, .hibernate = none, .shutdown = none};
    }
    Offers o;
    o.sleep = c.sleep_states ? Offer{.offered = true, .ready = true, .why = {}}
                             : Offer{.offered = false,
                                     .ready = false,
                                     .why = std::string(c.modern_standby ? standby_words : no_sleep_words)};
    o.hibernate = c.hibernate_state && c.hiber_file
                      ? Offer{.offered = true, .ready = true, .why = {}}
                      : Offer{.offered = false,
                              .ready = false,
                              .why = std::string(c.hibernate_state ? hibernation_off_words : no_hibernate_words)};
    o.shutdown = !c.shutdown ? Offer{.offered = false, .ready = false, .why = std::string(no_shutdown_words)}
                 : c.others  ? Offer{.offered = true, .ready = false, .why = std::string(someone_else_words)}
                             : Offer{.offered = true, .ready = true, .why = {}};
    return o;
}

Offer offer(const Offers& o, queue_end::Action a) {
    switch (a) {
    case queue_end::Action::sleep: return o.sleep;
    case queue_end::Action::hibernate: return o.hibernate;
    case queue_end::Action::shutdown: return o.shutdown;
    case queue_end::Action::none:
    case queue_end::Action::close: break;
    }
    return Offer{.offered = true, .ready = true, .why = {}};
}

Caps test_caps(std::string_view list) {
    Caps c{.sleep_states = false,
           .modern_standby = false,
           .hibernate_state = false,
           .hiber_file = false,
           .privilege = true,
           .others = false,
           .shutdown = false};
    for (const auto& word : util::split(list, ',')) {
        if (word == "sleep") {
            c.sleep_states = true;
        } else if (word == "hibernate") {
            c.hibernate_state = true;
            c.hiber_file = true;
        } else if (word == "shutdown") {
            c.shutdown = true;
        } else if (word == "others") {
            c.others = true;
        } else if (word == "standby") {
            c.modern_standby = true;
        } else if (word == "noright") {
            c.privilege = false;
        }
    }
    return c;
}

bool no_power(const std::optional<std::string>& value) { return value && !value->empty() && *value != "0"; }

Way way(const Seam& seam) {
    if (seam.debug) return seam.test_power && !seam.test_power->empty() ? Way::test_file : Way::log_only;
    return no_power(seam.no_power) ? Way::log_only : Way::act;
}

std::string test_line(queue_end::Action a, queue_end::Clock::time_point when) {
    const std::time_t t = queue_end::Clock::to_time_t(when);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0) return std::string(queue_end::name(a));
#else
    if (localtime_r(&t, &tm) == nullptr) return std::string(queue_end::name(a));
#endif
    return std::format("{} {:04}-{:02}-{:02}T{:02}:{:02}:{:02}", queue_end::name(a), tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                       tm.tm_hour, tm.tm_min, tm.tm_sec);
}

#ifdef _WIN32

BusyMark::~BusyMark() { hold(false); }

void BusyMark::hold(bool busy) {
    if (busy && handle_ == nullptr) {
        // The first grab makes it, the others open the same one; nobody owns it.
        handle_ = CreateMutexW(nullptr, FALSE, name_.c_str());
    } else if (!busy && handle_ != nullptr) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
}

bool BusyMark::other() const {
    if (handle_ != nullptr) return false;
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name_.c_str());
    // Not there: no other grab is busy. There but not ours to open (a grab under another token): busy.
    if (h == nullptr) return GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(h);
    return true;
}

KeepAwake::~KeepAwake() {
    set(false);
    if (request_ != nullptr) CloseHandle(request_);
}

bool KeepAwake::set(bool on, std::string* failed) {
    if (on == on_) return false;
    if (on && request_ == nullptr) {
        REASON_CONTEXT context{};
        context.Version = POWER_REQUEST_CONTEXT_VERSION;
        context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
        context.Reason.SimpleReasonString = reason_.data();
        HANDLE h = PowerCreateRequest(&context);
        if (h == INVALID_HANDLE_VALUE || h == nullptr) {
            if (failed != nullptr) *failed = util::error_message(GetLastError());
            return false;
        }
        request_ = h;
    }
    if (on) {
        if (!PowerSetRequest(request_, PowerRequestSystemRequired)) {
            if (failed != nullptr) *failed = util::error_message(GetLastError());
            return false;
        }
    } else if (request_ != nullptr) {
        PowerClearRequest(request_, PowerRequestSystemRequired);
    }
    on_ = on;
    return true;
}

#else

BusyMark::~BusyMark() = default;
void BusyMark::hold(bool) {}
bool BusyMark::other() const { return false; }
KeepAwake::~KeepAwake() = default;
bool KeepAwake::set(bool, std::string*) { return false; }

#endif

} // namespace grab::power
