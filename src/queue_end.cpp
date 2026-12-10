#include "queue_end.hpp"

#include "progress_line.hpp"

#include <array>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::queue_end {

namespace {

constexpr std::array<std::pair<Action, std::string_view>, 5> names = {{
    {Action::none, "none"},
    {Action::close, "close"},
    {Action::sleep, "sleep"},
    {Action::hibernate, "hibernate"},
    {Action::shutdown, "shutdown"},
}};

// Nothing armed any more (decision 6: once, then off).
void disarm(State& s) {
    s.action = Action::none;
    s.countdown.reset();
    s.ended = false;
    s.user_last = false;
}

// "going to sleep", "going to hibernate", "shutting down", "closing": the tip's.
std::string_view going_tip(Action a) {
    switch (a) {
    case Action::close: return "closing";
    case Action::sleep: return "going to sleep";
    case Action::hibernate: return "going to hibernate";
    case Action::shutdown: return "shutting down";
    case Action::none: break;
    }
    return {};
}

// "then sleep", "then hibernate", "then shut down", "then close".
std::string_view then_words(Action a) {
    switch (a) {
    case Action::close: return "then close";
    case Action::sleep: return "then sleep";
    case Action::hibernate: return "then hibernate";
    case Action::shutdown: return "then shut down";
    case Action::none: break;
    }
    return {};
}

} // namespace

std::string_view name(Action a) {
    for (const auto& [action, word] : names) {
        if (action == a) return word;
    }
    return "none";
}

std::optional<Action> parse(std::string_view word) {
    for (const auto& [action, w] : names) {
        if (w == word) return action;
    }
    return std::nullopt;
}

std::string_view label(Action a) {
    switch (a) {
    case Action::none: return "Do nothing";
    case Action::close: return "Close grab";
    case Action::sleep: return "Sleep";
    case Action::hibernate: return "Hibernate";
    case Action::shutdown: return "Shut down";
    }
    return "Do nothing";
}

Step step(State& s, const Inputs& in, Clock::time_point now) {
    const auto before = std::exchange(s.last_step, now);
    if (s.action == Action::none) return {};
    // Never late (3.15): the PC slept meanwhile (by someone's hand or by itself), grab stood still, or
    // the clock moved. Someone was at the PC, or the night is over: the choice is dropped whether a
    // countdown runs or not, so rows that fail when the PC wakes (their sessions gone) can't act.
    if (before && (now - *before > gap || *before - now > gap)) {
        const Action was = s.countdown ? s.countdown->action : s.action;
        disarm(s);
        return Step{.did = Did::dropped, .action = was};
    }
    // What happened since the last step. A user's stop and an end in the same step: the user's counts
    // (someone is at the PC).
    if (in.ended_by_itself) s.ended = true;
    if (in.by_user) s.user_last = true;
    else if (in.ended_by_itself) s.user_last = false;
    const bool busy = in.busy || in.other_busy;
    if (s.countdown) {
        if (busy) {
            const Action was = s.countdown->action;
            s.countdown.reset(); // the choice stays, and so does `ended`: the next end counts down again
            return Step{.did = Did::stopped, .action = was};
        }
        if (now >= s.countdown->ends) {
            const Action act = s.countdown->action;
            disarm(s);
            return Step{.did = Did::act, .action = act};
        }
        return {};
    }
    if (busy || !s.ended || s.user_last) return {};
    s.countdown = Countdown{.action = s.action, .started = now, .ends = now + s.length};
    return Step{.did = Did::started, .action = s.action};
}

void choose(State& s, Action a, Clock::time_point now) {
    if (a == Action::none) {
        disarm(s);
        return;
    }
    if (s.countdown) {
        // Another action in the countdown's place, at the same time.
        s.action = a;
        s.countdown->action = a;
        return;
    }
    if (s.action == a) return; // the same again: nothing new
    // Armed from now when nothing was; another action while one is armed keeps what ended meanwhile.
    if (s.action == Action::none) {
        s.ended = false;
        s.user_last = false;
    }
    s.action = a;
    s.armed_at = now;
}

bool cancel(State& s) {
    const bool was = s.countdown.has_value();
    disarm(s);
    return was;
}

Action now(State& s) {
    if (!s.countdown) return Action::none;
    const Action a = s.countdown->action;
    disarm(s);
    return a;
}

bool suspended(State& s) {
    if (s.action == Action::none) return false;
    disarm(s);
    return true;
}

std::optional<int> seconds_left(const State& s, Clock::time_point now) {
    if (!s.countdown) return std::nullopt;
    if (now >= s.countdown->ends) return 0;
    return static_cast<int>(std::chrono::ceil<std::chrono::seconds>(s.countdown->ends - now).count());
}

std::string time_left(int seconds) { return progress::duration(seconds); }

std::string tip(const std::string& base, Action armed, std::optional<Action> counting, int seconds) {
    if (counting && *counting != Action::none) return std::format("grab: {} in {}", going_tip(*counting), time_left(seconds));
    if (armed == Action::none) return base;
    if (base == "grab") return std::format("grab: {}", then_words(armed));
    return std::format("{}; {}", base, then_words(armed));
}

std::string cancel_words(Action a) {
    switch (a) {
    case Action::close: return "Cancel closing";
    case Action::sleep: return "Cancel sleep";
    case Action::hibernate: return "Cancel hibernate";
    case Action::shutdown: return "Cancel shut down";
    case Action::none: break;
    }
    return "Cancel";
}

std::string now_words(Action a) {
    switch (a) {
    case Action::close: return "Close now";
    case Action::sleep: return "Sleep now";
    case Action::hibernate: return "Hibernate now";
    case Action::shutdown: return "Shut down now";
    case Action::none: break;
    }
    return {};
}

std::string going(Action a, int seconds) {
    switch (a) {
    case Action::close: return std::format("grab closes in {}", time_left(seconds));
    case Action::sleep: return std::format("the PC goes to sleep in {}", time_left(seconds));
    case Action::hibernate: return std::format("the PC hibernates in {}", time_left(seconds));
    case Action::shutdown: return std::format("the PC shuts down in {}", time_left(seconds));
    case Action::none: break;
    }
    return {};
}

std::string refused_words(Action a, std::string_view why) {
    const std::string_view what = a == Action::hibernate  ? "hibernate the PC"
                                  : a == Action::shutdown ? "shut down the PC"
                                  : a == Action::close    ? "close"
                                                          : "put the PC to sleep";
    std::string reason(why);
    while (!reason.empty() && (reason.back() == '.' || reason.back() == ' ')) reason.pop_back();
    return reason.empty() ? std::format("Windows didn't let grab {}.", what) : std::format("Windows didn't let grab {}: {}.", what, reason);
}

std::string summary_words(const Summary& s) {
    std::string counts;
    auto add = [&](int n, std::string_view what) {
        if (n <= 0) return;
        counts += std::format("{}{} {}", counts.empty() ? "" : ", ", n, what);
    };
    add(s.downloaded, "downloaded");
    add(s.uploaded, "uploaded");
    add(s.failed, "failed");
    return counts.empty() ? std::string("The queue is done.") : std::format("The queue is done. {}.", counts);
}

std::vector<std::string> notes(const Summary& s) {
    std::vector<std::string> out;
    if (s.streaming) out.emplace_back("Play is still streaming.");
    if (s.waiting_answer == 1) out.emplace_back("1 download waits for your answer.");
    else if (s.waiting_answer > 1) out.push_back(std::format("{} downloads wait for your answer.", s.waiting_answer));
    return out;
}

} // namespace grab::queue_end
