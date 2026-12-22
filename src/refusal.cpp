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
    if (ssh::about_host_key(r.problem.kind)) return "not tried: " + key_in_row(server, r);
    if (r.problem.stage != ssh::Stage::login) return "not tried: " + r.what;
    if (r.from == budget::From::jump_host) return std::format("not tried: {}: Edit the jump host, then Retry", r.what);
    return std::format("not tried: {}'s login was refused at {}: Edit the server, then Retry", local::shown(server), clock_time(r.at));
}

std::string key_in_row(std::string_view server, const ssh::Refused& r) {
    const std::string whose = r.problem.jump.empty() ? local::shown(server) : "the jump host " + local::shown(r.problem.jump);
    return std::format("{}: Host key… on its card in Settings, then Retry",
                       r.problem.kind == ssh::Kind::host_key_changed ? std::format("{}'s host key has changed", whose)
                                                                     : std::format("grab can't check {}'s host key", whose));
}

std::string in_row(std::string error, std::string_view server, const ssh::Refused& r) {
    if (!ssh::about_host_key(r.problem.kind)) return error;
    const std::string said = key_in_row(server, r);
    if (const auto at = r.what.empty() ? std::string::npos : error.find(r.what); at != std::string::npos) {
        return error.replace(at, r.what.size(), said);
    }
    return error.empty() ? said : std::format("{}; {}", error, said);
}

bool ends_run(const std::optional<ssh::Refused>& r, const ssh::Pool& pool) { return r.has_value() && pool.logged_in() == 0; }

std::string others_not_tried(std::size_t left, std::string_view noun) {
    if (left == 0) return {};
    if (left == 1) return std::format("; the other {} was not tried", noun);
    return std::format("; the other {} {}s were not tried", left, noun);
}

std::string_view cause(const ssh::Refused& r) {
    const bool changed = r.problem.kind == ssh::Kind::host_key_changed;
    if (r.from == budget::From::jump_host) {
        if (!ssh::about_host_key(r.problem.kind)) return "jump";
        return changed ? "jumpKeyChanged" : "jumpKey";
    }
    if (changed) return "hostKeyChanged";
    if (r.problem.stage != ssh::Stage::login) return "hostKey";
    return "login";
}

std::string key_advice(const ssh::Problem& problem) {
    if (!ssh::about_host_key(problem.kind) && problem.kind != ssh::Kind::nothing_in_common) return {};
    // A pinned server's card has no Trust…: its own hint names what there is (ssh_words.hpp).
    std::string_view hint = problem.hint;
    if (hint.ends_with('.')) hint.remove_suffix(1);
    return hint.empty() ? std::string() : std::format(". {}", hint);
}

std::string advice(budget::Failure kind, const ssh::Problem& problem, budget::From from) {
    if (problem.kind == ssh::Kind::host_key_untrusted) return ". If the key is right, use Trust… in Settings";
    if (auto key = key_advice(problem); !key.empty() || ssh::about_host_key(problem.kind)) return key;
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
