#include "auto_retry.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace grab::auto_retry {

Settings clamped(Settings s) {
    s.times = std::clamp(s.times, min_times, max_times);
    s.minutes = std::clamp(s.minutes, min_minutes, max_minutes);
    return s;
}

Schedule::Entry* Schedule::find(int id) {
    const auto it = std::ranges::find(entries_, id, &Entry::id);
    return it == entries_.end() ? nullptr : &*it;
}

const Schedule::Entry* Schedule::find(int id) const {
    const auto it = std::ranges::find(entries_, id, &Entry::id);
    return it == entries_.end() ? nullptr : &*it;
}

void Schedule::set(Settings s) {
    settings_ = clamped(s);
    if (!settings_.on) entries_.clear();
    // Fewer tries now: one that has had them all doesn't wait for another.
    std::erase_if(entries_, [&](const Entry& e) { return e.at && e.tries >= settings_.times; });
}

bool Schedule::ended(int id, const std::string& server, End end, Clock::time_point now) {
    const Entry* known = find(id);
    // Queued again by due(): its try decides for the others waiting on its server.
    const bool tried = known != nullptr && !known->at;
    const int tries = known != nullptr ? known->tries : 0;
    const auto next = now + std::chrono::minutes(settings_.minutes);
    if (end == End::done || end == End::reached) {
        // The server is reachable again: those waiting there go now, together.
        for (auto& e : entries_) {
            if (e.id == id || e.server != server || !e.at) continue;
            e.at = now;
            e.together = true;
        }
    } else if (tried && end == End::connection) {
        // Still out of reach: those it held back wait another round with it, which isn't a try of
        // theirs.
        for (auto& e : entries_) {
            if (e.id == id || e.server != server || !e.at || *e.at > now) continue;
            e.at = next;
        }
    } else if (tried && end == End::other) {
        // It got an answer that isn't the connection's (a login refused, a host key, the file):
        // no other transfer there is tried by itself, so a refused login is never repeated.
        std::erase_if(entries_, [&](const Entry& e) { return e.id != id && e.server == server; });
    }
    std::erase_if(entries_, [id](const Entry& e) { return e.id == id; });
    if (end == End::connection && settings_.on && tries < settings_.times) {
        entries_.push_back(Entry{.id = id, .server = server, .tries = tries, .at = next, .together = false});
        return true;
    }
    return false;
}

std::vector<int> Schedule::due(Clock::time_point now) {
    std::vector<int> out;
    std::set<std::string> trying; // servers with a try running
    for (const auto& e : entries_) {
        if (!e.at) trying.insert(e.server);
    }
    // After a transfer got through on their server: all of them.
    for (const auto& e : entries_) {
        if (e.at && e.together && *e.at <= now) {
            out.push_back(e.id);
            trying.insert(e.server);
        }
    }
    // Else one per server: the one due first, the lowest id among equals.
    std::map<std::string, const Entry*> first;
    for (const auto& e : entries_) {
        if (!e.at || e.together || *e.at > now || trying.contains(e.server)) continue;
        const Entry*& f = first[e.server];
        if (f == nullptr || *e.at < *f->at || (*e.at == *f->at && e.id < f->id)) f = &e;
    }
    for (const auto& [server, e] : first) out.push_back(e->id);
    for (const int id : out) {
        Entry* e = find(id);
        e->at.reset();
        e->together = false;
        ++e->tries;
    }
    std::ranges::sort(out);
    return out;
}

void Schedule::forget(int id) {
    std::erase_if(entries_, [id](const Entry& e) { return e.id == id; });
}

std::optional<Waiting> Schedule::waiting(int id) const {
    const Entry* e = find(id);
    if (e == nullptr || !e->at) return std::nullopt;
    return Waiting{.at = *e->at, .next = e->tries + 1, .of = settings_.times};
}

std::vector<int> Schedule::ids() const {
    std::vector<int> out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) out.push_back(e.id);
    return out;
}

} // namespace grab::auto_retry
