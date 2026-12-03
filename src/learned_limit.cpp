#include "learned_limit.hpp"

#include "conn_budget.hpp"
#include "engine.hpp"
#include "gui_state.hpp"
#include "limit_mark.hpp"
#include "log.hpp"
#include "server_conf.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::learned {

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

budget::Under under(std::optional<int> configured, std::string_view host, std::string route) {
    return budget::Under{.ceiling = budget::ceiling(configured, budget::default_budget(host)), .route = std::move(route)};
}

budget::Under under(const engine::Context& ctx) {
    return under(ctx.settings.max_connections, ctx.remote.host, server_conf::limit_route(ctx.connection));
}

std::string when(const budget::Learned& learned) {
    if (learned.since <= 0) return "earlier";
    auto day = util::local_date(learned.since);
    return day.empty() ? std::string("earlier") : day;
}

std::string ceiling_text(const budget::Under& under, bool written) {
    return written ? std::format("max_connections {}", under.ceiling) : std::format("automatic {}", under.ceiling);
}

std::string list_text(const budget::Learned& learned) {
    return std::format(", up to {} connection{} (learned {})", learned.limit, learned.limit == 1 ? "" : "s", when(learned));
}

std::string test_text(std::string_view server, const budget::Learned& learned, bool written) {
    return std::format("Connections: up to {}, learned {} from refusals ({}). grab server forget-limit {} tries {} again.",
                       learned.limit, when(learned), ceiling_text(learned.under, written), server,
                       learned.under.ceiling);
}

std::string forgot_text(std::string_view server, int ceiling, bool had) {
    if (!had) return std::format("grab had learned nothing about {}'s connections: up to {} already", server, ceiling);
    return std::format("Forgot what grab learned about {}'s connections: up to {} again", server, ceiling);
}

std::string unsaved_text(std::string_view server, const budget::Verdict& verdict) {
    const char* s = verdict.limit == 1 ? "" : "s";
    if (verdict.lesson == budget::Lesson::try_failed) {
        return std::format("{} still takes {} connection{} for now (another grab is connected to it: not remembered)",
                           server, verdict.limit, s);
    }
    return std::format("{} turned away a connection with {} open while another grab is connected to it: using {} for "
                       "now, not remembered",
                       server, verdict.limit, verdict.limit);
}

Run::Run(Setup setup, std::map<std::string, int> before)
    : setup_(std::move(setup)), before_limits_(std::move(before)) {
    const auto entry = load_limit_entry(setup_.file, setup_.server, before_limits_);
    learned_ = budget::applies(entry, setup_.under);
    budget_ = learned_ ? learned_->limit : setup_.under.ceiling;
    if (setup_.dry_run) return;
    // Learned under another ceiling or route (a number written, a proxy or jump host changed, also
    // by hand in grab.conf): dropped, so the new one is tried (decision 1).
    if (entry && !learned_) {
        (void)save([&](const std::optional<budget::Learned>& e) {
            return budget::applies(e, setup_.under) ? e : std::nullopt;
        });
    }
    // An adopted number (an older grab's, gui.json's) is tied to the ceiling and route of now at
    // its first use, so changing either later drops it as any other (3.2).
    if (learned_ && learned_->adopted) {
        std::optional<budget::Learned> kept;
        if (save([&](const std::optional<budget::Learned>& e) {
                kept = budget::adopt(e, setup_.under);
                return kept;
            })) {
            if (const auto tied = budget::applies(kept, setup_.under)) learned_ = tied;
        }
    }
    // A try at one more: due, after a run that used the whole limit and wanted more since the last
    // try (3.4: on the command line, at the start of the next run). Claimed in the file first, so
    // a second program doesn't start one at once; a claim that couldn't be written starts none (a
    // try whose verdict can't be kept would be tried again at every run). None while another grab
    // is connected there (decision 5).
    if (!learned_ || !setup_.may_try || learned_->full <= 0 || !budget::probe_due(*learned_, setup_.now)) return;
    if (shared()) {
        log::write("connections", {setup_.server, "no try", "another grab is connected to it: no try at one more now"});
        return;
    }
    const int from = learned_->limit;
    bool claimed = false;
    const bool saved = save([&](const std::optional<budget::Learned>& e) {
        auto claim = budget::probe_claim(e, from, setup_.under, setup_.now);
        claimed = claim.has_value();
        if (!claim) return e;
        before_ = *budget::applies(e, setup_.under);
        claimed_ = *claim;
        return claim;
    });
    if (!saved || !claimed) return;
    trying_ = from;
    budget_ = from + 1;
    log::write("connections", {setup_.server, "trying", start_text()});
}

std::string Run::start_text() const {
    if (trying_) {
        return std::format("trying {} connections to {} ({} worked at once last time)", *trying_ + 1, setup_.server,
                           *trying_);
    }
    if (learned_) {
        return std::format("up to {} connection{} to {} (learned {}; {})", budget_, budget_ == 1 ? "" : "s", setup_.server,
                           when(*learned_), ceiling_text(setup_.under, setup_.written));
    }
    return std::format("up to {} connections to {}", budget_, setup_.server);
}

bool Run::refused(const budget::Verdict& verdict, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    if (trying_ && !judged_) turned_away_ = true; // the try's claim stays, whatever it taught
    const bool try_failed = verdict.lesson == budget::Lesson::try_failed && trying_;
    if ((verdict.lowered || (try_failed && !judged_)) && shared()) {
        // Another grab is connected there (decision 5): what is left beside its connections isn't the
        // server's limit. The run goes by it (its pool did already); nothing is saved, and a try is
        // left unjudged with its claim as written.
        if (trying_) judged_ = true;
        log::write("connections", {setup_.server, "not remembered", unsaved_text(setup_.server, verdict)});
        return false;
    }
    if (try_failed) {
        if (judged_) return true;
        judged_ = true;
        const int from = *trying_;
        (void)save([&](const std::optional<budget::Learned>& e) { return budget::probe_failed(e, from, setup_.under, now); });
        return true;
    }
    // A limit learned (the pool's rule confirmed it): saved merged, so an older number never comes
    // back over a lower one another program saved meanwhile. During a try it is the try's verdict
    // too: a cap at the number it started from (or below) is what the file keeps, never one more.
    if (verdict.lowered) {
        if (trying_) judged_ = true;
        const int limit = verdict.limit;
        (void)save([&](const std::optional<budget::Learned>& e) { return budget::lowered(e, limit, setup_.under, now); });
    }
    return true;
}

std::vector<std::string> Run::finish(budget::Probe probe, bool full, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    std::vector<std::string> said;
    if (setup_.dry_run) return said;
    if (trying_ && !judged_ && shared()) {
        // Another grab connected meanwhile (decision 5): no verdict; the claim stays as written.
        judged_ = true;
        log::write("connections", {setup_.server, "try not judged",
                                   std::format("another grab is connected to {}: the try at {} isn't judged", setup_.server,
                                               *trying_ + 1)});
    }
    if (trying_ && !judged_) {
        judged_ = true;
        const int from = *trying_;
        if (probe == budget::Probe::worked) {
            (void)save([&](const std::optional<budget::Learned>& e) { return budget::probe_worked(e, from, setup_.under, now); });
            const std::string text = std::format("{} took {} connections at once: using up to {}", setup_.server, from + 1,
                                                 from + 1);
            log::write("connections", {setup_.server, "try worked", text});
            said.push_back(text);
        } else if (probe == budget::Probe::failed) {
            (void)save([&](const std::optional<budget::Learned>& e) { return budget::probe_failed(e, from, setup_.under, now); });
        } else if (!turned_away_) {
            // It never had one more open (a small file, a stop): the claim goes back, untried.
            (void)save([&](const std::optional<budget::Learned>& e) {
                return budget::probe_unused(e, before_, claimed_, setup_.under);
            });
            log::write("connections", {setup_.server, "try unused",
                                       std::format("{} connections to {} were never open at once: tried another time",
                                                   from + 1, setup_.server)});
        }
        // Turned away meanwhile by refusals that taught nothing (a login gate, a crowd): the claim
        // stays as written (the next try a wait later, after a new full use), so a server whose
        // refusals never teach isn't asked once more at every run (LIMITS.md 3.13).
    }
    // Full use with nothing turned away: the next run may try one more (only while a learned limit
    // applies; at the ceiling there's nothing to try).
    if (full) (void)save([&](const std::optional<budget::Learned>& e) {
        return budget::applies(e, setup_.under) ? budget::used_fully(e, setup_.under, now) : e;
    });
    return said;
}

std::vector<std::string> Run::take_errors() {
    std::scoped_lock lock(mutex_);
    return std::exchange(errors_, {});
}

bool Run::save(const std::function<std::optional<budget::Learned>(const std::optional<budget::Learned>&)>& change) {
    auto saved = change_limit_entry(setup_.file, setup_.server, change, before_limits_);
    if (!saved) errors_.push_back(saved.error());
    return saved.has_value();
}

Window::Window(std::filesystem::path file, std::shared_ptr<limit_mark::Marks> marks)
    : file_(std::move(file)), marks_(std::move(marks)) {}

bool Window::shared(const State& s, const std::string& server) {
    return marks_ && marks_->others(limit_mark::Place{.address = s.address, .server = server});
}

bool Window::save(const std::string& server,
                  const std::function<std::optional<budget::Learned>(const std::optional<budget::Learned>&)>& change) {
    auto saved = change_limit_entry(file_, server, change);
    saved_ = saved.transform([](const auto&) {});
    return saved.has_value();
}

std::optional<int> Window::live(State& s, const std::string& server) {
    // Kept as another grab was connected there: until it is gone (3.2).
    if (s.live && s.live_shared && !shared(s, server)) {
        s.live.reset();
        s.live_shared = false;
    }
    return s.live;
}

int Window::budget(const std::string& server, const budget::Under& under, const std::string& address) {
    std::scoped_lock lock(mutex_);
    State& s = states_[server];
    // Another ceiling or route (a number written, a proxy or jump host changed, also by hand in
    // grab.conf): what the window kept goes with what was learned (decision 1).
    if (s.under && *s.under != under) s = State{};
    s.under = under;
    s.address = address;
    auto learned = budget::applies(load_limit_entry(file_, server), under);
    // An adopted number (an older grab's) is tied to this ceiling and route at its first use, so a
    // change of either drops it later (3.2).
    if (learned && learned->adopted) {
        std::optional<budget::Learned> kept;
        if (save(server, [&](const std::optional<budget::Learned>& e) {
                kept = budget::adopt(e, under);
                return kept;
            })) {
            if (const auto tied = budget::applies(kept, under)) learned = tied;
        }
    }
    int b = learned ? learned->limit : under.ceiling;
    if (const auto own = live(s, server)) b = std::min(b, *own);
    if (s.trying) {
        // One more while the file holds the number it started from; a number learned meanwhile (a
        // command's, a Forget) ends it.
        if (learned && learned->limit == *s.trying && b == *s.trying) b = *s.trying + 1;
        else s.trying.reset();
    }
    return b;
}

void Window::lowered(const std::string& server, int limit, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    const auto it = states_.find(server);
    if (it == states_.end() || !it->second.under) return; // its budget was never worked out here
    State& s = it->second;
    s.full_for = {};
    s.last_worked = false;
    s.trying.reset();
    const auto kept = [&](bool other) {
        s.live = std::min(s.live.value_or(limit), limit);
        s.live_shared = other;
    };
    if (shared(s, server)) {
        // Another grab is connected there (decision 5): the window goes by it until that one is gone.
        kept(true);
        const budget::Verdict v{.lesson = budget::Lesson::confirmed,
                                .limit = limit,
                                .lowered = true,
                                .pause = {},
                                .one_at_a_time = false,
                                .lasting = false};
        log::write("connections", {server, "not remembered", unsaved_text(server, v)});
        return;
    }
    // Merged with what the file holds then (3.5): never above a lower number saved meanwhile.
    if (save(server, [&](const std::optional<budget::Learned>& e) { return budget::lowered(e, limit, *s.under, now); })) {
        if (s.live && *s.live >= limit) s.live.reset();
    } else {
        kept(false); // for the session: every use would go back to the file's otherwise
    }
}

void Window::refused(const std::string& server, const budget::Verdict& verdict, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    const auto it = states_.find(server);
    if (it == states_.end() || !it->second.under) return;
    State& s = it->second;
    s.full_for = {}; // full use is with nothing turned away
    if (!s.trying) return;
    s.turned_away = true;
    if (verdict.lesson == budget::Lesson::try_failed) {
        const int from = *s.trying;
        s.trying.reset();
        s.last_worked = false;
        if (shared(s, server)) {
            log::write("connections", {server, "not remembered", unsaved_text(server, verdict)});
            return; // unjudged: the claim stays as written
        }
        (void)save(server, [&](const std::optional<budget::Learned>& e) { return budget::probe_failed(e, from, *s.under, now); });
        log::write("connections", {server, "try failed", std::format("{} still takes {} connection{}", server, from,
                                                                     from == 1 ? "" : "s")});
    } else if (verdict.lowered) {
        s.trying.reset(); // a cap confirmed during the try is its verdict, never one more
        s.last_worked = false;
    }
}

std::optional<Window::Retune> Window::tick(const std::string& server, const Seen& seen, std::chrono::seconds elapsed,
                                           std::int64_t now) {
    std::scoped_lock lock(mutex_);
    const auto it = states_.find(server);
    if (it == states_.end() || !it->second.under) return std::nullopt;
    State& s = it->second;
    const budget::Under& under = *s.under;
    // A try the pool still runs that the window ended untold (another ceiling, a number learned
    // meanwhile): the pool's ends too, so no refusal is taken for its verdict.
    if (!s.trying && seen.probe == budget::Probe::trying) return Retune{.budget = 0, .probe = std::nullopt};
    if (s.trying) {
        const int from = *s.trying;
        if (seen.probe == budget::Probe::worked) {
            // One more were open at once: saved one higher, the next try due at once (after
            // next_after of full use). Not while another grab is connected there (decision 5).
            s.trying.reset();
            s.full_for = {};
            if (shared(s, server)) {
                log::write("connections", {server, "try not judged",
                                           std::format("another grab is connected to {}: the try at {} isn't judged",
                                                       server, from + 1)});
                return Retune{.budget = from, .probe = std::nullopt};
            }
            if (save(server, [&](const std::optional<budget::Learned>& e) {
                    return budget::probe_worked(e, from, under, now);
                })) {
                s.last_worked = true;
                log::write("connections", {server, "try worked",
                                           std::format("{} took {} connections at once: using up to {}", server, from + 1,
                                                       from + 1)});
            }
            return std::nullopt;
        }
        if (!seen.busy) {
            // Nothing wanted more before one more were open (a small file): the claim goes back,
            // untried, unless something was turned away meanwhile (LIMITS.md 3.13).
            s.trying.reset();
            s.full_for = {};
            if (!s.turned_away) {
                const auto before = s.before;
                const auto claimed = s.claimed;
                (void)save(server, [&](const std::optional<budget::Learned>& e) {
                    return budget::probe_unused(e, before, claimed, under);
                });
                log::write("connections", {server, "try unused",
                                           std::format("{} connections to {} were never open at once: tried another time",
                                                       from + 1, server)});
            }
            return Retune{.budget = from, .probe = std::nullopt};
        }
        return std::nullopt;
    }
    if (!seen.full) return std::nullopt;
    s.full_for += elapsed;
    if (s.full_for < (s.last_worked ? next_after : try_after) || now < s.look_after || live(s, server)) {
        return std::nullopt;
    }
    if (shared(s, server)) {
        // None while another grab is connected there (decision 5); full use beside it counts for
        // nothing either.
        s.full_for = {};
        return std::nullopt;
    }
    const auto learned = budget::applies(load_limit_entry(file_, server), under);
    if (!learned || !budget::probe_due(*learned, now)) {
        s.look_after = now + 60; // not due: the file is read again in a minute
        return std::nullopt;
    }
    const int from = learned->limit;
    bool claimed = false;
    const bool written = save(server, [&](const std::optional<budget::Learned>& e) {
        auto claim = budget::probe_claim(e, from, under, now);
        claimed = claim.has_value();
        if (!claim) return e;
        s.before = *budget::applies(e, under);
        s.claimed = *claim;
        return claim;
    });
    // A claim that couldn't be written starts none, as a command's (Run).
    if (!written || !claimed) {
        s.look_after = now + 60;
        return std::nullopt;
    }
    s.trying = from;
    s.turned_away = false;
    s.full_for = {};
    log::write("connections", {server, "trying",
                               std::format("trying {} connections to {} ({} worked at once last time)", from + 1, server,
                                           from)});
    return Retune{.budget = from + 1, .probe = from};
}

void Window::used_fully(const std::string& server, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    const auto it = states_.find(server);
    if (it == states_.end() || !it->second.under) return;
    const budget::Under under = *it->second.under;
    (void)save(server, [&](const std::optional<budget::Learned>& e) {
        return budget::applies(e, under) ? budget::used_fully(e, under, now) : e;
    });
}

std::vector<std::string> Window::servers() {
    std::scoped_lock lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [server, s] : states_) {
        if (s.under) out.push_back(server);
    }
    return out;
}

Window::Shown Window::shown(const std::string& server, const budget::Under& under) {
    std::scoped_lock lock(mutex_);
    Shown out{.connections = under.ceiling,
              .learned = budget::applies(load_limit_entry(file_, server), under),
              .live = std::nullopt,
              .live_shared = false,
              .trying = std::nullopt};
    if (out.learned) out.connections = out.learned->limit;
    const auto it = states_.find(server);
    if (it == states_.end() || it->second.under != under) return out;
    State& s = it->second;
    if (const auto own = live(s, server); own && *own < out.connections) {
        out.live = own;
        out.live_shared = s.live_shared;
        out.connections = *own;
    } else if (s.trying && out.learned && out.learned->limit == *s.trying) {
        out.trying = s.trying;
        out.connections = *s.trying + 1;
    }
    return out;
}

void Window::saved(const std::string& server, const std::optional<budget::Under>& before, const budget::Under& after) {
    std::scoped_lock lock(mutex_);
    const bool changed = before && *before != after;
    if (const auto it = states_.find(server);
        it != states_.end() && (changed || (it->second.under && *it->second.under != after))) {
        states_.erase(it);
    }
    // Saved unchanged (or new): an adopted number applies under any, and is tied at its first use.
    (void)save(server, [&](const std::optional<budget::Learned>& e) -> std::optional<budget::Learned> {
        if (changed) return std::nullopt;
        return !e || budget::applies(e, after) ? e : std::nullopt;
    });
}

std::expected<bool, std::string> Window::forget(const std::string& server) {
    std::scoped_lock lock(mutex_);
    bool had = false;
    if (const auto it = states_.find(server); it != states_.end()) {
        State& s = it->second;
        had = s.live.has_value() || s.trying.has_value();
        // Its ceiling, route and address stay: a limit learned from now on is saved with them.
        s.live.reset();
        s.live_shared = false;
        s.trying.reset();
        s.full_for = {};
        s.last_worked = false;
        s.turned_away = false;
        s.look_after = 0;
    }
    auto dropped = change_limit_entry(file_, server, [&](const std::optional<budget::Learned>& e) -> std::optional<budget::Learned> {
        had = had || e.has_value();
        return std::nullopt;
    });
    if (!dropped) return std::unexpected(dropped.error());
    return had;
}

void Window::drop(const std::string& server) {
    std::scoped_lock lock(mutex_);
    states_.erase(server);
}

std::optional<std::expected<void, std::string>> Window::take_saved() {
    std::scoped_lock lock(mutex_);
    return std::exchange(saved_, std::nullopt);
}

} // namespace grab::learned
