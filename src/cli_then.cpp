#include "cli_then.hpp"

#include "gui_state.hpp"
#include "log.hpp"
#include "power.hpp"
#include "process.hpp"
#include "queue_end.hpp"
#include "util.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab::cli_then {

namespace {

using queue_end::Action;
using queue_end::Did;

// "going to sleep", "going to hibernate", "shutting down".
std::string_view doing(Action a) {
    switch (a) {
    case Action::hibernate: return "going to hibernate";
    case Action::shutdown: return "shutting down";
    case Action::sleep:
    case Action::none:
    case Action::close: break;
    }
    return "going to sleep";
}

// "put it to sleep", "hibernate it", "shut it down".
std::string_view doing_it(Action a) {
    switch (a) {
    case Action::hibernate: return "hibernate it";
    case Action::shutdown: return "shut it down";
    case Action::sleep:
    case Action::none:
    case Action::close: break;
    }
    return "put it to sleep";
}

// One of power.hpp's sentences inside the command's line: no full stop, and a small first letter
// unless it starts with a name ("Windows").
std::string clause(std::string_view sentence) {
    std::string out(sentence);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (!out.empty() && !out.starts_with("Windows")) {
        out.front() = static_cast<char>(std::tolower(static_cast<unsigned char>(out.front())));
    }
    return out;
}

} // namespace

Busy::Busy(bool keep_awake, std::wstring name, Awake awake)
    : mark_(std::move(name)), keep_awake_(keep_awake), awake_(std::move(awake)) {
    if (!awake_) awake_ = [this](bool on, std::string* failed) { return request_.set(on, failed); };
}

Busy::~Busy() { hold(false); }

void Busy::hold(bool busy) {
    mark_.hold(busy);
    if (!keep_awake_) return;
    std::string failed;
    if (awake_(busy, &failed)) {
        log::write("power", {"keep awake", busy ? "on" : "off", util::to_utf8(power::busy_reason)});
    }
    else if (!failed.empty()) log::write("power", {"keep awake", "failed", failed});
}

Asking::Asking(Busy* busy) : busy_(busy != nullptr && busy->held() ? busy : nullptr) {
    if (busy_ != nullptr) busy_->hold(false);
}

Asking::~Asking() {
    if (busy_ != nullptr) busy_->hold(true);
}

bool goes_on(const RunEnd& end) { return end.reached && !end.dry_run && !end.stopped && !end.quit && !end.slept; }

After after(const RunEnd& end, bool dry_run_flag) {
    if (end.dry_run || dry_run_flag) return end.reached ? After::dry_run_line : After::nothing;
    if (goes_on(end)) return After::count_down;
    RunEnd awake = end;
    awake.slept = false;
    return end.slept && goes_on(awake) ? After::slept : After::nothing;
}

void SleepWatch::step(queue_end::Clock::time_point now) {
    if (last_ && (now - *last_ > queue_end::gap || *last_ - now > queue_end::gap)) slept_ = true;
    last_ = now;
}

std::string slept_words(Action a) {
    return std::format("grab: the PC slept during the run, or its clock moved: grab won't {} now", doing_it(a));
}

std::chrono::seconds countdown_setting(const std::filesystem::path& gui_json) {
    const auto saved = read_gui_state(gui_json);
    return saved && *saved ? (*saved)->queue_end_countdown : queue_end::countdown_default;
}

bool keep_awake_setting(const std::filesystem::path& gui_json) {
    const auto saved = read_gui_state(gui_json);
    return saved && *saved ? (*saved)->keep_awake : GuiState{}.keep_awake;
}

std::chrono::seconds countdown_length(std::chrono::seconds setting, const std::optional<std::string>& test) {
    if (!test) return setting;
    const char* const end = test->data() + test->size();
    int n = 0;
    const auto [ptr, ec] = std::from_chars(test->data(), end, n);
    if (ec != std::errc{} || ptr != end || n <= 0) return setting;
    return std::chrono::seconds(std::min(n, 3600));
}

std::optional<std::string> refused(Action a, const power::Caps& caps) {
    const power::Offer o = power::offer(power::offers(caps), a);
    if (o.offered && o.ready) return std::nullopt;
    const std::string why = o.why == power::hibernation_off_words ? std::string("this PC can't hibernate (hibernation is off)")
                                                                   : clause(o.why);
    return std::format("--then {}: {}", queue_end::name(a), why);
}

std::string dry_run_words(Action a) { return std::format("then: {}", queue_end::name(a)); }

Ended count_down(Action a, int code, const World& w) {
    const std::string what(queue_end::name(a));
    // The run's exit code first: a shut down may leave no later line, and a sleep's comes after waking.
    w.log({"run ended", std::format("exit code {}", code), "then " + what});
    queue_end::State s;
    queue_end::choose(s, a, w.now());
    bool first = true;        // the run's end: the step that counts as a row ended by itself
    bool waiting = false;     // "waiting for grab's window to finish" said, and no countdown since
    std::optional<int> shown; // the countdown's seconds on the live line
    bool keep_awake = false;  // the window's Keep the PC awake, as the countdown starts
    std::wstring held;        // the keep-awake request's reason told to `w.awake` ("" none)
    const auto hold = [&](const std::wstring& reason) {
        if (reason == held) return;
        held = reason;
        w.awake(reason);
    };
    // However it ends, nothing stays held: before the act above all (main.cpp acts once this returns).
    const auto ended = [&](Ended how) {
        hold({});
        return how;
    };
    // The live line's last words when it shows, else a line of their own.
    const auto end_with = [&](const std::string& words) {
        if (shown) w.finish(words);
        else w.line("grab: " + words);
    };
    // Shut down while someone else is signed in would end their session (3.13): dropped.
    const auto someone_else = [&] {
        if (a != Action::shutdown || !w.others_signed_in()) return false;
        end_with(clause(power::someone_else_words));
        w.log({"dropped", "someone else is signed in"});
        return true;
    };
    for (;;) {
        if (w.stopped()) {
            end_with("cancelled: the PC stays on");
            w.log({"countdown cancelled", "Ctrl+C"});
            return ended(Ended::cancelled);
        }
        const bool other = w.other_busy();
        const auto now = w.now();
        // The length (and Keep the PC awake) as this countdown starts: nothing counting and nothing
        // busy, the step starts one.
        if (!s.countdown && !other) {
            s.length = w.length();
            keep_awake = w.keep_awake();
        }
        const queue_end::Inputs in{.busy = false, .other_busy = other, .ended_by_itself = first, .by_user = false};
        const auto st = queue_end::step(s, in, now);
        first = false;
        switch (st.did) {
        case Did::dropped:
            end_with(std::format("the PC slept meanwhile, or its clock moved: grab won't {} now", doing_it(a)));
            w.log({"dropped", "the steps more than 10 s apart: the PC slept, or the clock moved"});
            return ended(Ended::dropped);
        case Did::act:
            if (someone_else()) return ended(Ended::someone_else);
            end_with(std::format("{} now", doing(a)));
            w.log({"ended", what});
            return ended(Ended::act);
        case Did::started:
            if (someone_else()) return ended(Ended::someone_else);
            // Kept awake while it runs: Windows' idle sleep would cut a long one short (3.15).
            hold(power::awake_reason(keep_awake, false, a));
            w.line(std::format("grab: {} in {}; Ctrl+C cancels", doing(a),
                               queue_end::time_left(queue_end::seconds_left(s, now).value_or(0))));
            w.log({"counting down", std::format("{} s", s.length.count()), what});
            waiting = false;
            shown.reset();
            break;
        case Did::stopped:
            // Another grab busy again: the next idle moment counts down from the start; that grab's
            // own request keeps the PC awake meanwhile.
            hold({});
            end_with("stopped: another grab is busy again");
            w.log({"countdown stopped", "another grab is busy"});
            shown.reset();
            waiting = false;
            break;
        case Did::nothing: break;
        }
        if (other && !waiting) {
            w.line("grab: waiting for grab's window to finish");
            w.log({"waiting for another grab"});
            waiting = true;
        }
        const auto left = queue_end::seconds_left(s, now);
        if (left && left != shown && st.did != Did::started) w.live(std::format("{} in {}", doing(a), queue_end::time_left(*left)));
        if (left) shown = left;
        // A step every second, and one at the countdown's end.
        auto wait = std::chrono::milliseconds(1000);
        if (s.countdown) {
            const auto to_end = std::chrono::ceil<std::chrono::milliseconds>(s.countdown->ends - now);
            wait = std::clamp(to_end, std::chrono::milliseconds(1), wait);
        }
        w.pause(wait);
    }
}

int exit_code(int first_failure, bool stopped) { return stopped ? proc::exit_stopped : first_failure; }

std::string acted_words(Action a, bool seam, bool debug, const std::string& refused) {
    if (!refused.empty()) return "grab: error: " + queue_end::refused_words(a, refused);
    if (seam) {
        return std::format("grab: {} not done: {}", queue_end::name(a), debug ? "a debug build never does it" : "GRAB_NO_POWER is set");
    }
    return {};
}

} // namespace grab::cli_then
