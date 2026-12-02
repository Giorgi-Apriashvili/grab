#include "learned_limit.hpp"

#include "conn_budget.hpp"
#include "engine.hpp"
#include "gui_state.hpp"
#include "log.hpp"
#include "server_conf.hpp"
#include "util.hpp"

#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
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
    // try whose verdict can't be kept would be tried again at every run).
    if (!learned_ || !setup_.may_try || learned_->full <= 0 || !budget::probe_due(*learned_, setup_.now)) return;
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

void Run::refused(const budget::Verdict& verdict, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    if (trying_ && !judged_) turned_away_ = true; // the try's claim stays, whatever it taught
    if (verdict.lesson == budget::Lesson::try_failed && trying_) {
        if (judged_) return;
        judged_ = true;
        const int from = *trying_;
        (void)save([&](const std::optional<budget::Learned>& e) { return budget::probe_failed(e, from, setup_.under, now); });
        return;
    }
    // A limit learned (the pool's rule confirmed it): saved merged, so an older number never comes
    // back over a lower one another program saved meanwhile. During a try it is the try's verdict
    // too: a cap at the number it started from (or below) is what the file keeps, never one more.
    if (verdict.lowered) {
        if (trying_) judged_ = true;
        const int limit = verdict.limit;
        (void)save([&](const std::optional<budget::Learned>& e) { return budget::lowered(e, limit, setup_.under, now); });
    }
}

std::vector<std::string> Run::finish(budget::Probe probe, bool full, std::int64_t now) {
    std::scoped_lock lock(mutex_);
    std::vector<std::string> said;
    if (setup_.dry_run) return said;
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

} // namespace grab::learned
