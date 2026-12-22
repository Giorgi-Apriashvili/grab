#include "refusal.hpp"

#include "conn_budget.hpp"
#include "local_name.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"

#include <chrono>
#include <cstddef>
#include <ctime>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace grab::refusal {

namespace {

} // namespace

std::string clock_time(std::chrono::system_clock::time_point at) {
    const std::time_t t = std::chrono::system_clock::to_time_t(at);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0) return {};
#else
    if (localtime_r(&t, &tm) == nullptr) return {};
#endif
    return std::format("{:02}:{:02}", tm.tm_hour, tm.tm_min);
}

std::string not_tried(std::string_view server, const ssh::Refused& r) {
    if (r.problem.stage != ssh::Stage::login) return "not tried: " + r.what;
    if (r.from == budget::From::jump_host) return std::format("not tried: {}: Edit the jump host, then Retry", r.what);
    return std::format("not tried: {}'s login was refused at {}: Edit the server, then Retry", local::shown(server), clock_time(r.at));
}

bool ends_run(const std::optional<ssh::Refused>& r, const ssh::Pool& pool) { return r.has_value() && pool.logged_in() == 0; }

std::string others_not_tried(std::size_t left, std::string_view noun) {
    if (left == 0) return {};
    if (left == 1) return std::format("; the other {} was not tried", noun);
    return std::format("; the other {} {}s were not tried", left, noun);
}

std::string_view cause(const ssh::Refused& r) {
    if (r.from == budget::From::jump_host) return "jump";
    if (r.problem.kind == ssh::Kind::host_key_changed) return "hostKeyChanged";
    if (r.problem.stage != ssh::Stage::login) return "hostKey";
    return "login";
}

std::string advice(budget::Failure kind, const ssh::Problem& problem, budget::From from) {
    switch (problem.kind) {
    case ssh::Kind::host_key_untrusted: return ". If the key is right, use Trust… in Settings";
    case ssh::Kind::host_key_changed:
    case ssh::Kind::host_key_unsupported: {
        // A pinned server's card has no Trust…: its own hint names what there is (ssh_words.hpp).
        std::string_view hint = problem.hint;
        if (hint.ends_with('.')) hint.remove_suffix(1);
        return hint.empty() ? std::string() : std::format(". {}", hint);
    }
    default: break;
    }
    const std::string edit = from == budget::From::jump_host ? ". Edit the jump host in Settings to try again"
                                                                  : ". Edit the server in Settings to try again";
    if (problem.stage == ssh::Stage::login && ssh::held(problem)) return edit;
    switch (problem.kind) { // what its details say, which another try finds again
    case ssh::Kind::no_secret:
    case ssh::Kind::key_public:
    case ssh::Kind::key_on_device:
    case ssh::Kind::key_unusable:
    case ssh::Kind::passphrase_needed:
    case ssh::Kind::passphrase_wrong: return edit;
    default: break;
    }
    if (kind == budget::Failure::fatal) return ". Test the server in Settings to try again";
    return {};
}

bool ask_again(const Shown& shown, std::string_view server, bool refused) {
    return !refused && shown.server == server && shown.answered == shown.asked && shown.unreached;
}

Said::End Said::ended(const std::string& server, const ssh::Refused& r, bool moved) {
    if (said_.emplace(server, r.at).second) return End{.words = std::nullopt, .notify = true};
    if (moved) return End{.words = std::nullopt, .notify = false};
    return End{.words = not_tried(server, r), .notify = false};
}

} // namespace grab::refusal
