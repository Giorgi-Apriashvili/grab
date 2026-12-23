#include "login_turn.hpp"

#include "proxy.hpp"
#include "ssh.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace grab::ssh {

// Under LoginTurns::mutex.
struct LoginTurn::Entry {
    bool busy = false; // a login goes on whose outcome the others wait for
    // When one was last let in, unless one was refused since.
    std::optional<std::chrono::steady_clock::time_point> worked_at;
    std::optional<Error> refused;
};

struct LoginTurns {
    std::mutex mutex;
    std::condition_variable_any changed;
    std::map<std::string, std::shared_ptr<LoginTurn::Entry>> all; // by login_key
    std::function<std::chrono::steady_clock::time_point()> clock;  // empty: the system's

    static LoginTurns& get() {
        static LoginTurns t;
        return t;
    }
    // Under mutex.
    std::shared_ptr<LoginTurn::Entry>& of(const std::string& key) {
        auto& e = all[key];
        if (!e) e = std::make_shared<LoginTurn::Entry>();
        return e;
    }
    [[nodiscard]] std::chrono::steady_clock::time_point now() const { return clock ? clock() : std::chrono::steady_clock::now(); }
    [[nodiscard]] bool works(const LoginTurn::Entry& e) const { return e.worked_at && now() - *e.worked_at < login_proof; }
};

namespace {

// What makes two logins the same one: the server, the user, the way to it and every way to log in. As a digest,
// so that no password stays here once its server was edited or removed. Not the times, the bind address or
// where the pins are: the server's answer doesn't depend on them.
// The secrets among them are copied once, into a buffer of the right size from the start, and wiped there.
std::string login_key(const Target& t) {
    const std::string host = util::to_lower(t.host);
    const std::string port = std::to_string(t.port);
    const std::string agent_key_file = util::path_to_utf8(t.agent_key_file);
    const std::string key_file = util::path_to_utf8(t.key_file);
    const std::string through = t.proxy.kind != proxy::Kind::none ? proxy::said(t.proxy) : std::string();
    const std::string jump = t.jump ? login_key(t.jump->target) : std::string();
    const std::array<std::string_view, 12> fields{host,     port,  t.user,           t.agent ? "agent" : "", agent_key_file, t.agent_key,
                                                  key_file, t.key_pem, t.key_passphrase, t.password,             through,        jump};
    constexpr std::size_t length_most = 21; // of a field's length and the two marks around it
    std::size_t size = 0;
    for (const auto field : fields) size += field.size() + length_most + 1;
    std::string all;
    all.reserve(size);
    for (const auto field : fields) {
        all += std::to_string(field.size());
        all += ':';
        all += field;
        all += ';';
    }
    std::string key = util::sha256_hex(all);
    std::ranges::fill(all, '\0');
    return key;
}

[[noreturn]] void throw_kept(const Error& kept, const About& a) {
    Error e = said_for(a, kept);
    e.remembered = true;
    throw e;
}

} // namespace

LoginTurn::LoginTurn(const Target& t, const About& a, const std::stop_token& stop) : turns_(&LoginTurns::get()) {
    auto& turns = *turns_;
    std::unique_lock lock(turns.mutex);
    entry_ = turns.of(login_key(t));
    for (;;) {
        if (entry_->refused) throw_kept(*entry_->refused, a);
        if (turns.works(*entry_)) return;
        if (!entry_->busy) {
            entry_->busy = mine_ = true;
            return;
        }
        if (connections_closing()) throw closing_error();
        if (stop.stop_requested()) throw cancelled_error();
        // The program closing is looked at a few times a second, as every wait of a connection does.
        turns.changed.wait_for(lock, stop, std::chrono::milliseconds(250),
                               [&] { return entry_->refused || turns.works(*entry_) || !entry_->busy; });
    }
}

LoginTurn::~LoginTurn() {
    if (!mine_) return;
    {
        std::scoped_lock lock(turns_->mutex);
        entry_->busy = false;
    }
    turns_->changed.notify_all();
}

void LoginTurn::worked() {
    auto& turns = *turns_;
    {
        std::scoped_lock lock(turns.mutex);
        // One refused meanwhile stays so: this one began before it, and says nothing of the next.
        if (!entry_->refused) entry_->worked_at = turns.now();
    }
    turns.changed.notify_all();
}

void LoginTurn::failed(Error& e) {
    // Only the login's own refusal: never one of the jump host it goes through, which has its own entry.
    if (!e.login || !server_counted(e.problem.kind)) return;
    e.refused_at = std::chrono::system_clock::now();
    std::scoped_lock lock(turns_->mutex);
    entry_->worked_at.reset();
    entry_->refused = e;
}

void check_refused(const Target& t, const About& a) {
    auto& turns = LoginTurns::get();
    std::scoped_lock lock(turns.mutex);
    const auto it = turns.all.find(login_key(t));
    if (it != turns.all.end() && it->second->refused) throw_kept(*it->second->refused, a);
}

void keep_refusal(const Target& t, const Error& e) {
    if (!e.login || !server_counted(e.problem.kind)) return;
    auto& turns = LoginTurns::get();
    std::scoped_lock lock(turns.mutex);
    auto& entry = *turns.of(login_key(t));
    entry.worked_at.reset();
    entry.refused = e;
}

void forget_refusal(const Target& t) {
    auto& turns = LoginTurns::get();
    std::scoped_lock lock(turns.mutex);
    if (const auto it = turns.all.find(login_key(t)); it != turns.all.end()) it->second->refused.reset();
}

void set_login_clock(std::function<std::chrono::steady_clock::time_point()> now) {
    auto& turns = LoginTurns::get();
    std::scoped_lock lock(turns.mutex);
    turns.clock = std::move(now);
}

} // namespace grab::ssh
