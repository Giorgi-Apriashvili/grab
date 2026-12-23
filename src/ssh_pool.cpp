#include "ssh_pool.hpp"

#include "conn_budget.hpp"
#include "jump.hpp"
#include "limit_mark.hpp"
#include "local_name.hpp"
#include "log.hpp"
#include "login_turn.hpp"
#include "proxy.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace grab::ssh {

namespace {

// A Connection whose SFTP session starts when it's first used: a run that only needs commands (a
// search or a list by find) saves its 3 round trips, ~0.3 s on Main. Members go in reverse:
// client, channel, login.
class SshSession : public Session {
public:
    explicit SshSession(const Target& target, std::string_view server = {}, const Watch& watch = {}, std::string_view logged = {})
        : connection_(target, server, watch), server_(local::shown(logged.empty() ? server : logged)), who_(login_said(target)),
          route_(route_said(target)) {}
    [[nodiscard]] std::optional<Problem> trouble() override { return trouble_; }
    sftp::Client& sftp() override {
        if (!client_) start_sftp();
        return *client_;
    }
    std::expected<ExecResult, ExecError> exec(std::string_view command, const ExecOptions& options) override {
        return connection_.exec(command, options);
    }
    Connection* connection() override { return &connection_; }
    bool reusable() override {
        return !connection_.dropped() && !sftp_failed_ && (!client_ || client_->pending() == 0);
    }

private:
    void start_sftp() {
        auto reset = [this] {
            client_.reset();
            channel_.reset();
            sftp_failed_ = true;
        };
        try {
            channel_ = connection_.open_sftp();
            client_.emplace(*channel_);
            client_->start();
        } catch (const Error& e) {
            reset();
            if (!e.problem.what.empty()) { // the login's own line said it worked
                std::vector<std::string> line{server_, who_, route_};
                for (auto& field : log_fields("failed (fatal): ", e.problem)) line.push_back(std::move(field));
                log::write("login", line);
            }
            // A server that refuses SFTP refuses it on every connection: no retries.
            if (e.kind == budget::Failure::fatal) {
                trouble_ = problem_of(e);
                throw sftp::Unavailable(e.what());
            }
            throw sftp::Broken(e.what());
        } catch (const sftp::Broken& e) {
            reset();
            throw sftp::Broken(std::string("SFTP didn't start: ") + e.what());
        }
    }

    Connection connection_;
    // For the log, as open_session writes its login's line.
    std::string server_;
    std::string who_;
    std::string route_;
    std::optional<Problem> trouble_;
    std::unique_ptr<sftp::Channel> channel_;
    std::optional<sftp::Client> client_;
    bool sftp_failed_ = false; // it couldn't start: the session isn't reused
};

} // namespace

std::expected<ExecResult, ExecError> Session::exec(std::string_view /*command*/, const ExecOptions& /*options*/) {
    return std::unexpected(ExecError{.kind = ExecFailure::refused, .message = "no commands here", .err = {}});
}

std::unique_ptr<Session> open_session(const Target& target) { return std::make_unique<SshSession>(target); }

std::unique_ptr<Session> open_session(const Target& target, std::string_view server, const Watch& watch, std::string_view logged) {
    // Plain parts only: the login (no secret in user@host:port) and the route as route_said says
    // it (never the proxy's password; a jump host by its name and login).
    const std::string name = local::shown(logged.empty() ? server : logged);
    const std::string who = login_said(target);
    const std::string route = route_said(target);
    try {
        Watch own = watch;
        own.once = true;
        std::unique_ptr<Session> session = std::make_unique<SshSession>(target, server, own, logged);
        std::string agreed;
        std::string how = "ok";
        std::chrono::milliseconds took{0};
        if (const Connection* c = session->connection()) {
            const Agreed a = c->agreed();
            agreed = std::format("{} · {} · {}{}", a.kex, a.host_key, a.cipher, a.mac.empty() ? "" : " · " + a.mac);
            took = c->login_time();
            if (c->without_password()) how = "ok without a password (the server asks for none)";
        }
        // The server's hello too: what each server says is on record (LIMITS.md 3.3).
        log::write("login", {name, who, route, std::format("{} in {:.1f} s", how, static_cast<double>(took.count()) / 1000), agreed,
                             session->hello()});
        return session;
    } catch (const Error& e) {
        if (e.remembered) throw; // no login was made: the one that was refused has its line
        if (e.cancelled) {
            log::write("login", {name, who, route, "cancelled"});
            throw;
        }
        const char* kind = e.kind == budget::Failure::refused ? "refused"
                           : e.kind == budget::Failure::fatal ? "fatal"
                                                              : "other";
        std::vector<std::string> line{name, who, route};
        // Its hint and the library's own words too, where it has them.
        for (auto& field : log_fields(std::format("failed ({}): ", kind), problem_of(e))) line.push_back(std::move(field));
        log::write("login", line);
        throw;
    }
}

int hashes_at_once_for(std::string_view host) { return budget::is_storage_box(host) ? 2 : 1; }

Pool::Pool(Connect connect, Options options)
    : Pool(StoppableConnect([connect = std::move(connect)](const std::stop_token& /*stop*/) { return connect(); }),
           std::move(options)) {}

Pool::Pool(StoppableConnect connect, Options options) : connect_(std::move(connect)), options_(std::move(options)) {
    options_.limit = std::max(options_.limit, 1);
    options_.logins_at_once = std::max(options_.logins_at_once, 1);
    options_.hashes_at_once = std::max(options_.hashes_at_once, 1);
    if (options_.idle_timer) {
        timer_ = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                {
                    std::unique_lock lock(mutex_);
                    changed_.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
                }
                if (!stop.stop_requested()) close_idle(Clock::now());
            }
        });
    }
}

Pool::~Pool() {
    timer_.request_stop();
    if (timer_.joinable()) timer_.join();
    // Its idle connections close with it: the program is no longer connected there (on_busy).
    std::deque<Idle> left;
    {
        std::scoped_lock lock(mutex_);
        left.swap(idle_);
    }
    left.clear();
    announce();
}

namespace {

// The Problem of the ssh::Error in `failed`; nullopt for another one.
std::optional<Problem> problem_in(const std::exception_ptr& failed) {
    try {
        std::rethrow_exception(failed);
    } catch (const Error& e) {
        return problem_of(e);
    } catch (...) {
        return std::nullopt;
    }
}

// A pool's "not now" (Error::not_now).
Error not_now(const std::string& why) {
    Error e(budget::Failure::refused, why);
    e.not_now = true;
    return e;
}

// What a refusal through a proxy or jump host with nothing of the pool's open says while another
// grab is connected to the server (Pool::others_connected): that one's connections may be all the
// proxy lets through, or all the server takes, so "the proxy doesn't allow connections to ..." or
// "is the server up?" would mislead. The jump host's own "no room" stays: it counts the channels
// of this program's own login there.
std::string held_text(const Error& e) {
    switch (e.from) {
    case budget::From::proxy:
        return "the proxy turned the connection away while another grab is connected to this server and holds its "
               "connections (the proxy may let no more through): try again once that grab is done";
    case budget::From::server:
        return "the connection closed before the server said anything, while another grab is connected to this server "
               "and holds its connections (it may take no more): try again once that grab is done";
    case budget::From::jump_host: break;
    }
    return e.what();
}

} // namespace

std::optional<std::string> Pool::held_back(std::uint64_t drops) const {
    // Only with connections open: with none, the callers' own waits stay as they were.
    if (logged_in_locked() > 0 && rule_.paused(now())) {
        return "the server turned a connection away a moment ago: grab waits a little before its next login there";
    }
    if (drops != drops_ && open_locked() >= options_.limit) {
        return "the server takes no more connections now: grab just learned its limit";
    }
    return std::nullopt;
}

std::optional<Pool::Lease> Pool::acquire(std::stop_token stop, Retry retry_refused, int logins_at_once,
                                         std::optional<std::uint64_t> seated) {
    const std::span<const std::chrono::milliseconds> pauses = retry_refused.value_or(options_.retry_refused);
    const int caller = logins_at_once > 0 ? logins_at_once : options_.logins_at_once;
    std::unique_lock lock(mutex_);
    auto room = [this, caller] { return open_locked() < options_.limit && logging_in_ < at_once(caller); };
    // From before the caller's seat, when it has one: a seat given before its owner followed a drop
    // isn't held here waiting for room above the new limit.
    const std::uint64_t drops = seated.value_or(drops_);
    std::size_t waited = 0; // the caller's pauses spent while the pool held its logins back
    std::optional<std::uint64_t> behind; // lone_failures_ when it last waited for room
    for (;;) {
        if (stop.stop_requested()) return std::nullopt;
        if (!idle_.empty()) {
            std::unique_ptr<Session> session = std::move(idle_.back().session);
            idle_.pop_back();
            ++leased_;
            handed_out_locked();
            return Lease(this, std::move(session), true);
        }
        // A login remembered as refused: no other is made (5.9), whoever asks.
        if (refused_) throw remembered_error(*refused_);
        // The lone login it waited behind failed: its outcome, not another login.
        if (const Error* e = lone_failed(behind)) throw Error(*e);
        // Nobody waits here holding a seat (fetch::Connections) while the pool holds its logins
        // back: a waiter's seat would keep others out or make working streams step aside for it.
        if (const auto why = held_back(drops)) {
            if (waited >= pauses.size()) throw not_now(*why);
            changed_.wait_for(lock, stop, pauses[waited++],
                              [&] { return !idle_.empty() || refused_.has_value() || !held_back(drops); });
            continue;
        }
        if (room()) {
            bool over = false;
            auto lease = log_in(lock, stop, pauses, over);
            if (!over) return lease;
            continue; // the limit dropped while it waited its turn: an idle connection, or "not now"
        }
        behind = lone_failures_;
        ++waiting_;
        changed_.wait(lock, stop, [&] {
            return !idle_.empty() || room() || refused_.has_value() || held_back(drops).has_value();
        });
        --waiting_;
    }
}

std::optional<Pool::Lease> Pool::acquire_new(std::stop_token stop, Retry retry_refused, bool past_refusal) {
    const std::span<const std::chrono::milliseconds> pauses = retry_refused.value_or(options_.retry_refused);
    const int caller = options_.logins_at_once;
    std::unique_lock lock(mutex_);
    auto room = [this, caller] { return open_locked() < options_.limit && logging_in_ < at_once(caller); };
    // Closing an idle connection makes room under the limit, not among the logins at once.
    auto closable = [this, caller] {
        return !idle_.empty() && open_locked() >= options_.limit && logging_in_ < at_once(caller);
    };
    const std::uint64_t drops = drops_;
    // A refusal remembered: only a Test the person asked for logs in past it, and only past the one
    // there when it started; one kept while it waits (another caller's login) is its answer too.
    const std::uint64_t seen = refusals_kept_;
    auto stopped_by_refusal = [&] { return refused_.has_value() && !(past_refusal && seen == refusals_kept_); };
    std::size_t waited = 0; // as acquire's
    std::optional<std::uint64_t> behind; // as acquire's
    for (;;) {
        if (stop.stop_requested()) return std::nullopt;
        if (stopped_by_refusal()) throw remembered_error(*refused_);
        if (const Error* e = lone_failed(behind)) throw Error(*e);
        if (const auto why = held_back(drops)) {
            if (waited >= pauses.size()) throw not_now(*why);
            changed_.wait_for(lock, stop, pauses[waited++], [&] { return stopped_by_refusal() || !held_back(drops); });
            continue;
        }
        if (room()) {
            bool over = false;
            auto lease = log_in(lock, stop, pauses, over, past_refusal);
            if (!over) return lease;
            continue; // as acquire's
        }
        if (closable()) {
            std::unique_ptr<Session> drop = std::move(idle_.front().session);
            idle_.pop_front();
            lock.unlock();
            drop.reset(); // outside the lock: a disconnect talks to the server
            announce();
            lock.lock();
            continue;
        }
        behind = lone_failures_;
        ++waiting_;
        changed_.wait(lock, stop,
                      [&] { return room() || closable() || stopped_by_refusal() || held_back(drops).has_value(); });
        --waiting_;
    }
}

std::optional<Pool::Lease> Pool::acquire_remembered(std::stop_token stop, Retry retry_refused, int logins_at_once) {
    bool trying = false; // this caller logs in while none of these logins has worked yet
    {
        std::unique_lock lock(mutex_);
        // The failure that still holds, if any: the one every caller's acquire keeps, else this one's own.
        auto failed = [this]() -> const Error* {
            if (refused_) return &refused_->error;
            if (!login_failure_) return nullptr;
            const LoginFailure& f = *login_failure_;
            const bool holds =
                f.error.kind == budget::Failure::fatal || Clock::now() - f.since < options_.login_failure_holds;
            return holds ? &f.error : nullptr;
        };
        if (!changed_.wait(lock, stop, [&] { return !idle_.empty() || failed() != nullptr || !login_trying_; })) {
            return std::nullopt;
        }
        // An idle connection costs no login, whatever failed before (another caller's login worked).
        if (!idle_.empty()) {
            std::unique_ptr<Session> session = std::move(idle_.back().session);
            idle_.pop_back();
            ++leased_;
            handed_out_locked();
            return Lease(this, std::move(session), true);
        }
        if (refused_) throw remembered_error(*refused_);
        if (const Error* f = failed()) throw Error(*f);
        if (!login_works_) trying = login_trying_ = true;
    }
    // Its outcome, for the next ones.
    auto outcome = [&](std::optional<LoginFailure> failure, bool worked) {
        {
            std::scoped_lock lock(mutex_);
            if (trying) login_trying_ = false;
            if (failure) {
                login_failure_ = std::move(failure);
                login_works_ = false;
            } else if (worked) {
                login_failure_.reset();
                login_works_ = true;
            }
        }
        changed_.notify_all();
    };
    std::optional<Lease> lease;
    try {
        lease = acquire(std::move(stop), retry_refused, logins_at_once);
    } catch (const Error& e) {
        // "Not now" made no login: nothing failed to keep. Nor does a failure beside another grab's
        // connections: it may pass once that one is done. Nor one on this PC (the agent, a key
        // file): the next try works once that is put right. One the pool remembers for every
        // caller is kept there already, and a jump host's refused login by jump.cpp, where the jump
        // host's own Test, Trust or save ends it.
        const bool jumps = e.from == budget::From::jump_host && held(e.problem);
        const bool keep = !e.not_now && !e.beside_others && !e.remembered && !jumps && e.problem.stage != Stage::this_pc;
        outcome(keep ? std::optional(LoginFailure{.error = e, .since = Clock::now()}) : std::nullopt, false);
        throw;
    } catch (...) {
        outcome(std::nullopt, false);
        throw;
    }
    outcome(std::nullopt, lease.has_value());
    return lease;
}

void Pool::forget_login_failure() {
    {
        std::scoped_lock lock(mutex_);
        refused_.reset();
        login_failure_.reset();
        ++forgets_;
    }
    changed_.notify_all();
}

void Pool::try_again() {
    {
        std::scoped_lock lock(mutex_);
        refused_.reset();
        login_failure_.reset();
        // What a refused login left as the answer to "can files be checked here" goes with it, or
        // Verify would stay off after the login works. One the server gave stays.
        if (hash_asked_.answer && !hash_asked_.answer->works && hash_asked_.answer->failure == HashFailure::login) {
            hash_asked_.answer.reset();
        }
    }
    changed_.notify_all();
}

std::optional<Pool::Remembered> Pool::remembered() const {
    std::scoped_lock lock(mutex_);
    return refused_;
}

void Pool::remember(Remembered kept) {
    {
        std::scoped_lock lock(mutex_);
        worked_at_.reset();
        ++refusals_met_;
        trouble_ = kept.error.problem;
        refused_ = std::move(kept);
        ++refusals_kept_;
    }
    changed_.notify_all();
}

std::optional<Problem> Pool::trouble(std::string_view error) const {
    std::scoped_lock lock(mutex_);
    if (!trouble_ || !error.contains(trouble_->what)) return std::nullopt;
    return trouble_;
}

std::string Pool::take_hint(std::string_view error) {
    std::scoped_lock lock(mutex_);
    if (!trouble_ || trouble_->hint.empty() || trouble_->hint == hint_given_ || !error.contains(trouble_->what)) return {};
    hint_given_ = trouble_->hint;
    return hint_given_;
}

const Error* Pool::lone_failed(std::optional<std::uint64_t> waited) const {
    if (!waited || *waited == lone_failures_ || !lone_failure_) return nullptr;
    return &*lone_failure_;
}

Error Pool::remembered_error(const Remembered& kept) {
    Error e = kept.error;
    e.remembered = true;
    return e;
}

void Pool::on_refusal(OnRefusal hook) {
    std::scoped_lock lock(mutex_);
    on_refusal_ = std::move(hook);
}

void Pool::on_busy(OnBusy hook) {
    {
        std::scoped_lock lock(mutex_);
        on_busy_ = std::move(hook);
    }
    announce();
}

void Pool::others_connected(Others check) {
    std::scoped_lock lock(mutex_);
    others_ = std::move(check);
}

bool Pool::others_there() {
    Others check;
    {
        std::scoped_lock lock(mutex_);
        check = others_;
    }
    return check && check();
}

std::uint64_t Pool::drops() const {
    std::scoped_lock lock(mutex_);
    return told_drops_;
}

void Pool::announce() {
    const std::scoped_lock order(announce_mutex_);
    OnBusy hook;
    bool busy = false;
    {
        std::scoped_lock lock(mutex_);
        busy = open_locked() > 0;
        if (!on_busy_ || busy == busy_said_) return;
        busy_said_ = busy;
        hook = on_busy_;
    }
    hook(busy);
}

std::optional<Pool::Try> Pool::begin_try(const std::stop_token& stop, bool again) {
    std::unique_lock lock(mutex_);
    // One at a time covers a login's own tries again too: one started before the crowd turned
    // others away waits for theirs to end.
    if (!changed_.wait(lock, stop, [this] { return connecting_ == 0 || !rule_.one_at_a_time(now()); })) {
        return std::nullopt;
    }
    // A login that waited its turn (or between its tries) while the limit dropped below what is open,
    // itself counted, isn't made: its caller looks again (acquire looked before it started). Nor a
    // try again while the pool holds its logins back: the pause after a refusal with connections open.
    if (open_locked() > options_.limit) return Try{.started = {}, .others = 0, .mark = 0, .held = true, .over = true};
    if (again && logged_in_locked() > 0 && rule_.paused(now())) {
        return Try{.started = {}, .others = 0, .mark = 0, .held = true, .over = false};
    }
    Try t{.started = now(), .others = connecting_, .mark = connects_, .held = false, .over = false};
    ++connecting_;
    ++connects_;
    return t;
}

void Pool::end_try(Try& t) {
    {
        std::scoped_lock lock(mutex_);
        --connecting_;
        // Those under way as it started, and every one started after it.
        t.others += static_cast<int>(connects_ - t.mark - 1);
    }
    changed_.notify_all();
}

void Pool::report(const Error& e, Try& t, bool end) {
    std::vector<std::unique_ptr<Session>> drop; // closed outside the lock: a disconnect talks to the server
    Report r;
    OnRefusal hook;
    {
        std::scoped_lock lock(mutex_);
        if (end) {
            --connecting_;
            t.others += static_cast<int>(connects_ - t.mark - 1); // as end_try
        }
        r.refusal = budget::Refusal{.open = logged_in_locked(),
                                    .others = t.others,
                                    .from = e.from,
                                    .before_hello = e.before_hello,
                                    .hello = hello_,
                                    .said = e.said,
                                    .ended = e.ended};
        r.verdict = rule_.refused(r.refusal, t.started, options_.limit, now());
        ++usage_.refusals;
        if (r.verdict.lowered) {
            // The pool follows at once; idle connections over it close, and callers waiting for
            // room above it are told "not now" (held_back).
            options_.limit = r.verdict.limit;
            ++drops_;
            while (logged_in_locked() > options_.limit && !idle_.empty()) {
                drop.push_back(std::move(idle_.front().session));
                idle_.pop_front();
            }
        }
        hook = on_refusal_;
    }
    changed_.notify_all();
    drop.clear();
    r.what = e.what();
    r.others = others_there();
    if (hook) hook(r);
    if (r.verdict.lowered) {
        // The owner's seats follow the drop now (its hook lowered them): a seat taken from here on
        // is within the new limit (acquire's `seated`).
        std::scoped_lock lock(mutex_);
        ++told_drops_;
    }
}

std::optional<Pool::Lease> Pool::log_in(std::unique_lock<std::mutex>& lock, const std::stop_token& stop,
                                        std::span<const std::chrono::milliseconds> pauses, bool& over, bool cut) {
    // A new login, outside the lock: it takes a second or more.
    ++logging_in_;
    const std::uint64_t forgets = forgets_; // a refusal after Trust or a save began isn't kept
    const std::uint64_t met = refusals_met_; // working after a refusal that came meanwhile proves nothing
    lock.unlock();
    announce();
    if (options_.before_login) options_.before_login();
    std::unique_ptr<Session> session;
    std::exception_ptr failed;
    std::optional<Error> refused; // its failure, when the pool remembers it for every caller (Remembered)
    bool capped = false; // turned away through a proxy beside a working connection: a cap
    bool try_open = false; // its last try failed for good and ends below, with its outcome
    for (std::size_t attempt = 0;;) {
        auto t = begin_try(stop, attempt > 0);
        if (!t) { // stopped
            failed = nullptr;
            break;
        }
        // The limit dropped below what is open while it waited: none made, and nothing to rethrow
        // (a try before it was reported already); the caller looks again.
        if (t->over) {
            over = true;
            failed = nullptr;
            break;
        }
        // Held back, no login made: the caller's next pause, or the refusal once they run out.
        if (!t->held) {
            try {
                session = connect_(cut ? stop : std::stop_token());
                failed = nullptr;
                break; // its try ends below, with its outcome
            } catch (Error& e) {
                if (e.cancelled) { // its caller gave up: no outcome at all, for it or for those behind it
                    try_open = true;
                    failed = nullptr;
                    break;
                }
                if (e.kind != budget::Failure::refused) {
                    try_open = true;
                    // Not the jump host's own: jump.cpp remembers that, and its Trust or save ends it.
                    if (held(e.problem) && e.from != budget::From::jump_host) {
                        // One another path of the program met (login_turn.hpp) keeps its time.
                        if (!e.refused_at) e.refused_at = std::chrono::system_clock::now();
                        refused.emplace(e);
                    }
                    failed = std::current_exception();
                    break;
                }
                failed = std::current_exception();
                // Turned away through a proxy (PROXIES.md 3.4): a cap only beside a working
                // connection to the server, else what it is alone (a proxy that doesn't allow the
                // server, a server that is down: ssh -D closes without a word for a closed port or
                // an unknown name), neither tried again nor taken for a limit to learn. That waits
                // for the other logins, so this one's try ends first.
                if (e.proxied && !capped) {
                    end_try(*t);
                    capped = beside_working(stop);
                    if (stop.stop_requested()) {
                        failed = nullptr;
                        break;
                    }
                    if (!capped) {
                        // While another grab holds connections there, the words say so: they may be
                        // what the proxy or the server is full of.
                        const bool others = others_there();
                        Error alone(*e.proxied, others ? held_text(e) : std::string(e.what()));
                        alone.beside_others = others && e.from != budget::From::jump_host; // its words as they were
                        failed = std::make_exception_ptr(alone);
                        break;
                    }
                    report(e, *t, false); // once per refusal, retries too
                } else {
                    report(e, *t, true); // ended and judged at once
                }
            } catch (...) {
                try_open = true;
                failed = std::current_exception();
                break;
            }
        }
        if (attempt >= pauses.size()) break;
        std::unique_lock pause(mutex_);
        changed_.wait_for(pause, stop, pauses[attempt++], [] { return false; });
        if (stop.stop_requested()) {
            failed = nullptr;
            break;
        }
    }
    std::string hello;
    if (session) hello = session->hello();
    lock.lock();
    --logging_in_;
    // Its try ends under the same lock as its login ends (as a refusal's report ends and judges): a
    // login waiting its turn behind it never sees it ended and not yet open (nor the pause one that
    // worked ends still on: "not now"), or a failed one still counted, and a connection given back
    // meanwhile counts it.
    if (session || try_open) --connecting_;
    if (session) {
        ++leased_;
        ++logins_worked_;
        if (met == refusals_met_) worked_at_ = now();
        lone_failure_.reset();
        // Any caller's login that works (a download's, Browse's, a Test's) ends what failed before:
        // same pool, same target.
        refused_.reset();
        login_failure_.reset();
        login_works_ = true;
        if (!trouble_ || trouble_->stage != Stage::after_login) {
            trouble_.reset();
            hint_given_.clear();
        }
        rule_.worked(logged_in_locked());
        handed_out_locked();
        if (!hello.empty()) hello_ = std::move(hello);
    }
    if (failed && !session) trouble_ = problem_in(failed);
    // Remembered under the lock its login ends under: the callers waiting for room see it as they
    // wake, and none of them logs in. Not one from a login begun before Trust or a save: it was
    // made with what they replaced.
    if (refused) {
        // Kept or not, it ends the proof: what follows goes one login at a time, whatever is open.
        worked_at_.reset();
        ++refusals_met_;
    }
    if (refused && forgets == forgets_) {
        const auto at = refused->refused_at.value_or(std::chrono::system_clock::now());
        refused_ = Remembered{.error = std::move(*refused), .at = at};
        ++refusals_kept_;
    } else if (failed && !session && !refused && unproven()) {
        // A lone login that failed and isn't held: the callers that waited behind it take its
        // outcome (a server that doesn't answer costs one connect timeout, not one per caller).
        // Turned away (LIMITS.md) and "not now" stay as they are.
        try {
            std::rethrow_exception(failed);
        } catch (const Error& e) {
            if (e.kind != budget::Failure::refused && !e.not_now) {
                lone_failure_ = e;
                ++lone_failures_;
            }
        } catch (...) { // NOLINT(bugprone-empty-catch): not an ssh::Error, the next caller logs in
        }
    }
    changed_.notify_all();
    if (open_locked() == 0) { // none made, nothing else open: the program isn't connected there now
        lock.unlock();
        announce();
        lock.lock();
    }
    if (failed) std::rethrow_exception(failed);
    if (!session) return std::nullopt;
    return Lease(this, std::move(session), false);
}

bool Pool::beside_working(const std::stop_token& stop) {
    std::unique_lock lock(mutex_);
    // An idle one counts: it holds the proxy's place between two files of a download.
    auto open = [this] { return leased_ > 0 || !idle_.empty(); };
    if (open()) return true;
    // Other logins under way (a cold pool's walk and workers log in at once): their outcome
    // decides. Each one turned away this way waits too, so they don't wait for each other.
    const auto worked = logins_worked_;
    ++deciding_;
    changed_.notify_all();
    changed_.wait(lock, stop, [&] { return open() || logins_worked_ != worked || logging_in_ <= deciding_; });
    --deciding_;
    return open() || logins_worked_ != worked;
}

void Pool::give_back(std::unique_ptr<Session> session, bool broken) {
    std::unique_ptr<Session> drop; // closed outside the lock: a disconnect talks to the server
    {
        std::lock_guard lock(mutex_);
        --leased_;
        if (auto why = session->trouble()) trouble_ = std::move(why);
        // Over the limit with the logins connecting now (they will be open): closed. Logins waiting
        // their turn don't count: one over a limit lowered meanwhile isn't made, and takes this
        // one instead of a login of its own (begin_try's `over`).
        if (broken || !session->reusable() || logged_in_locked() + connecting_ >= options_.limit) {
            drop = std::move(session);
        } else {
            idle_.push_back(Idle{.session = std::move(session), .since = Clock::now()});
        }
    }
    changed_.notify_all();
    if (drop) {
        drop.reset();
        announce();
    }
}

void Pool::set_limit(int limit) {
    std::vector<std::unique_ptr<Session>> drop;
    {
        std::lock_guard lock(mutex_);
        options_.limit = std::max(limit, 1);
        // As give_back counts: logins waiting their turn over it aren't made (begin_try's `over`).
        while (logged_in_locked() + connecting_ > options_.limit && !idle_.empty()) {
            drop.push_back(std::move(idle_.front().session));
            idle_.pop_front();
        }
    }
    changed_.notify_all();
    if (!drop.empty()) {
        drop.clear();
        announce();
    }
}

int Pool::limit() const {
    std::lock_guard lock(mutex_);
    return options_.limit;
}

void Pool::probe(int from) {
    std::scoped_lock lock(mutex_);
    rule_.probe(from);
    rule_.opened(logged_in_locked()); // one more open already (an earlier user's): it worked as it started
}

void Pool::end_probe() {
    std::scoped_lock lock(mutex_);
    rule_.end_probe();
}

budget::Probe Pool::probing() const {
    std::scoped_lock lock(mutex_);
    return rule_.probing();
}

Pool::Usage Pool::usage() const {
    std::scoped_lock lock(mutex_);
    return usage_;
}

int Pool::logged_in() const {
    std::scoped_lock lock(mutex_);
    return logged_in_locked();
}

int Pool::open() const {
    std::lock_guard lock(mutex_);
    return open_locked();
}

int Pool::idle() const {
    std::lock_guard lock(mutex_);
    return static_cast<int>(idle_.size());
}

int Pool::waiting() const {
    std::scoped_lock lock(mutex_);
    return waiting_;
}

void Pool::close_idle(Clock::time_point now) {
    std::vector<std::unique_ptr<Session>> drop;
    {
        std::lock_guard lock(mutex_);
        while (!idle_.empty()) {
            // The oldest first; the last one left is the most recently used.
            const auto after = idle_.size() == 1 ? std::max(options_.idle_close, options_.keep_newest) : options_.idle_close;
            if (now - idle_.front().since < after) break;
            drop.push_back(std::move(idle_.front().session));
            idle_.pop_front();
        }
    }
    if (!drop.empty()) {
        changed_.notify_all();
        drop.clear();
        announce();
    }
}

void Pool::trim_idle(int keep) {
    std::vector<std::unique_ptr<Session>> drop;
    {
        std::scoped_lock lock(mutex_);
        while (std::cmp_greater(idle_.size(), std::max(keep, 0))) {
            drop.push_back(std::move(idle_.front().session));
            idle_.pop_front();
        }
    }
    if (!drop.empty()) {
        changed_.notify_all();
        drop.clear();
        announce();
    }
}

void Pool::leave_room() {
    int keep = 0;
    {
        std::scoped_lock lock(mutex_);
        keep = options_.limit - 1 - leased_ - logging_in_;
    }
    trim_idle(keep);
}

template <class Check>
std::optional<Check> Pool::ask(Asked<Check>& asked, const std::stop_token& stop,
                               const std::function<std::optional<Check>()>& check) {
    std::unique_lock lock(mutex_);
    auto known = [&] { return asked.answer && Clock::now() - asked.since < holds(*asked.answer); };
    if (!changed_.wait(lock, stop, [&] { return known() || !asked.asking; })) return std::nullopt;
    if (known()) return asked.answer;
    // This caller asks; the others wait for its answer.
    asked.asking = true;
    lock.unlock();
    std::optional<Check> answer;
    try {
        answer = check();
    } catch (...) {
        lock.lock();
        asked.asking = false;
        lock.unlock();
        changed_.notify_all();
        throw;
    }
    lock.lock();
    asked.asking = false;
    if (answer) {
        asked.answer = answer;
        asked.since = Clock::now();
        // An answer an earlier run saved holds from when the server gave it.
        if constexpr (std::is_same_v<Check, FindCheck>) {
            if (answer->checked > 0) {
                const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::system_clock::now().time_since_epoch()).count();
                asked.since -= std::chrono::seconds(std::max<std::int64_t>(0, now - answer->checked));
            }
        }
    }
    lock.unlock();
    changed_.notify_all();
    return answer;
}

Pool::Clock::duration Pool::holds(const FindCheck& check) const {
    return check.lasting ? options_.find_check_trust : options_.find_check_expiry;
}

Pool::Clock::duration Pool::holds(const HashCheck& check) const {
    return check.lasting ? Clock::duration::max() : Clock::duration(options_.find_check_expiry);
}

std::optional<FindCheck> Pool::find_check(std::stop_token stop, const std::function<std::optional<FindCheck>()>& check) {
    return ask(find_asked_, stop, check);
}

void Pool::forget_find_check() {
    std::scoped_lock lock(mutex_);
    find_asked_.answer.reset();
}

std::optional<HashCheck> Pool::hash_check(std::stop_token stop, const std::function<std::optional<HashCheck>()>& check) {
    return ask(hash_asked_, stop, check);
}

void Pool::set_hash_check(std::optional<HashCheck> answer) {
    std::scoped_lock lock(mutex_);
    hash_asked_.answer = std::move(answer);
    hash_asked_.since = Clock::now();
}

std::optional<Pool::Turn> Pool::hash_turn(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, stop, [this] { return hashing_ < options_.hashes_at_once; })) return std::nullopt;
    ++hashing_;
    return Turn(this);
}

int Pool::hashes_at_once() const {
    std::scoped_lock lock(mutex_);
    return options_.hashes_at_once;
}

Pool::Turn& Pool::Turn::operator=(Turn&& other) noexcept {
    if (this != &other) {
        release();
        pool_ = std::exchange(other.pool_, nullptr);
    }
    return *this;
}

void Pool::Turn::release() {
    if (!pool_) return;
    {
        std::scoped_lock lock(pool_->mutex_);
        --pool_->hashing_;
    }
    pool_->changed_.notify_all();
    pool_ = nullptr;
}

Pool::Lease::Lease(Lease&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), session_(std::move(other.session_)), broken_(other.broken_),
      reused_(other.reused_) {}

Pool::Lease& Pool::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        release();
        pool_ = std::exchange(other.pool_, nullptr);
        session_ = std::move(other.session_);
        broken_ = other.broken_;
        reused_ = other.reused_;
    }
    return *this;
}

Pool::Lease::~Lease() { release(); }

void Pool::Lease::release() {
    if (pool_ && session_) pool_->give_back(std::move(session_), broken_);
    pool_ = nullptr;
}

Pool::Options Pools::download_options(int limit) {
    Pool::Options o;
    o.limit = limit;
    o.idle_close = std::chrono::seconds(15);
    o.keep_newest = std::chrono::seconds(60);
    o.retry_refused = {};
    o.one_until_worked = true;
    return o;
}

Pools::OnRefusal Pools::on_refusal(OnRefusal hook) {
    std::scoped_lock lock(hook_->mutex);
    return std::exchange(hook_->hook, std::move(hook));
}

std::vector<std::string> refusal_logged(std::string_view server, const Report& r) {
    const char* lesson = r.verdict.lesson == budget::Lesson::gate           ? "gate"
                         : r.verdict.lesson == budget::Lesson::crowd        ? "crowd"
                         : r.verdict.lesson == budget::Lesson::nothing_open ? "nothing open"
                         : r.verdict.lesson == budget::Lesson::candidate    ? "candidate"
                         : r.verdict.lesson == budget::Lesson::try_failed   ? "try failed"
                         : r.verdict.lowered                                ? "learned"
                                                                            : "confirmed";
    // A limit learned while another grab is connected there isn't remembered (decision 5): the line
    // says so, as the program's own "not remembered" line after it does.
    const std::string named = local::shown(server);
    return {named, std::format("turned away: {}", lesson),
            budget::told(named, r.refusal, r.verdict, !r.others), budget::evidence(r.refusal), r.what};
}

std::shared_ptr<Pool> Pools::get(const std::string& server, const Target& target, int limit) {
    std::lock_guard lock(mutex_);
    auto it = pools_.find(server);
    if (it != pools_.end() && it->second.target == target) {
        it->second.pool->set_limit(limit);
        return it->second.pool;
    }
    auto options = download_options(limit);
    options.hashes_at_once = hashes_at_once_for(target.host);
    auto pool = std::make_shared<Pool>(
        [target = Target(target), server = std::string(server)](const std::stop_token& stop) {
            return open_session(target, server, Watch{.stop = stop, .trying = {}});
        },
        std::move(options));
    // Each refusal once in the log, by the pool where it happened, then to the program's hook.
    pool->on_refusal([hook = hook_, name = std::make_shared<const std::string>(server)](const Report& r) {
        log::write("connections", refusal_logged(*name, r));
        if (r.verdict.lasting) log::write("connections", {local::shown(*name), "still turned away", budget::still_text(local::shown(*name), r.refusal.open)});
        OnRefusal h;
        {
            std::scoped_lock held(hook->mutex);
            h = hook->hook;
        }
        if (h) h(*name, r);
    });
    // The program's mark for the address the server's cap belongs to, while the pool has
    // connections, and the others' (LIMITS.md 3.8).
    if (marks_) {
        const auto place = std::make_shared<const limit_mark::Place>(
            limit_mark::Place{.address = limit_mark::address(target.host, target.port), .server = server});
        pool->on_busy([marks = marks_, place](bool busy) { marks->connected(*place, busy); });
        pool->others_connected([marks = marks_, place] { return marks->others(*place); });
    }
    pools_[server] = Entry{.target = target, .pool = pool};
    return pool;
}

void Pools::mark(std::shared_ptr<limit_mark::Marks> marks) {
    std::scoped_lock lock(mutex_);
    marks_ = std::move(marks);
}

std::shared_ptr<limit_mark::Marks> Pools::marks() {
    std::scoped_lock lock(mutex_);
    return marks_;
}

bool Pools::has(const std::string& server, const Target& target) {
    std::scoped_lock lock(mutex_);
    const auto it = pools_.find(server);
    return it != pools_.end() && it->second.target == target;
}

std::shared_ptr<Pool> Pools::current(const std::string& server) {
    std::scoped_lock lock(mutex_);
    const auto it = pools_.find(server);
    return it == pools_.end() ? nullptr : it->second.pool;
}

Pool::Usage Pools::usage(const std::string& server) {
    std::scoped_lock lock(mutex_);
    const auto it = pools_.find(server);
    return it != pools_.end() && it->second.pool ? it->second.pool->usage() : Pool::Usage{.refusals = 0, .full = 0};
}

void Pools::forget_find_check(const std::string& server) {
    std::lock_guard lock(mutex_);
    if (const auto it = pools_.find(server); it != pools_.end() && it->second.pool) it->second.pool->forget_find_check();
}

void Pools::forget_hash_check(const std::string& server) {
    std::lock_guard lock(mutex_);
    if (const auto it = pools_.find(server); it != pools_.end() && it->second.pool) it->second.pool->set_hash_check(std::nullopt);
}

void Pools::forget_login_failure(const std::string& server) {
    std::shared_ptr<Pool> pool;
    Target own;
    {
        std::scoped_lock lock(mutex_);
        const auto it = pools_.find(server);
        if (it == pools_.end()) return;
        pool = it->second.pool;
        own = it->second.target;
    }
    jump::forget_failure(own); // as a jump host of others, and any login of it
    if (pool) pool->forget_login_failure();
}

void Pools::remember(const std::string& server, const Target& target, int limit, const Pool::Remembered& kept) {
    // In the words of the server as it was saved: its name may have been typed anew since the login.
    const bool direct = target.proxy.kind == proxy::Kind::none && !target.jump;
    Pool::Remembered own{.error = said_for({.server = server, .user = target.user, .host = target.host, .port = target.port, .direct = direct},
                                           kept.error),
                         .at = kept.at};
    own.error.refused_at = own.at;
    keep_refusal(target, own.error);
    get(server, target, limit)->remember(std::move(own));
}

void Pools::try_again(const std::string& server) {
    std::vector<std::shared_ptr<Pool>> pools; // the server's, and its jump host's own
    Target own;
    {
        std::scoped_lock lock(mutex_);
        const auto it = pools_.find(server);
        if (it == pools_.end()) return;
        own = it->second.target;
        for (const auto& [name, entry] : pools_) {
            if (entry.pool && (name == server || (own.jump && entry.target == own.jump->target))) pools.push_back(entry.pool);
        }
    }
    jump::forget_failure(own);
    if (own.jump) jump::forget_failure(own.jump->target);
    for (const auto& pool : pools) pool->try_again();
}

std::vector<std::string> Pools::stopped_by_key(const std::string& host, int port) { return stopped_at(host, port, false); }

std::vector<std::string> Pools::key_settled(const std::string& host, int port) { return stopped_at(host, port, true); }

std::vector<std::string> Pools::stopped_at(const std::string& host, int port, bool settled) {
    std::vector<std::pair<std::string, Entry>> those;
    {
        std::scoped_lock lock(mutex_);
        those.assign(pools_.begin(), pools_.end());
    }
    const auto there = [&](const Target& t) { return t.host == host && t.port == port; };
    std::vector<std::string> out;
    std::vector<Target> logins; // what the jump-host registry keeps of a login there, forgotten once all are read
    for (const auto& [name, entry] : those) {
        const auto& jump = entry.target.jump;
        // A pool keeps the refusals of its server's own logins alone; a jump host's are jump.cpp's.
        const auto kept = entry.pool ? entry.pool->remembered() : std::nullopt;
        const bool own = kept && there(entry.target) && about_host_key(kept->error.problem.kind);
        bool at_jump = false;
        if (jump && there(jump->target)) {
            const auto failure = jump::kept_failure(jump->target);
            at_jump = failure && about_host_key(failure->problem.kind);
            if (at_jump) logins.push_back(jump->target);
        }
        if (!own && !at_jump) continue;
        out.push_back(name);
        if (settled && own) entry.pool->try_again();
    }
    if (settled) {
        for (const auto& login : logins) jump::forget_failure(login);
    }
    return out;
}

std::optional<Refused> Pools::refused(const std::string& server) {
    std::shared_ptr<Pool> pool;
    JumpRef jump;
    {
        std::scoped_lock lock(mutex_);
        const auto it = pools_.find(server);
        if (it == pools_.end()) return std::nullopt;
        pool = it->second.pool;
        jump = it->second.target.jump;
    }
    if (pool) {
        if (const auto kept = pool->remembered()) return refused_login(kept->error);
    }
    if (jump) {
        if (const auto kept = jump::kept_failure(jump->target)) return refused_login(*kept);
    }
    return std::nullopt;
}

void Pools::forget(const std::string& server) {
    std::shared_ptr<Pool> pool;
    Target own;
    {
        std::scoped_lock lock(mutex_);
        const auto it = pools_.find(server);
        if (it == pools_.end()) return;
        pool = std::move(it->second.pool);
        own = std::move(it->second.target);
        pools_.erase(it);
    }
    jump::forget_failure(own);
    if (!pool) return;
    pool->trim_idle(0);
    pool->forget_find_check();
    pool->set_hash_check(std::nullopt);
    pool->forget_login_failure();
}

} // namespace grab::ssh
