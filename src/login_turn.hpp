#pragma once

// One refused login for one wrong password, however many paths of the program log in with it
// (ADD-SERVER.md 5.9, chunk 3b): a server's own pool, a Test's, and the jump-host logins of every server
// behind it (jump.cpp). A pool remembers a refusal for its own callers (Pool::Remembered) and a jump host's
// login for the servers behind it; here the one is told the other's. Connection::open asks it when the
// program logs in (Watch::once).

#include "ssh.hpp"
#include "ssh_words.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <stop_token>

namespace grab::ssh {

struct LoginTurns; // every login's place, in login_turn.cpp

// How long a login that worked says the next ones will, as a pool takes it (Pool::Options::login_proof): the
// password may have changed on the server since.
inline constexpr std::chrono::minutes login_proof{1};

// The login of `t`, once the server's key is checked and nothing has been sent of it: waits while another
// login with the same details goes on that isn't known to work, so that both aren't refused. While one that
// worked is that fresh (login_proof), none waits. Throws the refusal such a login met, in the words of `a`
// (Error::remembered: this one isn't made), and as every wait on `stop` and the program closing.
class LoginTurn {
public:
    LoginTurn(const Target& t, const About& a, const std::stop_token& stop);
    ~LoginTurn(); // ended otherwise (the link, this PC): the next one goes
    LoginTurn(const LoginTurn&) = delete;
    LoginTurn& operator=(const LoginTurn&) = delete;
    LoginTurn(LoginTurn&&) = delete;
    LoginTurn& operator=(LoginTurn&&) = delete;

    void worked();
    // `e`: what the login ended with. Kept, with its time (Error::refused_at, set here), when the server
    // counted it.
    void failed(Error& e);

private:
    struct Entry;
    friend struct LoginTurns;
    LoginTurns* turns_;
    std::shared_ptr<Entry> entry_;
    bool mine_ = false; // others wait for it
};

// Before anything connects for the login of `t`: throws the refusal kept for it, in the words of `a`.
void check_refused(const Target& t, const About& a);
// `e`, a refusal the login of `t` met before its server was saved so (ADD-SERVER.md 5.5: Save anyway), whose save
// forgot it: kept again, as LoginTurn::failed keeps one.
void keep_refusal(const Target& t, const Error& e);
// A Test, Trust, a save or a click on the server, or on one behind it: its login is made again
// (jump::forget_failure and Pools say so).
void forget_refusal(const Target& t);

// Tests: the clock login_proof goes by; empty: the system's.
void set_login_clock(std::function<std::chrono::steady_clock::time_point()> now);

} // namespace grab::ssh
