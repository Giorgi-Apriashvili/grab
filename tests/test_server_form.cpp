// The window's Add and Edit form on the host's side (ADD-SERVER.md 5.1, 5.5, 5.7, chunk 6): what a Save checks and
// does before anything is written, what is kept of a form while it is open, which of its messages do nothing, and
// the refusal handed to the server a Save anyway made. Every file is made up, in a temp folder or the test runner's
// scratch APPDATA (test_main.cpp), every secret is an obviously fake one, and the servers are rclone serve sftp and
// fakes on 127.0.0.1.

#include "config.hpp"
#include "engine.hpp"
#include "fetch.hpp"
#include "gui_state.hpp"
#include "json.hpp"
#include "key_check.hpp"
#include "login_turn.hpp"
#include "proxy.hpp"
#include "server_form.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"
#include "test_tools.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "fake_agent.hpp"
#include "fake_proxy.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"

#include <winsock2.h> // IWYU pragma: keep (the socket API)

#include <windows.h> // IWYU pragma: keep

#include <atomic>
#endif

using namespace grab;
using key_check::Case;
using server_form::Failed;
using server_form::Open;
using server_form::Sent;
using server_form::Went;
using server_ops::Anyway;
using server_ops::HostKeys;
using server_ops::Save;
using servers::Auth;

namespace {

using Files = std::map<std::string, std::string>;

// A grab.conf of its own with what grab keeps beside it, and the runner's scratch known_hosts.
struct Home {
    std::filesystem::path dir;
    std::filesystem::path conf;
    explicit Home(const std::string& name) : dir(std::filesystem::temp_directory_path() / name), conf(dir / "grab.conf") {
        REQUIRE(util::path_to_utf8(grab_known_hosts_path()).find("grab-tests-home") != std::string::npos);
        begin();
    }
    // No server, no key, no password.
    void begin() const {
        clean();
        for (const auto& folder : {dir, state_dir(conf), grab_known_hosts_path().parent_path()}) std::filesystem::create_directories(folder);
        put(conf, "[grab]\n");
    }
    ~Home() {
        try {
            clean();
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Home(const Home&) = delete;
    Home& operator=(const Home&) = delete;
    void clean() const {
        std::error_code ec;
        for (const auto& path : {dir, state_dir(conf), grab_known_hosts_path()}) std::filesystem::remove_all(path, ec);
    }
    static void put(const std::filesystem::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }
    static std::string get(const std::filesystem::path& file) { return util::read_file(file).value_or("(none)"); }
    [[nodiscard]] server_ops::Env env() const {
        auto e = server_ops::load_env(conf);
        REQUIRE_MESSAGE(e.has_value(), e.error_or(""));
        return std::move(*e);
    }
    [[nodiscard]] Files files() const {
        Files out;
        for (const auto& root : {dir, state_dir(conf), grab_known_hosts_path().parent_path()}) {
            for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
                if (!e.is_regular_file() || e.path().filename().string().starts_with("grab.log")) continue;
                if (e.path().filename() == "settings.lock") continue; // the lock's own file, always empty
                out[util::path_to_utf8(e.path())] = get(e.path());
            }
        }
        return out;
    }
    [[nodiscard]] ssh::Target target(const std::string& name) const {
        const auto ctx = engine::load_context(conf, name, false);
        REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
        const auto t = engine::ssh_target(*ctx);
        REQUIRE_MESSAGE(t.has_value(), t.error_or(""));
        return *t;
    }
};

constexpr const char* known_ed25519 = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq";

// The page's message with the form as it opens for Add: password, nothing in Connection.
json::Value message(int form = 1) {
    auto v = json::parse(R"({"type": "serverSave", "editing": false, "again": false, "name": "box", "host": "box.example", "port": 22,
        "user": "tester", "auth": "password", "secret": "", "keyFile": "", "roots": [], "depth": 6, "connections": 0, "proxyKind": "none",
        "proxyHost": "", "proxyPort": 1080, "proxyUser": "", "proxySecret": "", "jump": "", "jumpOnly": false, "bind": "",
        "connectTimeout": null, "ioTimeout": null})");
    REQUIRE(v.has_value());
    v->set("form", json::Value::make_number(form));
    return std::move(*v);
}

Sent with(const std::function<void(json::Value&)>& set, int form = 1) {
    auto v = message(form);
    set(v);
    return server_form::read(v);
}
void text(json::Value& v, const char* key, const std::string& s) { v.set(key, json::Value::make_string(s)); }
void number(json::Value& v, const char* key, double n) { v.set(key, json::Value::make_number(n)); }
void flag(json::Value& v, const char* key, bool on) { v.set(key, json::Value::make_bool(on)); }

Sent typed(const std::string& secret, int form = 1, bool again = false) {
    return with([&](json::Value& v) { text(v, "secret", secret), flag(v, "again", again); }, form);
}

HostKeys keys_for(const std::string& host, int port, Case as = Case::fresh, const std::string& key = known_ed25519) {
    return HostKeys{.lines = {std::format("{} {}", port == 22 ? host : std::format("[{}]:{}", host, port), key)}, .fingerprints = {}, .as = as};
}

ssh::Problem refused_problem(ssh::Kind kind = ssh::Kind::password_refused) {
    return {.stage = ssh::Stage::login, .kind = kind, .what = "box.example didn't accept this user name and password", .hint = "Check both.", .field = "secret", .detail = "the server's words"};
}
Failed refused_go(Anyway anyway = Anyway::yes) { return {.why = refused_problem(), .anyway = anyway, .refused = {}}; }

std::string field_of(const std::optional<ssh::Problem>& p) { return p ? p->field : "(none)"; }

server_form::Waits quiet() {
    return {.watch = [] { return ssh::Watch{}; }, .seat = {}, .known = {}};
}

constexpr std::array odd_passwords{
    "Gr\u00fc\u00dfe-\u00e4\u00f6\u00fc-fake",                             // umlauts
    "\u10e2\u10d4\u10e1\u10e2\u10d8-fake",                                 // Georgian
    R"(it's "quoted" \ and `back` %PATH% $HOME ^& | <fake>)", // what a shell or a config file would take as its own
    "\U0001f511\U0001f468\u200d\U0001f4bb fake",                           // emoji, one of them joined
    " fake with a space at each end ",
    "\tfake\t",
};

} // namespace

TEST_CASE("server form: the page's message is read as it was typed, a password to the byte") {
    for (const std::string secret : odd_passwords) {
        CAPTURE(secret);
        // As the page posts it: through JSON text.
        auto v = message(7);
        text(v, "secret", secret);
        text(v, "host", "  box.example ");
        text(v, "user", "\ttester ");
        text(v, "name", " Box ");
        text(v, "proxyKind", "socks5");
        text(v, "proxyHost", " p.example ");
        text(v, "proxyUser", " pu ");
        text(v, "proxySecret", secret);
        const auto parsed = json::parse(json::stringify(v));
        REQUIRE(parsed.has_value());
        const auto sent = server_form::read(*parsed);
        CHECK(sent.form == 7);
        CHECK_FALSE(sent.wrong.has_value());
        CHECK(sent.secret.value() == secret);
        CHECK(sent.proxy_secret.value() == secret);
        CHECK(sent.server.name == "Box");
        CHECK(sent.server.host == "box.example");
        CHECK(sent.server.user == "tester");
        const auto route = sent.server.proxy.value_or(proxy::Proxy{});
        CHECK(route.host == "p.example");
        CHECK(route.user == "pu");
        // Apart from the details, which are copied around.
        CHECK(route.password.empty());
        const server_form::Typed whole(sent);
        CHECK(whole.server().proxy.value_or(proxy::Proxy{}).password == secret);
        CHECK(whole.secret() == secret);
    }
    // A proxy's password counts only with a user, and none typed is none.
    const auto sent = with([](json::Value& v) { text(v, "proxyKind", "http"), text(v, "proxyHost", "p"), text(v, "proxySecret", "fake"); });
    CHECK(sent.proxy_secret.empty());
    CHECK_FALSE(server_form::Typed(sent).secret().has_value());
    // Wiped where it was told to.
    auto gone = typed("fake-gone");
    gone.wipe();
    CHECK(gone.secret.empty());
}

TEST_CASE("server form: the checks before anything connects: the name first, then the first field that is wrong, under its name") {
    Home h("grab-test-form-check");
    h.put(h.conf, "[grab]\n\n[Main]\nhost = main.example\nport = 22\nuser = u\nauth = agent\nmax_depth = 6\n");
    const auto said = [&](const Sent& sent) { return server_form::check(h.env(), sent); };
    CHECK_FALSE(said(typed("fake")).has_value());
    // The name before all else that is wrong too.
    const auto all_wrong = [](json::Value& v, const char* name) {
        text(v, "name", name), text(v, "host", ""), text(v, "user", ""), number(v, "depth", 0), number(v, "port", 0), text(v, "proxyKind", "");
    };
    CHECK(field_of(said(with([&](json::Value& v) { all_wrong(v, ""); }))) == "name");
    CHECK(field_of(said(with([&](json::Value& v) { all_wrong(v, "a b]"); }))) == "name");
    CHECK(field_of(said(with([&](json::Value& v) { all_wrong(v, "main"); }))) == "name"); // taken, in any case
    CHECK(said(with([&](json::Value& v) { all_wrong(v, "bo\u200bx"); })).value_or(ssh::Problem{}).hint == ssh::retype_hint);
    CHECK(field_of(said(with([&](json::Value& v) { all_wrong(v, "box"); }))) == "connect");
    using Set = std::function<void(json::Value&)>;
    for (const auto& [field, set] : std::vector<std::pair<std::string, Set>>{
             {"secret", [](json::Value&) {}},
             {"host", [](json::Value& v) { text(v, "host", ""); }},
             {"user", [](json::Value& v) { text(v, "user", ""); }},
             {"port", [](json::Value& v) { number(v, "port", 70000); }},
             {"keyFile", [](json::Value& v) { text(v, "auth", "key"), text(v, "keyFile", "C:/no/such/file"); }},
             {"jump", [](json::Value& v) { text(v, "proxyKind", "jump"); }},
             {"depth", [](json::Value& v) { number(v, "depth", 65); }},
             {"connections", [](json::Value& v) { number(v, "connections", 65); }},
             {"connectTimeout", [](json::Value& v) { number(v, "connectTimeout", -1); }},
             {"ioTimeout", [](json::Value& v) { number(v, "ioTimeout", 0); }},
             {"proxy", [](json::Value& v) { text(v, "proxyKind", "socks5"); }},
         }) {
        CAPTURE(field);
        CHECK(field_of(said(with(set))) == field);
    }
    // A jump host that isn't a saved server, or whose key isn't trusted yet.
    for (const char* jump : {"Gone", "Main"}) {
        CAPTURE(jump);
        CHECK(field_of(said(with([&](json::Value& v) { text(v, "secret", "fake"), text(v, "proxyKind", "jump"), text(v, "jump", jump); }))) == "jump");
    }
    // An Edit: its own name is no other server's; a new address wants the password typed again.
    const auto edit = [&](const Set& set) {
        return with([&](json::Value& v) {
            flag(v, "editing", true), text(v, "name", "Main"), text(v, "host", "main.example"), text(v, "user", "u"), text(v, "auth", "agent");
            set(v);
        });
    };
    CHECK_FALSE(said(edit([](json::Value&) {})).has_value());
    CHECK(field_of(said(edit([](json::Value& v) { text(v, "auth", "password"); }))) == "secret");
    CHECK(said(edit([](json::Value& v) { text(v, "name", "Gone"); })).value_or(ssh::Problem{}).what == "no server called Gone");
}

TEST_CASE("server form: a new server logs in before it is saved; an Edit only when what its login goes by changed") {
    Home h("grab-test-form-needs");
    h.put(h.conf, "[grab]\n\n[Main]\nhost = main.example\nport = 22\nuser = u\nauth = agent\nmax_depth = 6\n");
    const auto edit = [](const std::function<void(json::Value&)>& set) {
        return with([&](json::Value& v) {
            flag(v, "editing", true), text(v, "name", "Main"), text(v, "host", "main.example"), text(v, "user", "u"), text(v, "auth", "agent");
            set(v);
        });
    };
    CHECK(server_form::needs_login(h.env(), typed("fake")));
    CHECK_FALSE(server_form::needs_login(h.env(), edit([](json::Value&) {})));
    CHECK_FALSE(server_form::needs_login(h.env(), edit([](json::Value& v) { number(v, "depth", 9), number(v, "connections", 3); })));
    CHECK(server_form::needs_login(h.env(), edit([](json::Value& v) { number(v, "port", 23); })));
    CHECK(server_form::needs_login(h.env(), edit([](json::Value& v) { text(v, "auth", "password"), text(v, "secret", "fake"); })));
    CHECK(server_form::needs_login(h.env(), edit([](json::Value& v) {
        text(v, "proxyKind", "socks5"), text(v, "proxyHost", "p"), text(v, "proxyUser", "pu"), text(v, "proxySecret", "fake");
    })));
}

TEST_CASE("server form: serverLoginFailed says the field, the words and what may follow, and never a password") {
    auto failed = refused_go();
    auto v = server_form::failed_message(4, failed);
    CHECK(v.string_of("type") == "serverLoginFailed");
    CHECK(v.find("form")->number == 4);
    CHECK(v.string_of("field") == "secret");
    CHECK(v.string_of("what") == failed.why.what);
    CHECK(v.string_of("hint") == "Check both.");
    CHECK(v.string_of("detail") == "the server's words");
    CHECK(v.find("saveAnyway")->boolean);
    CHECK(v.find("refused")->boolean);
    CHECK(v.string_of("warning") ==
          "Many servers block an address for a while after a few failed logins. Check the user name and password before trying again.");
    // What a server counts: the warning, and a click for the next one. A refused key says so of the key.
    for (const auto kind : {ssh::Kind::password_refused, ssh::Kind::password_expired, ssh::Kind::more_than_password, ssh::Kind::key_refused,
                            ssh::Kind::agent_keys_refused, ssh::Kind::too_many_tries}) {
        CAPTURE(static_cast<int>(kind));
        const auto why = refused_problem(kind);
        CHECK(server_form::asks_click(why));
        // What to check is said where it may have been wrong; the others' hints say what to do.
        const std::string blocks = "Many servers block an address for a while after a few failed logins.";
        const bool key = kind == ssh::Kind::key_refused || kind == ssh::Kind::agent_keys_refused;
        const bool password = kind == ssh::Kind::password_refused;
        CHECK(server_form::block_warning(why) == blocks + (key        ? " Check the user name and the key before trying again."
                                                           : password ? " Check the user name and password before trying again."
                                                                      : ""));
        CHECK(server_form::failed_message(4, {.why = why, .refused = {}}).find("userToo")->boolean == password);
    }
    // A server that takes no passwords counted nothing, yet would say the same again.
    CHECK(server_form::asks_click(refused_problem(ssh::Kind::no_password_method)));
    CHECK(server_form::block_warning(refused_problem(ssh::Kind::no_password_method)).empty());
    // One that is down, a failure on this PC, and a key that isn't the trusted one: the next Save goes on.
    auto down = refused_problem(ssh::Kind::no_answer);
    down.stage = ssh::Stage::reach;
    auto here = refused_problem(ssh::Kind::agent_unreachable);
    here.stage = ssh::Stage::this_pc;
    for (const auto& why : {down, here, refused_problem(ssh::Kind::host_key_changed)}) {
        CHECK_FALSE(server_form::asks_click(why));
        CHECK(server_form::block_warning(why).empty());
    }
    failed.anyway = Anyway::no;
    CHECK_FALSE(server_form::failed_message(4, failed).find("saveAnyway")->boolean);
    failed.anyway = Anyway::without_key;
    CHECK(server_form::failed_message(4, failed).find("saveAnyway")->boolean);
}

TEST_CASE("open form: after a refused login the same details log in again only by a click on Try again; any login field changed goes") {
    Open open;
    CHECK(open.start(typed("fake-wrong")) == Open::Start::yes);
    CHECK(open.running(1));
    CHECK(open.start(typed("fake-wrong")) == Open::Start::no); // a double click: one login
    open.failed(typed("fake-wrong"), refused_go());
    open.ended(1);
    // Enter: the same error, no login; however often.
    for (int i = 0; i < 3; ++i) CHECK(open.start(typed("fake-wrong")) == Open::Start::same);
    REQUIRE(open.last() != nullptr);
    CHECK(open.last()->why == refused_problem());
    // What a login doesn't go by is no reason to ask the server again.
    CHECK(open.start(with([](json::Value& v) { text(v, "secret", "fake-wrong"), text(v, "name", "other"), number(v, "depth", 9); })) == Open::Start::same);
    // Each login field is.
    using Set = std::function<void(json::Value&)>;
    for (const auto& [what, set] : std::vector<std::pair<std::string, Set>>{
             {"secret", [](json::Value& v) { text(v, "secret", "fake-wrong "); }},
             {"host", [](json::Value& v) { text(v, "host", "box2.example"); }},
             {"port", [](json::Value& v) { number(v, "port", 23); }},
             {"user", [](json::Value& v) { text(v, "user", "other"); }},
             {"way to log in", [](json::Value& v) { text(v, "auth", "agent"); }},
             {"key file", [](json::Value& v) { text(v, "auth", "key"), text(v, "keyFile", "C:/k"); }},
             {"proxy", [](json::Value& v) { text(v, "proxyKind", "socks5"), text(v, "proxyHost", "p"); }},
             {"jump host", [](json::Value& v) { text(v, "proxyKind", "jump"), text(v, "jump", "Main"); }},
             {"bind", [](json::Value& v) { text(v, "bind", "127.0.0.1"); }},
             {"Try again", [](json::Value& v) { flag(v, "again", true); }},
         }) {
        CAPTURE(what);
        const auto sent = with([&](json::Value& v) { text(v, "secret", "fake-wrong"), set(v); });
        CHECK(open.start(sent) == Open::Start::yes);
        open.ended(1); // cancelled: the refusal stays what it was
        CHECK(open.start(typed("fake-wrong")) == Open::Start::same);
    }
    // The proxy's password alone.
    const auto by_proxy = [](const char* secret) {
        return with([&](json::Value& v) {
            text(v, "secret", "fake"), text(v, "proxyKind", "http"), text(v, "proxyHost", "p"), text(v, "proxyUser", "u"), text(v, "proxySecret", secret);
        });
    };
    CHECK(open.start(by_proxy("fake-1")) == Open::Start::yes);
    open.failed(by_proxy("fake-1"), refused_go());
    open.ended(1);
    CHECK(open.start(by_proxy("fake-1")) == Open::Start::same);
    CHECK(open.start(by_proxy("fake-2")) == Open::Start::yes);
    open.ended(1);
    // A server that was down is asked again by any Save.
    auto down = refused_go(Anyway::without_key);
    down.why.kind = ssh::Kind::no_answer;
    down.why.stage = ssh::Stage::reach;
    open.failed(typed("fake"), down);
    CHECK(open.start(typed("fake")) == Open::Start::yes);
}

TEST_CASE("open form: Save anyway goes on only from the try that failed, with its very details, in its own open form, once") {
    Open open;
    CHECK_FALSE(open.start_anyway(typed("fake")).has_value()); // nothing was tried
    REQUIRE(open.start(typed("fake-wrong")) == Open::Start::yes);
    open.failed(typed("fake-wrong"), refused_go());
    CHECK_FALSE(open.start_anyway(typed("fake-wrong")).has_value()); // it still runs
    open.ended(1);
    CHECK_FALSE(open.start_anyway(typed("fake-other")).has_value());
    CHECK_FALSE(open.start_anyway(with([](json::Value& v) { text(v, "secret", "fake-wrong"), text(v, "host", "box2.example"); })).has_value());
    // An Edit's failure isn't an Add's, nor one server's another's.
    const auto edit = [](const char* name) {
        return with([&](json::Value& v) { text(v, "secret", "fake-wrong"), flag(v, "editing", true), text(v, "name", name); });
    };
    CHECK_FALSE(open.start_anyway(edit("box")).has_value());
    // What isn't a login's may have changed since: it is saved as it is now.
    const auto past = open.start_anyway(with([](json::Value& v) { text(v, "secret", "fake-wrong"), number(v, "depth", 9), text(v, "name", "Box2"); }));
    REQUIRE(past.has_value());
    CHECK(past.value_or(Failed{}).why == refused_problem());
    CHECK(open.running(1));
    CHECK_FALSE(open.start_anyway(typed("fake-wrong")).has_value()); // sent twice
    // A save that couldn't be written leaves it to be tried once more; one that was closes the form.
    open.ended(1);
    CHECK(open.start_anyway(typed("fake-wrong")).has_value());
    open.close(1);
    open.ended(1);
    CHECK_FALSE(open.start_anyway(typed("fake-wrong")).has_value());

    open.reset();
    REQUIRE(open.start(edit("box")) == Open::Start::yes);
    open.failed(edit("box"), refused_go());
    open.ended(1);
    CHECK_FALSE(open.start_anyway(edit("other")).has_value());
    CHECK(open.start_anyway(edit("box")).has_value());
    open.ended(1);
    // Its login worked since (Try again), then the save failed: neither the refusal nor its Save anyway is left.
    open.failed(edit("box"), refused_go());
    REQUIRE(open.start(with([](json::Value& v) {
                text(v, "secret", "fake-wrong"), flag(v, "editing", true), text(v, "name", "box"), flag(v, "again", true);
            })) == Open::Start::yes);
    open.worked(2); // another form's
    CHECK(open.last() != nullptr);
    open.worked(1);
    open.ended(1);
    CHECK_FALSE(open.start_anyway(edit("box")).has_value());
    CHECK(open.start(edit("box")) == Open::Start::yes);
    open.ended(1);
    // A failure that allows none, as the page showed none.
    open.failed(edit("box"), refused_go(Anyway::no));
    CHECK_FALSE(open.start_anyway(edit("box")).has_value());
}

TEST_CASE("open form: a closed form's messages do nothing, whatever comes late; the next form knows nothing of it") {
    Open open;
    REQUIRE(open.start(typed("fake-wrong", 3)) == Open::Start::yes);
    open.close(3); // Back while it logs in
    CHECK_FALSE(open.is(3));
    open.failed(typed("fake-wrong", 3), refused_go()); // its answer, late
    open.trust(3, typed("", 3).server, keys_for("box.example", 22));
    open.ended(3);
    CHECK(open.last() == nullptr);
    CHECK(open.start(typed("fake-wrong", 3)) == Open::Start::no);
    CHECK(open.start(typed("fake-wrong", 2)) == Open::Start::no);
    CHECK_FALSE(open.start_anyway(typed("fake-wrong", 3)).has_value());
    CHECK_FALSE(open.keys(typed("fake-wrong", 3)).has_value());

    REQUIRE(open.start(typed("fake-wrong", 4)) == Open::Start::yes);
    open.trust(4, typed("", 4).server, keys_for("box.example", 22));
    open.failed(typed("fake-wrong", 4), refused_go());
    open.ended(4);
    CHECK(open.keys(typed("", 4)).has_value());
    open.close(3); // a message of an older one, late
    CHECK(open.is(4));
    // Another form's first message drops what this one had, though its close never came.
    CHECK(open.start(typed("fake-wrong", 5)) == Open::Start::yes);
    CHECK(open.last() == nullptr);
    CHECK_FALSE(open.keys(typed("", 5)).has_value());
    open.ended(4); // the task of the one before ends: not this one's
    CHECK(open.running(5));
    CHECK(open.start(typed("fake-wrong", 4)) == Open::Start::no);
    // One closed before it sent anything.
    open.close(9);
    CHECK(open.start(typed("fake", 9)) == Open::Start::no);
    CHECK(open.start(typed("fake", 10)) == Open::Start::yes);
    // A page loaded anew numbers its forms from 1.
    open.reset();
    CHECK(open.start(typed("fake", 1)) == Open::Start::yes);
    // A message with no number is no form's.
    CHECK(open.start(typed("fake", 0)) == Open::Start::no);
}

TEST_CASE("open form: the keys trusted in it are kept through a cancelled login and dropped by another host, port or route, or a close") {
    using Set = std::function<void(json::Value&)>;
    const Set nothing = [](json::Value&) {};
    const auto trusted = [&](Open& open) {
        REQUIRE(open.start(typed("fake")) == Open::Start::yes);
        open.trust(1, typed("fake").server, keys_for("box.example", 22));
        open.ended(1);
    };
    for (const auto& [what, set] : std::vector<std::pair<std::string, Set>>{
             {"host", [](json::Value& v) { text(v, "host", "box2.example"); }},
             {"port", [](json::Value& v) { number(v, "port", 23); }},
             {"proxy", [](json::Value& v) { text(v, "proxyKind", "socks5"), text(v, "proxyHost", "p"); }},
             {"jump host", [](json::Value& v) { text(v, "proxyKind", "jump"), text(v, "jump", "Main"); }},
         }) {
        CAPTURE(what);
        Open open;
        trusted(open);
        CHECK_FALSE(open.keys(with(set)).has_value());
        CHECK_FALSE(open.keys(with(nothing)).has_value()); // gone, not set aside: asked again when typed back
    }
    // A failure whose Save anyway needs the key goes with it, also when its details are typed back.
    for (const auto anyway : {Anyway::yes, Anyway::without_key}) {
        Open failed;
        trusted(failed);
        failed.failed(typed("fake"), refused_go(anyway));
        (void)failed.keys(with([](json::Value& v) { text(v, "host", "box2.example"); }));
        CHECK(failed.start_anyway(typed("fake")).has_value() == (anyway == Anyway::without_key));
    }
    // Another user, password or name is the same server.
    Open open;
    trusted(open);
    for (const auto& set : std::vector<Set>{nothing, [](json::Value& v) { text(v, "user", "other"), text(v, "secret", "fake-2"), text(v, "name", "n"), text(v, "auth", "agent"); }}) {
        CHECK(open.keys(with(set)).value_or(HostKeys{}).lines == keys_for("box.example", 22).lines);
    }
    // The cancelled login of the form, and the next try there.
    CHECK(open.start(typed("fake")) == Open::Start::yes);
    open.ended(1);
    CHECK(open.keys(typed("fake")).has_value());
    open.close(1);
    CHECK_FALSE(open.keys(typed("fake")).has_value());

    // That the key is trusted already is said for the first try at an address, not for each.
    Open said;
    REQUIRE(said.start(typed("fake")) == Open::Start::yes);
    CHECK(said.first_there(typed("fake")));
    CHECK_FALSE(said.first_there(typed("fake-2")));
    CHECK(said.first_there(with([](json::Value& v) { number(v, "port", 23); })));
}

#ifdef _WIN32
namespace {

// The form for `serve`, as typed with `secret`.
Sent to(int port, const std::string& secret, const std::function<void(json::Value&)>& set = {}) {
    return with([&](json::Value& v) {
        text(v, "host", "127.0.0.1"), number(v, "port", port), text(v, "secret", secret);
        if (set) set(v);
    });
}

// The host key of `serve` for `port`: its own, or a relay's in front of it.
std::string pinned(const test::SftpServe& serve, int port) {
    const auto line = std::string(util::trim(Home::get(serve.dir() / "known_hosts")));
    return std::format("[127.0.0.1]:{}{}", port, line.substr(line.find(' ')));
}

// NOLINTBEGIN(misc-include-cleaner): MAKEWORD and s_addr, which <winsock2.h> brings.
// A relay in front of a server on this PC that counts the connections open at once. Each new one waits for those
// before it to end, a while at most: closed a moment before, their ends are on their way.
class CountingRelay {
public:
    explicit CountingRelay(int to) : to_(to) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        listening_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(at);
        REQUIRE(::bind(listening_, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0);
        REQUIRE(::getsockname(listening_, reinterpret_cast<sockaddr*>(&at), &length) == 0);
        REQUIRE(::listen(listening_, 16) == 0);
        port = ntohs(at.sin_port);
        accepting_ = std::jthread([this] { accept_all(); });
    }
    ~CountingRelay() {
        done_ = true;
        closesocket(listening_);
        accepting_.join();
        relays_.clear();
    }
    CountingRelay(const CountingRelay&) = delete;
    CountingRelay& operator=(const CountingRelay&) = delete;

    int port = 0;
    [[nodiscard]] int accepted() const { return accepted_; }
    [[nodiscard]] int most() const { return most_; }

private:
    void accept_all() {
        for (;;) {
            const SOCKET c = ::accept(listening_, nullptr, nullptr);
            if (c == ~SOCKET{0}) return;
            ++accepted_;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (open_ > 0 && !done_ && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            const int now = ++open_;
            if (now > most_) most_ = now;
            relays_.emplace_back([this, c] { relay(c); });
        }
    }
    void relay(SOCKET c) {
        const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        at.sin_port = htons(static_cast<u_short>(to_));
        bool on = ::connect(s, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0;
        std::array<char, 16384> buffer{};
        while (on && !done_) {
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(c, &ready);
            FD_SET(s, &ready);
            timeval wait{.tv_sec = 0, .tv_usec = 100'000};
            if (::select(0, &ready, nullptr, nullptr, &wait) <= 0) continue;
            for (const auto& [from, into] : {std::pair(c, s), std::pair(s, c)}) {
                if (!FD_ISSET(from, &ready)) continue;
                const int got = ::recv(from, buffer.data(), static_cast<int>(buffer.size()), 0);
                if (got <= 0) on = false;
                for (int sent = 0; on && sent < got;) {
                    const int n = ::send(into, buffer.data() + sent, got - sent, 0);
                    if (n <= 0) on = false;
                    sent += n;
                }
            }
        }
        closesocket(s);
        closesocket(c);
        --open_;
    }

    int to_;
    SOCKET listening_ = ~SOCKET{0};
    std::atomic<bool> done_{false};
    std::atomic<int> accepted_{0};
    std::atomic<int> open_{0};
    std::atomic<int> most_{0};
    std::vector<std::jthread> relays_; // the accepting thread's, then the destructor's
    std::jthread accepting_;
};
// NOLINTEND(misc-include-cleaner)

} // namespace

TEST_CASE("a form's go: a wrong password, then the right one: one question, one reading of the keys, two logins, nothing written (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-form-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-form-go");
    const int port = serve.target().port;
    const CountingRelay relay(port);
    const auto before = h.files();
    Open open;
    const auto save = [&](const Sent& sent) {
        REQUIRE(open.start(sent) == Open::Start::yes);
        auto went = server_form::go(h.env(), sent, open.keys(sent), quiet());
        if (went.how == Went::How::failed) open.failed(sent, went.failed);
        open.ended(1);
        return went;
    };
    // The keys first, and the question: no login.
    auto went = save(to(relay.port, "fake-wrong-pw"));
    REQUIRE(went.how == Went::How::ask);
    CHECK(went.read.check.is == Case::fresh);
    CHECK(serve.password_attempts() == 0);
    CHECK(relay.accepted() >= 1);
    // Trusted: the login, with no other reading of them.
    open.trust(1, to(relay.port, "").server, went.read.keys);
    int scans = relay.accepted();
    went = save(to(relay.port, "fake-wrong-pw"));
    REQUIRE(went.how == Went::How::failed);
    CHECK(went.failed.why.field == "secret");
    CHECK(went.failed.why.kind == ssh::Kind::password_refused);
    CHECK(went.failed.anyway == Anyway::yes);
    CHECK(went.failed.refused.has_value());
    CHECK(serve.password_attempts() == 1);
    CHECK(relay.accepted() == scans + 1);
    CHECK(h.files() == before);
    // Another password is another try, the key trusted still.
    went = save(to(relay.port, "fake-right-pw"));
    REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
    CHECK(serve.password_attempts() == 2);
    CHECK(relay.accepted() == scans + 2);
    CHECK(h.files() == before);
    CHECK(went.keys.value_or(HostKeys{}).lines.size() == 1);
    CHECK(went.tested.ok());
}

TEST_CASE("a form's go: a key trusted at the address is said, not asked, and one that changed is asked about before the password goes (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-form-known-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-form-known");
    const int port = serve.target().port;
    h.put(h.conf, std::format("[grab]\n\n[Main]\nhost = 127.0.0.1\nport = {}\nuser = tester\nauth = agent\nmax_depth = 6\n", port));
    h.put(grab_known_hosts_path(), pinned(serve, port) + "\n");
    std::vector<std::string> said;
    auto waits = quiet();
    waits.known = [&](const server_form::KnownKeys& met) { said.push_back(met.said); };
    auto went = server_form::go(h.env(), to(port, "fake-right-pw"), std::nullopt, waits);
    REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
    CHECK(said == std::vector<std::string>{"Host key: the one already trusted for Main."});
    CHECK(serve.password_attempts() == 1);
    // A login that failed after the key was the trusted one says so too; a server that isn't there says nothing.
    went = server_form::go(h.env(), to(port, "fake-wrong-pw"), std::nullopt, waits);
    CHECK(went.how == Went::How::failed);
    CHECK(said.size() == 2);
    int gone = 0;
    {
        const test::FakeProxy closing(test::ProxyScript{});
        gone = closing.port;
    }
    h.put(grab_known_hosts_path(), pinned(serve, port) + "\n" + pinned(serve, gone) + "\n");
    went = server_form::go(h.env(), to(gone, "fake-right-pw"), std::nullopt, waits);
    CHECK(went.how == Went::How::failed);
    CHECK(said.size() == 2);
    // An Edit's own server isn't news.
    const auto own = to(port, "fake-right-pw", [](json::Value& v) { flag(v, "editing", true), text(v, "name", "Main"); });
    went = server_form::go(h.env(), own, std::nullopt, waits);
    REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
    CHECK(said.size() == 2);
    CHECK(serve.password_attempts() == 3);

    // The address's pinned key is another now: asked, with the one trusted beside it, and no login.
    h.put(grab_known_hosts_path(), keys_for("127.0.0.1", port).lines.front() + "\n");
    const auto before = h.files();
    went = server_form::go(h.env(), to(port, "fake-right-pw"), std::nullopt, waits);
    REQUIRE(went.how == Went::How::ask);
    CHECK(went.read.check.is == Case::changed);
    CHECK(went.read.servers == std::vector<std::string>{"Main"});
    CHECK(serve.password_attempts() == 3);
    // Trusted in the form: the login goes on with it, known_hosts as it was until the save.
    const auto trusted = went.read.keys;
    went = server_form::go(h.env(), to(port, "fake-right-pw"), trusted, waits);
    REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
    CHECK(serve.password_attempts() == 4);
    CHECK(h.files() == before);
    // The key changed between the question and the login: other keys than the trusted ones are asked about again.
    std::filesystem::remove(grab_known_hosts_path());
    went = server_form::go(h.env(), to(port, "fake-right-pw"), keys_for("127.0.0.1", port), waits);
    REQUIRE(went.how == Went::How::ask);
    CHECK(went.read.check.is == Case::changed);
    CHECK(serve.password_attempts() == 4);
    CHECK(said.size() == 2);
}

TEST_CASE("a form's go: passwords with umlauts, Georgian, quotes, emoji and spaces at the ends log in, and are saved as typed (rclone serve sftp)") {
    int n = 0;
    for (const std::string secret : odd_passwords) {
        CAPTURE(secret);
        const test::SftpServe serve(std::format("grab-test-form-odd-serve-{}", ++n), {.user = "tester", .password = secret, .authorized = {}});
        if (!serve.here()) {
            MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
            return;
        }
        Home h("grab-test-form-odd");
        const int port = serve.target().port;
        const auto keys = HostKeys{.lines = {pinned(serve, port)}, .fingerprints = {}, .as = Case::fresh};
        const auto sent = to(port, secret);
        REQUIRE_FALSE(server_form::check(h.env(), sent).has_value());
        const auto went = server_form::go(h.env(), sent, keys, quiet());
        REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
        const auto saved = server_form::save(h.env(), sent, went.keys, went.tested.found);
        REQUIRE_MESSAGE(saved.has_value(), saved.error_or(""));
        CHECK(h.target("box").password == secret);
        CHECK(server_ops::test_connection(h.env(), "box").value_or(server_ops::TestResult{}).ok());
        CHECK(serve.password_attempts() == 2);
    }
}

TEST_CASE("a form's go: a server that is down may be saved with no key; a cancelled one is neither a failure nor an answer") {
    Home h("grab-test-form-down");
    int closed_port = 0;
    {
        const test::FakeProxy gone(test::ProxyScript{});
        closed_port = gone.port;
    }
    const auto before = h.files();
    auto went = server_form::go(h.env(), to(closed_port, "fake"), std::nullopt, quiet());
    REQUIRE(went.how == Went::How::failed);
    CHECK(went.failed.anyway == Anyway::without_key);
    CHECK_FALSE(went.failed.refused.has_value());
    CHECK(went.failed.why.field == "port"); // nothing listens there
    CHECK_FALSE(server_form::asks_click(went.failed.why));
    CHECK(h.files() == before);
    // Saved with none, whatever key the form still had: nothing is trusted that this try didn't meet.
    const auto keys = keys_for("127.0.0.1", closed_port);
    REQUIRE(server_form::save_anyway(h.env(), to(closed_port, "fake"), keys, went.failed).has_value());
    CHECK(server_ops::must_read_keys(h.env(), "127.0.0.1", closed_port));
    h.begin();
    // Its key trusted in this form before it went away: saved with it.
    went = server_form::go(h.env(), to(closed_port, "fake"), keys, quiet());
    REQUIRE(went.how == Went::How::failed);
    CHECK(went.failed.anyway == Anyway::yes);
    CHECK(h.files() == before);
    REQUIRE(server_form::save_anyway(h.env(), to(closed_port, "fake"), keys, went.failed).has_value());
    CHECK_FALSE(server_ops::must_read_keys(h.env(), "127.0.0.1", closed_port));

    // Cancel at the reading of the keys, and at the login: a server that never says a word.
    h.begin();
    for (const bool trusted : {false, true}) {
        CAPTURE(trusted);
        test::OneShotServer silent({}, test::Shot::silent);
        std::stop_source stop;
        std::jthread cancel([&] {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (!silent.accepted() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            stop.request_stop();
        });
        auto waits = quiet();
        waits.watch = [&] { return ssh::Watch{.stop = stop.get_token(), .trying = {}}; };
        went = server_form::go(h.env(), to(silent.port, "fake"), trusted ? std::optional(keys_for("127.0.0.1", silent.port)) : std::nullopt, waits);
        CHECK(went.how == Went::How::cancelled);
        CHECK(h.files() == before);
    }
}

TEST_CASE("a form's go: an ssh-agent that can't log in is said before the server is asked for its keys, and Cancel ends the wait for one") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks first; skipped");
        return;
    }
    Home h("grab-test-form-agent");
    const auto before = h.files();
    const auto by_agent = [](int port) { return to(port, "", [](json::Value& v) { text(v, "auth", "agent"); }); };
    {
        const test::AgentSock none(R"(\\.\pipe\grab-test-form-no-agent)");
        const CountingRelay relay(1);
        const auto went = server_form::go(h.env(), by_agent(relay.port), std::nullopt, quiet());
        REQUIRE(went.how == Went::How::failed);
        CHECK(went.failed.why.kind == ssh::Kind::agent_unreachable);
        CHECK(went.failed.why.field == "auth");
        CHECK(went.failed.anyway == Anyway::no);
        CHECK_FALSE(server_form::asks_click(went.failed.why));
        CHECK(relay.accepted() == 0);
        // A password isn't the agent's business: that login goes on to the server.
        CHECK_FALSE(server_ops::agent_stuck(h.env(), Save::add, server_form::Typed(to(relay.port, "fake")).server(), "fake", {}).has_value());
    }
    {
        const test::FakeAgent empty(nullptr);
        const test::AgentSock sock(empty.pipe());
        const CountingRelay relay(1);
        const auto went = server_form::go(h.env(), by_agent(relay.port), std::nullopt, quiet());
        REQUIRE(went.how == Went::How::failed);
        CHECK(went.failed.why.kind == ssh::Kind::agent_empty);
        CHECK(relay.accepted() == 0);
    }
    {
        const test::Ed25519Key key;
        const test::FakeAgent silent({{.key = &key}}, test::FakeAgent::How::never_answers);
        const test::AgentSock sock(silent.pipe());
        const CountingRelay relay(1);
        std::stop_source stop;
        stop.request_stop();
        auto waits = quiet();
        waits.watch = [&] { return ssh::Watch{.stop = stop.get_token(), .trying = {}}; };
        CHECK(server_form::go(h.env(), by_agent(relay.port), std::nullopt, waits).how == Went::How::cancelled);
    }
    CHECK(h.files() == before);
}

TEST_CASE("an Edit's login waits for a seat of the server's own connections, and an idle one makes room: never one over the limit (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-form-seat-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-form-seat");
    const CountingRelay relay(serve.target().port);
    REQUIRE(server_ops::add_server(h.env(), server_form::Typed(to(relay.port, "")).server(), "fake-right-pw",
                                   HostKeys{.lines = {pinned(serve, relay.port)}, .fingerprints = {}, .as = Case::fresh})
                .has_value());
    fetch::Connections connections;
    connections.configure("box", 1);
    ssh::Pools pools;
    const auto pool = pools.get("box", h.target("box"), 1);
    { const auto lease = pool->acquire(); } // one login, idle in the pool now
    REQUIRE(pool->idle() == 1);
    REQUIRE(relay.accepted() == 1);

    const auto edit = to(relay.port, "fake-right-pw", [](json::Value& v) { flag(v, "editing", true), text(v, "auth", "password"); });
    auto waits = quiet();
    waits.seat = [&](const std::stop_token& stop) -> std::expected<std::shared_ptr<void>, std::string> {
        return server_form::login_seat(connections, pools, "box", stop);
    };
    auto went = server_form::go(h.env(), edit, std::nullopt, waits);
    REQUIRE_MESSAGE(went.how == Went::How::logged_in, went.failed.why.what);
    CHECK(relay.accepted() == 2);
    CHECK(relay.most() == 1);
    CHECK(pool->open() == 0);

    // A download holds the only connection: the login waits until it is given back, and nothing connects meanwhile.
    const int download = connections.new_id();
    connections.join("box", download);
    REQUIRE(connections.acquire("box", download, {}));
    {
        auto lease = pool->acquire();
        CHECK(relay.accepted() == 3);
        std::atomic<bool> ended{false};
        std::jthread login([&] {
            went = server_form::go(h.env(), edit, std::nullopt, waits);
            ended = true;
        });
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!connections.others_present("box", download) && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(connections.others_present("box", download)); // in line for the seat
        CHECK_FALSE(ended);
        CHECK(relay.accepted() == 3);
        // Given back as a download does: its login to the pool first, then the seat.
        lease.reset();
        connections.release("box", download);
        connections.leave("box", download);
    }
    CHECK(went.how == Went::How::logged_in);
    CHECK(relay.accepted() == 4);
    CHECK(relay.most() == 1);

    // Cancelled while it waits.
    std::stop_source stop;
    stop.request_stop();
    const int other = connections.new_id();
    connections.join("box", other);
    REQUIRE(connections.acquire("box", other, {}));
    CHECK(server_form::login_seat(connections, pools, "box", stop.get_token()) == nullptr);
    connections.release("box", other);
    connections.leave("box", other);
}

TEST_CASE("Save anyway hands the refusal over: the saved server's folders, downloads and previews say it with no login, until someone acts (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-form-anyway-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-form-anyway");
    const int port = serve.target().port;
    const auto keys = HostKeys{.lines = {pinned(serve, port)}, .fingerprints = {}, .as = Case::fresh};
    const auto sent = to(port, "fake-wrong-pw");
    const auto went = server_form::go(h.env(), sent, keys, quiet());
    REQUIRE(went.how == Went::How::failed);
    REQUIRE(went.failed.refused.has_value());
    REQUIRE(serve.password_attempts() == 1);

    // Saved under a name typed since: said of that name, on its card and by every login that is told.
    const auto renamed = to(port, "fake-wrong-pw", [](json::Value& v) { text(v, "name", "Renamed"); });
    REQUIRE(server_form::save_anyway(h.env(), renamed, keys, went.failed).has_value());
    {
        ssh::Pools other;
        other.remember("Renamed", h.target("Renamed"), 4, *went.failed.refused);
        const auto told = other.refused("Renamed").value_or(ssh::Refused{}).problem;
        CHECK(told.what.starts_with("Renamed "));
        CHECK_FALSE((told.what + told.hint).contains("box"));
        const auto card = server_form::said_after_save(went.failed, server_form::Typed(renamed).server());
        CHECK(card.what == told.what);
        CHECK(card.hint == told.hint);
        CHECK(server_form::said_after_save(refused_go(), server_form::Typed(renamed).server()) == refused_problem()); // no refusal: as the form said it
    }
    ssh::Pools pools;
    REQUIRE(server_form::save_anyway(h.env(), sent, keys, went.failed).has_value());
    pools.forget_login_failure("box"); // as each save has it; then what was just refused
    pools.remember("box", h.target("box"), 4, *went.failed.refused);

    // Browse opening the first server by itself, the queue and previews ask first; each way in answers the same.
    const auto known = pools.refused("box");
    REQUIRE(known.has_value());
    const auto told_as = known.value_or(ssh::Refused{});
    CHECK(told_as.problem.kind == ssh::Kind::password_refused);
    CHECK(told_as.what.contains("box"));
    const auto pool = pools.get("box", h.target("box"), 4);
    const std::array<std::function<void()>, 3> ways{[&] { (void)pool->acquire(); }, [&] { (void)pool->acquire_remembered(); }, [&] { (void)pool->acquire_new(); }};
    for (const auto& way : ways) {
        bool told = false;
        try {
            way();
        } catch (const ssh::Error& e) {
            told = e.remembered;
            CHECK(e.problem.kind == ssh::Kind::password_refused);
        }
        CHECK(told);
    }
    CHECK(serve.password_attempts() == 1);
    // Another limit, as its learned one changes: the same pool, so the same answer.
    CHECK_THROWS_AS((void)pools.get("box", h.target("box"), 2)->acquire(), ssh::Error);
    // As a jump host of another server, whose logins go through no pool of its own: told too.
    CHECK_THROWS_AS(ssh::check_refused(h.target("box"), {}), ssh::Error);
    CHECK(serve.password_attempts() == 1);

    // Retry, refresh or a Test: one login each, and its refusal holds the rest again.
    pools.try_again("box");
    CHECK_THROWS_AS((void)pool->acquire(), ssh::Error);
    CHECK_THROWS_AS((void)pool->acquire(), ssh::Error);
    CHECK(serve.password_attempts() == 2);
    CHECK_FALSE(server_ops::test_connection(h.env(), "box").value_or(server_ops::TestResult{}).ok());
    CHECK(serve.password_attempts() == 3);
    // An Edit with the right password, its login test first: everything works again.
    const auto fixed = to(port, "fake-right-pw", [](json::Value& v) { flag(v, "editing", true); });
    REQUIRE(server_form::needs_login(h.env(), fixed));
    auto worked = server_form::go(h.env(), fixed, std::nullopt, quiet());
    REQUIRE_MESSAGE(worked.how == Went::How::logged_in, worked.failed.why.what);
    REQUIRE(server_form::save(h.env(), fixed, worked.keys, worked.tested.found).has_value());
    pools.forget_login_failure("box");
    CHECK_FALSE(pools.refused("box").has_value());
    CHECK(pools.get("box", h.target("box"), 4)->acquire().has_value());
}
#endif
