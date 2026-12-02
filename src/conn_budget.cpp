#include "conn_budget.hpp"

#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace grab::budget {

bool is_storage_box(std::string_view host) {
    return util::to_lower(util::trim(host)).ends_with(".your-storagebox.de");
}

int default_budget(std::string_view host) { return is_storage_box(host) ? 14 : 12; }

int effective_budget(std::optional<int> configured, int default_value, std::optional<int> learned) {
    int b = configured && *configured >= 1 ? *configured : default_value;
    if (learned && *learned >= 1) b = std::min(b, *learned);
    return std::max(b, 1);
}

bool gate_words(std::string_view said) {
    const std::string words = util::to_lower(said);
    return words.contains("not allowed at this time") || words.contains("exceeded maxstartups");
}

bool openssh(std::string_view hello) {
    // "SSH-protoversion-softwareversion SP comments": the software after the second dash.
    if (!hello.starts_with("SSH-")) return false;
    const auto dash = hello.find('-', 4);
    return dash != std::string_view::npos && hello.substr(dash + 1).starts_with("OpenSSH");
}

std::string told(std::string_view server, const Refusal& refusal, const Verdict& verdict) {
    const std::string again =
        verdict.pause.count() > 0
            ? std::format("; trying again in {} s", std::chrono::ceil<std::chrono::seconds>(verdict.pause).count())
            : std::string();
    switch (verdict.lesson) {
    case Lesson::gate:
        if (!refusal.said.empty()) {
            return std::format("{} turned a login away (\"{}\": busy, or holding back this PC for a while){}", server,
                               refusal.said, again);
        }
        return std::format("{} dropped a connection before the login (its login gate, not a connection limit){}", server,
                           again);
    case Lesson::crowd:
        return std::format("{} turned away a login while {} other{} logging in: logging in one at a time{}", server,
                           refusal.others, refusal.others == 1 ? " was" : "s were", again);
    case Lesson::nothing_open:
        return std::format("{} turned away a connection while none of grab's were open (busy with other connections)",
                           server);
    case Lesson::candidate:
        return std::format("{} turned away a connection with {} open: if the next one is turned away too, grab uses {}{}",
                           server, refusal.open, refusal.open, again);
    case Lesson::confirmed:
        if (verdict.lowered) {
            return std::format("{} turned away a connection with {} open, twice: using {} from now on", server,
                               verdict.limit, verdict.limit);
        }
        return std::format("{} turned away a connection with {} open, twice: grab uses {} already{}", server,
                           refusal.open, verdict.limit, again);
    }
    return std::string(server);
}

std::string evidence(const Refusal& refusal) {
    std::string out = std::format("{} open · ", refusal.open);
    out += refusal.alone() ? std::string("alone")
                           : std::format("{} other{} connecting", refusal.others, refusal.others == 1 ? "" : "s");
    out += refusal.from == From::proxy       ? " · the proxy"
           : refusal.from == From::jump_host ? " · the jump host"
                                             : " · the server";
    if (refusal.from == From::server && refusal.before_hello) out += " · before its hello";
    if (!refusal.said.empty()) out += std::format(" · said \"{}\"", refusal.said);
    if (!refusal.hello.empty()) out += " · " + refusal.hello;
    return out;
}

Verdict Rule::refused(const Refusal& refusal, Clock::time_point started, int limit, Clock::time_point now) {
    limit = std::max(limit, 1);
    if (candidate_ && now - candidate_->at >= candidate_holds) candidate_.reset();
    Verdict v{.lesson = Lesson::nothing_open, .limit = limit, .lowered = false, .pause = {}, .one_at_a_time = false};
    // 1. A login gate, never a cap: its words from any server; an OpenSSH server dropping a connection
    // before its hello (decision 6: OpenSSH holds back only logins in progress and penalised addresses
    // there, never open sessions). Neither is the proxy's or the jump host's own answer.
    const bool from_server = refusal.from == From::server;
    if (from_server && (gate_words(refusal.said) || (refusal.before_hello && openssh(refusal.hello)))) {
        v.lesson = Lesson::gate;
    } else if (!refusal.alone()) {
        v.lesson = Lesson::crowd; // 2. MaxStartups counts logins in progress: the next one, alone, decides
    } else if (refusal.open < 1) {
        v.lesson = Lesson::nothing_open; // 3. full of something else's connections (G10)
    } else if (candidate_ && refusal.open <= candidate_->open) {
        // 4. The second alone with no more open: the limit drops to the number the first had open
        // (decision 2), the same however many refusals arrive at once (6: never below 1).
        v.lesson = Lesson::confirmed;
        v.limit = std::min(limit, candidate_->open);
        v.lowered = v.limit < limit;
        candidate_.reset();
    } else {
        v.lesson = Lesson::candidate;
    }
    if (v.lesson == Lesson::gate || v.lesson == Lesson::crowd) {
        // One at a time until single_logins work; a second such refusal, of a login that started
        // after the first one came, keeps it for single_holds (a penalty lasts up to 10 minutes).
        // Others of the first crowd turned away too are the same crowd.
        if (!crowd_at_ || started >= *crowd_at_) {
            if (crowd_at_ && now - *crowd_at_ < single_holds) single_until_ = now + single_holds;
            crowd_at_ = now;
        }
        single_left_ = single_logins;
    }
    v.one_at_a_time = one_at_a_time(now);
    if (v.lowered) {
        streak_ = 0;
        pause_until_.reset();
        paused_at_.reset();
    } else if (refusal.open > 0) {
        // Data goes on over the open connections meanwhile: without a pause, a gate or a penalty
        // that lasts minutes would be asked once or more a second (3.1). One step per round: a
        // login that started before the pause now was set is of the round that set it (a crowd
        // turned away together), and leaves the pause as it is.
        if (paused_at_ && started < *paused_at_ && pause_until_) {
            v.pause = std::max(std::chrono::duration_cast<std::chrono::milliseconds>(*pause_until_ - now),
                               std::chrono::milliseconds(0));
        } else {
            v.pause = pauses[std::min(streak_, pauses.size() - 1)];
            ++streak_;
            pause_until_ = now + v.pause;
            paused_at_ = now;
        }
    }
    // A candidate holds for candidate_holds past its own pause, as the confirming login can't start
    // before that ends.
    if (v.lesson == Lesson::candidate) candidate_ = Candidate{.open = refusal.open, .at = now + v.pause};
    return v;
}

void Rule::worked() {
    candidate_.reset();
    streak_ = 0;
    pause_until_.reset();
    paused_at_.reset();
    if (single_left_ > 0) --single_left_;
}

bool Rule::one_at_a_time(Clock::time_point now) const {
    return single_left_ > 0 || (single_until_ && now < *single_until_);
}

std::optional<int> Rule::candidate(Clock::time_point now) const {
    if (!candidate_ || now - candidate_->at >= candidate_holds) return std::nullopt;
    return candidate_->open;
}

std::optional<int> raised(int learned, int default_value) {
    if (learned + 1 >= default_value) return std::nullopt;
    return learned + 1;
}

const ServerPool::User* ServerPool::find(int id) const {
    auto it = std::ranges::find(users_, id, &User::id);
    return it == users_.end() ? nullptr : &*it;
}

void ServerPool::add_user(int id, int weight) {
    if (find(id) == nullptr) users_.push_back(User{.id = id, .active = 0, .waiting = 0, .weight = std::max(weight, 1)});
}

void ServerPool::set_weight(int id, int weight) {
    auto it = std::ranges::find(users_, id, &User::id);
    if (it != users_.end()) it->weight = std::max(weight, 1);
}

void ServerPool::remove_user(int id) { std::erase_if(users_, [&](const User& u) { return u.id == id; }); }

int ServerPool::share(int id) const {
    const auto it = std::ranges::find(users_, id, &User::id);
    if (it == users_.end()) return 0;
    long long total_weight = 0;
    for (const auto& u : users_) total_weight += u.weight;
    // Rounded-down weighted shares; what they leave of the budget goes one each to the
    // heaviest users, oldest first among equals.
    int given = 0;
    for (const auto& u : users_) given += static_cast<int>(static_cast<long long>(budget_) * u.weight / total_weight);
    const int remainder = budget_ - given;
    int ahead = 0; // users that get a remainder connection before this one
    const auto index = it - users_.begin();
    for (auto u = users_.begin(); u != users_.end(); ++u) {
        if (u->weight > it->weight || (u->weight == it->weight && u - users_.begin() < index)) ++ahead;
    }
    const int base = static_cast<int>(static_cast<long long>(budget_) * it->weight / total_weight);
    return std::max(1, base + (ahead < remainder ? 1 : 0));
}

int ServerPool::active(int id) const {
    const auto* u = find(id);
    return u == nullptr ? 0 : u->active;
}

int ServerPool::total_active() const {
    int total = 0;
    for (const auto& u : users_) total += u.active;
    return total;
}

bool ServerPool::other_starved(int id) const {
    return std::ranges::any_of(users_, [&](const User& u) {
        return u.id != id && u.waiting > 0 && u.active < share(u.id);
    });
}

bool ServerPool::may_start(int id, Clock::time_point now, bool staggered) const {
    const auto* u = find(id);
    if (u == nullptr) return false;
    // Never more than the budget, however many downloads share it: past the server's limit the
    // extra ones are only refused (review G194). With more users than connections, one that
    // has none waits its turn ahead of those that have one.
    if (total_active() >= budget_) return false;
    if (staggered && last_start_ && now - *last_start_ < stagger) return false;
    if (u->active > 0 && std::ranges::any_of(users_, [&](const User& o) { return o.id != id && o.waiting > 0 && o.active == 0; })) {
        return false;
    }
    return u->active < share(id) || !other_starved(id);
}

bool ServerPool::free_for(int id) const {
    if (find(id) == nullptr || total_active() >= budget_) return false;
    return std::ranges::none_of(users_, [&](const User& u) { return u.id != id && u.waiting > 0; });
}

void ServerPool::waiting(int id, int delta) {
    auto it = std::ranges::find(users_, id, &User::id);
    if (it != users_.end()) it->waiting = std::max(0, it->waiting + delta);
}

bool ServerPool::others_present(int id) const {
    return std::ranges::any_of(users_, [&](const User& u) { return u.id != id && (u.active > 0 || u.waiting > 0); });
}

bool ServerPool::should_yield(int id) const {
    const auto* u = find(id);
    if (u == nullptr || u->active <= share(id)) return false;
    // The connections those waiting below their shares still lack, against the free ones.
    int lacking = 0;
    for (const auto& o : users_) {
        if (o.id != id && o.waiting > 0 && o.active < share(o.id)) lacking += std::min(o.waiting, share(o.id) - o.active);
    }
    // Over a lowered budget the free ones go below 0: only someone waiting is a reason to give one up.
    return lacking > 0 && lacking > budget_ - total_active();
}

ServerPool::Clock::time_point ServerPool::next_start(Clock::time_point now) const {
    if (!last_start_) return now;
    return std::max(now, *last_start_ + stagger);
}

void ServerPool::started(int id, Clock::time_point now) {
    auto it = std::ranges::find(users_, id, &User::id);
    if (it == users_.end()) return;
    ++it->active;
    last_start_ = now;
}

void ServerPool::finished(int id) {
    auto it = std::ranges::find(users_, id, &User::id);
    if (it != users_.end() && it->active > 0) --it->active;
}

} // namespace grab::budget
