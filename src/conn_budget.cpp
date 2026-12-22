#include "conn_budget.hpp"

#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace grab::budget {

bool is_storage_box(std::string_view host) {
    return util::to_lower(util::trim(host)).ends_with(".your-storagebox.de");
}

int default_budget(std::string_view host) { return is_storage_box(host) ? 14 : 12; }

int ceiling(std::optional<int> configured, int default_value) {
    return std::max(configured && *configured >= 1 ? *configured : default_value, 1);
}

int effective_budget(std::optional<int> configured, int default_value, std::optional<int> learned) {
    int b = ceiling(configured, default_value);
    if (learned && *learned >= 1) b = std::min(b, *learned);
    return std::max(b, 1);
}

std::string route_digest(std::string_view text) {
    // FNV-1a (32 bits): short, the same on every build, and no secret goes in (user@host:port and
    // the route's kind and address).
    std::uint32_t h = 2166136261U;
    for (const char c : text) {
        h ^= static_cast<unsigned char>(c);
        h *= 16777619U;
    }
    return std::format("{:08x}", h);
}

std::optional<Learned> applies(const std::optional<Learned>& entry, const Under& under) {
    if (!entry || entry->limit < 1 || entry->limit >= under.ceiling) return std::nullopt;
    if (entry->adopted) {
        Learned l = *entry;
        l.under = under; // taken as learned under the ceiling and route of now (3.2's upgrade)
        return l;
    }
    if (entry->under != under) return std::nullopt;
    return entry;
}

std::optional<Learned> adopt(const std::optional<Learned>& entry, const Under& under) {
    if (!entry || !entry->adopted) return entry; // another program wrote its details meanwhile
    auto base = applies(entry, under);
    if (base) base->adopted = false;
    return base;
}

bool probe_due(const Learned& learned, std::int64_t now) {
    return learned.limit < learned.under.ceiling && now >= learned.probe_after;
}

std::optional<Learned> lowered(const std::optional<Learned>& entry, int limit, const Under& under, std::int64_t now) {
    if (const auto base = applies(entry, under); base && base->limit <= limit) return entry; // as low already
    limit = std::max(limit, 1);
    if (limit >= under.ceiling) return std::nullopt;
    return Learned{.limit = limit,
                   .adopted = false,
                   .under = under,
                   .since = now,
                   .full = 0,
                   .probe_after = now + probe_first.count(),
                   .probe_every = 0};
}

std::optional<Learned> used_fully(const std::optional<Learned>& entry, const Under& under, std::int64_t now) {
    auto base = applies(entry, under);
    if (!base) return std::nullopt;
    if (!base->adopted && base->full >= now) return entry; // never back
    base->adopted = false;
    base->full = now;
    return base;
}

std::optional<Learned> probe_claim(const std::optional<Learned>& entry, int from, const Under& under, std::int64_t now) {
    auto base = applies(entry, under);
    if (!base || base->limit != from || !probe_due(*base, now)) return std::nullopt;
    base->adopted = false;
    base->probe_after = now + (base->probe_every > 0 ? base->probe_every : probe_first.count());
    base->full = 0;
    return base;
}

std::optional<Learned> probe_worked(const std::optional<Learned>& entry, int from, const Under& under,
                                    std::int64_t now) {
    const auto base = applies(entry, under);
    if (!base) return std::nullopt;
    if (base->limit != from) return entry;
    if (from + 1 >= under.ceiling) return std::nullopt; // back at the ceiling: nothing left to learn
    return Learned{.limit = from + 1,
                   .adopted = false,
                   .under = under,
                   .since = now,
                   .full = 0,
                   .probe_after = now,
                   .probe_every = 0};
}

std::optional<Learned> probe_failed(const std::optional<Learned>& entry, int from, const Under& under,
                                    std::int64_t now) {
    auto base = applies(entry, under);
    if (!base) return std::nullopt;
    if (base->limit != from) return entry;
    const std::int64_t wait =
        base->probe_every > 0 ? std::min(base->probe_every * 2, probe_longest.count()) : probe_first.count();
    base->adopted = false;
    base->probe_every = wait;
    base->probe_after = std::max(base->probe_after, now + wait);
    base->full = 0;
    return base;
}

std::optional<Learned> probe_unused(const std::optional<Learned>& entry, const Learned& before, const Learned& claimed,
                                    const Under& under) {
    auto base = applies(entry, under);
    if (!base) return std::nullopt;
    // Another program's verdict or claim since, or a Forget: not this claim's any more.
    if (base->limit != claimed.limit || base->probe_after != claimed.probe_after) return entry;
    base->probe_after = before.probe_after;
    base->full = std::max(base->full, before.full);
    return base;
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

std::string told(std::string_view server, const Refusal& refusal, const Verdict& verdict, bool remembered) {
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
    case Lesson::try_failed:
        return std::format("{} still takes {} connection{}", server, verdict.limit, verdict.limit == 1 ? "" : "s");
    case Lesson::confirmed:
        if (verdict.lowered) {
            const char* kept =
                remembered ? "from now on" : "for now, not remembered (another grab is connected to it)";
            return std::format("{} turned away a connection with {} open, twice: using {} {}", server, verdict.limit,
                               verdict.limit, kept);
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
    if (refusal.from == From::server && refusal.ended) out += " · ended by the server";
    if (!refusal.said.empty()) out += std::format(" · said \"{}\"", refusal.said);
    if (!refusal.hello.empty()) out += " · " + refusal.hello;
    return out;
}

std::string still_text(std::string_view server, int open) {
    return std::format("{} still drops new connections; {} {} open and working. If {} limits connections, write "
                       "max_connections = {} for it",
                       server, open, open == 1 ? "is" : "are", server, open);
}

Verdict Rule::refused(const Refusal& refusal, Clock::time_point started, int limit, Clock::time_point now) {
    limit = std::max(limit, 1);
    if (candidate_ && now - candidate_->at >= candidate_holds) candidate_.reset();
    if (!refusing_since_) refusing_since_ = now;
    Verdict v{.lesson = Lesson::nothing_open,
              .limit = limit,
              .lowered = false,
              .pause = {},
              .one_at_a_time = false,
              .lasting = false};
    // 1. A login gate, never a cap: its words from any server; an OpenSSH server dropping a connection
    // before its hello (decision 6: OpenSSH holds back only logins in progress and penalised addresses
    // there, never open sessions). Nor an end the server gives the handshake itself, by SSH's own message, which
    // it does for reasons of its own: the connections open here may be idle ones it closed long ago (ADD-SERVER.md
    // 5.6). Neither is the proxy's or the jump host's own answer.
    const bool from_server = refusal.from == From::server;
    if (from_server && (refusal.ended || gate_words(refusal.said) || (refusal.before_hello && openssh(refusal.hello)))) {
        v.lesson = Lesson::gate;
    } else if (!refusal.alone()) {
        v.lesson = Lesson::crowd; // 2. MaxStartups counts logins in progress: the next one, alone, decides
    } else if (refusal.open < 1) {
        v.lesson = Lesson::nothing_open; // 3. full of something else's connections (G10)
    } else if (probe_ == Probe::trying && refusal.open >= probe_from_) {
        // 5. A try at one more turned away alone with the old limit open: the limit below it is
        // known to work, so the limit goes back to it at once, with no second refusal. With fewer
        // open it says nothing of one more: a candidate, as any other.
        v.lesson = Lesson::try_failed;
        v.limit = std::min(limit, probe_from_);
        v.lowered = v.limit < limit;
        probe_ = Probe::failed;
        candidate_.reset();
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
        refusing_since_.reset(); // a new limit: its own refusals start their own count
        still_said_ = false;
    } else if (refusal.open > 0) {
        // Turned away this long beside working connections, none of the logins working since: a cap
        // or a gate grab can't tell apart, said once (LIMITS.md 3.10).
        if (!still_said_ && now - *refusing_since_ >= still_after) {
            v.lasting = true;
            still_said_ = true;
        }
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

void Rule::worked(int open) {
    candidate_.reset();
    streak_ = 0;
    pause_until_.reset();
    paused_at_.reset();
    refusing_since_.reset();
    still_said_ = false;
    if (single_left_ > 0) --single_left_;
    opened(open);
}

void Rule::probe(int from) {
    probe_from_ = std::max(from, 1);
    probe_ = Probe::trying;
}

void Rule::opened(int open) {
    if (probe_ == Probe::trying && open > probe_from_) probe_ = Probe::worked;
}

bool Rule::one_at_a_time(Clock::time_point now) const {
    return single_left_ > 0 || (single_until_ && now < *single_until_);
}

std::optional<int> Rule::candidate(Clock::time_point now) const {
    if (!candidate_ || now - candidate_->at >= candidate_holds) return std::nullopt;
    return candidate_->open;
}

const ServerPool::User* ServerPool::find(int id) const {
    auto it = std::ranges::find(users_, id, &User::id);
    return it == users_.end() ? nullptr : &*it;
}

void ServerPool::add_user(int id, int weight, bool play) {
    if (find(id) == nullptr) {
        users_.push_back(User{.id = id, .active = 0, .waiting = 0, .weight = std::max(weight, 1), .play = play});
    }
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
    // A Play stream waiting with none goes first: the seat a transfer handed over for it
    // (should_yield) isn't taken back by that transfer's other streams (which would make the next
    // one step aside, and so on), nor by anyone else.
    if (!u->play && play_waits()) return false;
    if (u->active > 0 && std::ranges::any_of(users_, [&](const User& o) { return o.id != id && o.waiting > 0 && o.active == 0; })) {
        return false;
    }
    return u->active < share(id) || !other_starved(id);
}

bool ServerPool::free_for(int id) const {
    if (find(id) == nullptr || total_active() >= budget_) return false;
    return std::ranges::none_of(users_, [&](const User& u) { return u.id != id && u.waiting > 0; });
}

bool ServerPool::may_add(int id) const {
    const auto* u = find(id);
    return u != nullptr && total_active() < budget_ && (u->play || !play_waits());
}

bool ServerPool::play_waits() const {
    return std::ranges::any_of(users_, [](const User& u) { return u.play && u.waiting > 0 && u.active == 0; });
}

void ServerPool::waiting(int id, int delta) {
    auto it = std::ranges::find(users_, id, &User::id);
    if (it != users_.end()) it->waiting = std::max(0, it->waiting + delta);
}

bool ServerPool::waited_for() const {
    return std::ranges::any_of(users_, [](const User& u) { return u.waiting > 0; });
}

bool ServerPool::others_present(int id) const {
    return std::ranges::any_of(users_, [&](const User& u) { return u.id != id && (u.active > 0 || u.waiting > 0); });
}

bool ServerPool::should_yield(int id) const {
    const auto* u = find(id);
    if (u == nullptr || u->active == 0) return false;
    // Over a lowered budget the free ones go below 0: only someone waiting is a reason to give one up.
    const int free = budget_ - total_active();
    // Play streams waiting with none, one connection each, against the free ones: any other user
    // holding one hands it over, even at its share (one at 1 of a share of 1 never would). The
    // first to ask does, under its owner's lock, so the free one covers the stream and no other
    // user steps aside for it; may_start keeps it for the stream.
    if (!u->play) {
        const auto play_lacking =
            std::ranges::count_if(users_, [](const User& o) { return o.play && o.waiting > 0 && o.active == 0; });
        if (play_lacking > 0 && play_lacking > free) return true;
    }
    if (u->active <= share(id)) return false;
    // The connections those waiting below their shares still lack, against the free ones.
    int lacking = 0;
    for (const auto& o : users_) {
        if (o.id != id && o.waiting > 0 && o.active < share(o.id)) lacking += std::min(o.waiting, share(o.id) - o.active);
    }
    return lacking > 0 && lacking > free;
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
