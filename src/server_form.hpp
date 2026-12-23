#pragma once

// The window's Add and Edit form on this side of the page (ADD-SERVER.md 5.1, 5.5, 5.7): what a message of it
// holds, its checks with no network, one go at the login that comes before the save, and what is kept of a form
// while it is open. The messages, the threads and what follows a save are the window's (src/gui/app.cpp).
//
// The page sends the whole form with each Save, its passwords too, and keeps what is typed; here every copy of
// them is wiped as the task that got it ends. The keys trusted in a form stay here, never on the page.

#include "json.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

namespace grab::fetch {
class Connections;
} // namespace grab::fetch

namespace grab::server_form {

// A plaintext password or passphrase, overwritten when it is dropped.
class Secret {
public:
    Secret() = default;
    explicit Secret(std::string s) : s_(std::move(s)) {}
    ~Secret() { wipe(); }
    // Swapped, not moved: a short text's bytes would stay behind in the one moved from.
    Secret(Secret&& o) noexcept { s_.swap(o.s_); }
    Secret& operator=(Secret&& o) noexcept {
        if (this != &o) {
            wipe();
            s_.swap(o.s_);
        }
        return *this;
    }
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;
    [[nodiscard]] const std::string& value() const { return s_; }
    [[nodiscard]] bool empty() const { return s_.empty(); }
    void wipe();

private:
    std::string s_;
};

// The form as a Save, or Save anyway, sent it.
struct Sent {
    int form = 0;       // the page's number for it: a higher one each time a form opens
    bool again = false; // Try again was clicked (Open::start)
    server_ops::Save save = server_ops::Save::add;
    servers::NewServer server; // its proxy's password left out: in proxy_secret
    Secret secret;             // exactly as typed: a space at either end is part of it
    Secret proxy_secret;
    std::optional<ssh::Problem> wrong; // the first field that holds nothing a save could take, for check
    void wipe();
};
[[nodiscard]] Sent read(const json::Value& msg);

// `sent`'s details with its passwords in their places, as the calls that log in or save take them; wiped as it goes.
class Typed {
public:
    explicit Typed(const Sent& sent);
    ~Typed();
    Typed(const Typed&) = delete;
    Typed& operator=(const Typed&) = delete;
    Typed(Typed&&) = delete;
    Typed& operator=(Typed&&) = delete;
    [[nodiscard]] const servers::NewServer& server() const { return server_; }
    [[nodiscard]] const std::optional<std::string>& secret() const { return secret_; } // nullopt: none typed

private:
    servers::NewServer server_;
    std::optional<std::string> secret_;
};

// The checks a Save and a Save anyway begin with, on this PC alone (5.1's step 1), the name's first: a taken
// name is said before anything else of the form. The first problem, its `field` the form's; nullopt: go on.
[[nodiscard]] std::optional<ssh::Problem> check(const server_ops::Env& env, const Sent& sent);
// Whether the save logs in first: a new server always, an Edit when what the login goes by changed
// (server_ops::edit_needs_login).
[[nodiscard]] bool needs_login(const server_ops::Env& env, const Sent& sent);

// Whether a failure is a login's that would only be refused again (ssh::held; a jump host's own too), so that
// another with the same details waits for a click: Try again.
[[nodiscard]] bool asks_click(const ssh::Problem& why);
// What is added to a refused login the server counted, before anyone tries again (5.5); "" for the rest.
[[nodiscard]] std::string block_warning(const ssh::Problem& why);

// A go that didn't end in a save.
struct Failed {
    ssh::Problem why;
    server_ops::Anyway anyway = server_ops::Anyway::no;
    std::optional<ssh::Pool::Remembered> refused; // server_ops::Tried's
};
// "serverLoginFailed": the field it is about ("" beside Save), what happened, a hint, the library's own words, the
// warning, whether Save anyway is offered and whether the next login takes a click. Never what was typed as a
// password, nor a key.
[[nodiscard]] json::Value failed_message(int form, const Failed& failed);
// What the card of `saved`, a server saved although `failed`, says of it: a refusal as every other place says it from
// then on, with the server's name and what to edit; the rest as the form said it.
[[nodiscard]] ssh::Problem said_after_save(const Failed& failed, const servers::NewServer& saved);

// The keys are the ones trusted already: whose they are, and what they show beside those ("": nothing).
struct KnownKeys {
    std::string said;
    std::string beside;
};
// Whoever runs a go: the wait it shows and may cancel, the seat an Edit's login takes (server_ops::TakeSeat), and
// who is told that the keys are the ones trusted already for another server there.
struct Waits {
    std::function<ssh::Watch()> watch;
    server_ops::TakeSeat seat;
    std::function<void(const KnownKeys&)> known;
};
// What a go came to. Nothing is written by it.
struct Went {
    enum class How {
        logged_in, // save with `keys` (none: known_hosts' own) and `tested`'s findings
        ask,       // the keys `read` are answered for first
        failed,
        cancelled,
    } how = How::failed;
    std::optional<server_ops::HostKeys> keys;
    server_ops::Tried tested;
    server_ops::ReadKeys read;
    std::string note; // beside `read`: server_ops::fetch_note
    Failed failed;
};
// One go at `sent`, checked already: the server's keys, read only where they must be (server_ops::must_read_keys;
// `kept`: the ones trusted in this form), then one login with the details typed. A login that met other keys has
// them read after all, to be asked about.
[[nodiscard]] Went go(const server_ops::Env& env, const Sent& sent, const std::optional<server_ops::HostKeys>& kept, const Waits& waits);

// The save a go that logged in ends with, or one that needs no login: with the keys of the go, or trusted in the form.
// Returns the save's note.
[[nodiscard]] std::expected<std::string, std::string> save(const server_ops::Env& env, const Sent& sent,
                                                           const std::optional<server_ops::HostKeys>& keys, const server_ops::Findings& found = {});
// Save anyway, after `past` (Open::start_anyway): with the keys trusted in the form, but for a server that couldn't be
// reached, which is saved with none.
[[nodiscard]] std::expected<std::string, std::string> save_anyway(const server_ops::Env& env, const Sent& sent,
                                                                  const std::optional<server_ops::HostKeys>& keys, const Failed& past);

// A seat of saved server `server`'s own connections for its Edit's login test, held while the result lives
// (server_ops::TakeSeat): waits its turn as a Test does, then closes idle connections of its pool so that the
// login, made outside it, is within the server's limit. Null once `stop` is requested.
[[nodiscard]] std::shared_ptr<void> login_seat(fetch::Connections& connections, ssh::Pools& pools, const std::string& server,
                                               const std::stop_token& stop);

// The form open in the window, as this side keeps it: the keys trusted in it, the go that failed, and whether one
// runs. The page numbers its forms: a message of a new one drops what the one before left, and one of a form
// that is closed does nothing. Not synchronized: the window holds its lock.
class Open {
public:
    enum class Start {
        no,   // a closed form's, or one while a go of this form runs: nothing happens
        same, // the details of the refused login once more, with no click on Try again: that failure (last), no login
        yes,  // running, until ended
    };
    // A Save.
    [[nodiscard]] Start start(const Sent& sent);
    // Save anyway: what it goes on from, when `sent` carries exactly the details of the try that failed, for the
    // same server, and that failure allows it; it runs then. nullopt: nothing happens.
    [[nodiscard]] std::optional<Failed> start_anyway(const Sent& sent);
    void ended(int form); // the go, or the save, is over
    // Whether `form` is the open one; and with a go running.
    [[nodiscard]] bool is(int form) const { return form != 0 && form == form_; }
    [[nodiscard]] bool running(int form) const { return is(form) && running_; }
    [[nodiscard]] int form() const { return form_; } // 0: none

    void failed(const Sent& sent, Failed why);
    // The form's login worked, so what failed before is over, whatever becomes of the save.
    void worked(int form);
    [[nodiscard]] const Failed* last() const { return failed_ ? &failed_->why : nullptr; }

    // The keys trusted in the form, for `sent`'s host, port and route; dropped here when those changed, and with them
    // a failure whose Save anyway would have needed them.
    [[nodiscard]] std::optional<server_ops::HostKeys> keys(const Sent& sent);
    void trust(int form, const servers::NewServer& at, server_ops::HostKeys keys);
    // Whether this go of the form is the first there, which says that the keys are trusted already.
    [[nodiscard]] bool first_there(const Sent& sent);

    void close(int form); // closed on the page, or saved: every message of it from now on does nothing
    void reset();         // the page was loaded anew: its numbers begin again

private:
    struct Place {
        std::string host;
        int port = 0;
        std::string route;
        bool operator==(const Place&) const = default;
    };
    struct Kept {
        std::string details; // digest(): never the passwords themselves
        Failed why;
    };
    struct Trusted {
        Place at;
        server_ops::HostKeys keys;
    };
    [[nodiscard]] static Place place(const servers::NewServer& s);
    [[nodiscard]] static std::string digest(const Sent& sent);
    [[nodiscard]] bool meets(int form);
    void forget();

    int form_ = 0;
    int closed_ = 0; // the highest number closed
    bool running_ = false;
    std::optional<Kept> failed_;
    std::optional<Trusted> trusted_;
    std::optional<Place> tried_;
};

} // namespace grab::server_form
