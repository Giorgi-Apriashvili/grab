// A login before the save (ADD-SERVER.md 5.1 and 5.5): what a login test connects to is what the save leaves, it
// writes nothing, and a save writes all of it or nothing. Every file is made up, in a temp folder or the test
// runner's scratch APPDATA (test_main.cpp), every secret is an obviously fake one, and the servers are rclone serve
// sftp and fakes on 127.0.0.1.

#include "config.hpp"
#include "engine.hpp"
#include "gui_state.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "log.hpp"
#include "passwords.hpp"
#include "pins.hpp"
#include "proxy.hpp"
#include "saveto.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_hash.hpp"
#include "ssh_pool.hpp"
#include "test_tools.hpp"
#include "throwaway_key.hpp"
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
#include "fake_jump.hpp"
#include "fake_proxy.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"

#include <windows.h> // IWYU pragma: keep
#endif

using namespace grab;
using key_check::Case;
using server_ops::Anyway;
using server_ops::Findings;
using server_ops::HostKeys;
using server_ops::Save;
using servers::Auth;
using servers::NewServer;

namespace {

// The path and bytes of every file grab may write for one grab.conf (grab.log aside).
using Files = std::map<std::string, std::string>;

// A grab.conf of its own with what grab keeps beside it (state_dir) and the runner's scratch known_hosts.
struct Home {
    std::filesystem::path dir;
    std::filesystem::path conf;
    explicit Home(const std::string& name) : dir(std::filesystem::temp_directory_path() / name), conf(dir / "grab.conf") {
        REQUIRE(util::path_to_utf8(grab_known_hosts_path()).find("grab-tests-home") != std::string::npos);
        clean();
        for (const auto& folder : {dir, state_dir(conf), grab_known_hosts_path().parent_path()}) std::filesystem::create_directories(folder);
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
    [[nodiscard]] std::filesystem::path store() const { return passwords::path_in(state_dir(conf)); }
    [[nodiscard]] std::filesystem::path limits() const { return state_dir(conf) / "limits.json"; }
    [[nodiscard]] passwords::Store secrets() const { return passwords::load(store()).value_or(passwords::Store{}); }
    [[nodiscard]] std::string key_file() const {
        const auto file = dir / "id";
        REQUIRE(util::write_file_atomic(file, test::throwaway_key()));
        return util::path_to_utf8(file);
    }
    [[nodiscard]] server_ops::Env env() const {
        auto e = server_ops::load_env(conf);
        REQUIRE_MESSAGE(e.has_value(), e.error_or(""));
        return std::move(*e);
    }
    // One of each file a try could touch, with bytes that only a write changes.
    void fill() const {
        REQUIRE(passwords::save(store(), {{"old", {{"password", {.binding = {.user = "o", .host = "old.example", .port = 22}, .value = "fake-old"}}}}}));
        put(grab_known_hosts_path(), "old.example ssh-ed25519 AAAAOLD\r\n# a note of the user's\n");
        put(limits(), R"({"limits": {},   "details": {}})");
        put(state_dir(conf) / "gui.json", "{ }");
        put(pins::path_for(conf), "the pins");
        put(saveto::path_for(conf), "the rules");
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
};

// A real ed25519 key nobody holds the private half of.
constexpr const char* known_ed25519 = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq";

constexpr const char* old_section = "[grab]\ndefault_remote = old\n\n[old]\nhost = old.example\nuser = o\nauth = password\n";

NewServer at(std::string host, int port, Auth auth = Auth::password) {
    NewServer s;
    s.name = "box";
    s.host = std::move(host);
    s.port = port;
    s.user = "tester";
    s.auth = auth;
    return s;
}

HostKeys keys_for(const std::string& host, int port, Case as = Case::fresh, const std::string& blob = "AAAANEW") {
    return HostKeys{.lines = {std::format("{} ssh-ed25519 {}", port == 22 ? host : std::format("[{}]:{}", host, port), blob)}, .fingerprints = {}, .as = as};
}

// The saved server's target, as the next run has it, or why it has none.
std::expected<ssh::Target, std::string> saved_target(const Home& h, const std::string& name) {
    const auto ctx = engine::load_context(h.conf, name, false);
    REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
    return engine::ssh_target(*ctx);
}

// grab.log on, in `h`'s folder, and as it was again after, whatever fails.
struct Logged {
    log::Settings before = log::settings();
    explicit Logged(const Home& h) { log::configure({.on = true, .file = h.dir / "grab.log", .keep = 1}, h.conf); }
    ~Logged() { log::configure(before, {}); }
    Logged(const Logged&) = delete;
    Logged& operator=(const Logged&) = delete;
};

// Whether `file` takes no write.
void read_only(const std::filesystem::path& file, bool on) {
    using std::filesystem::perm_options;
    using std::filesystem::perms;
    std::filesystem::permissions(file, perms::owner_write | perms::group_write | perms::others_write, on ? perm_options::remove : perm_options::add);
}

proxy::Proxy via(proxy::Kind kind, std::string host, int port, std::string user = {}, std::string password = {}) {
    return {.kind = kind, .host = std::move(host), .port = port, .user = std::move(user), .password = std::move(password)};
}
NewServer::ConnectKeys keys_of(std::optional<std::string> bind, std::optional<std::chrono::milliseconds> connect = {},
                               std::optional<std::chrono::milliseconds> io = {}) {
    return {.bind = std::move(bind), .connect_timeout = connect, .io_timeout = io};
}

// What a login test there might have learned.
Findings learned_at(const std::string& host, int port, const std::string& md5sum = "md5sum") {
    return {.login = {.user = "tester", .host = host, .port = port},
            .commands = {.shell_type = "unix", .md5sum_command = md5sum, .sha1sum_command = "sha1sum"},
            .find = ssh::FindCheck{.works = true, .answer = "a find", .checked = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())}};
}

ssh::Problem failed_with(ssh::Kind kind) { return ssh::Problem{.stage = ssh::Stage::reach, .kind = kind, .what = "what it said"}; }

constexpr std::array not_reached{ssh::Kind::no_such_name, ssh::Kind::lookup_failed, ssh::Kind::connection_refused,
                                 ssh::Kind::no_answer,    ssh::Kind::no_route,      ssh::Kind::closed_early,
                                 ssh::Kind::silent,       ssh::Kind::turned_away,   ssh::Kind::not_reached_onward};

} // namespace

TEST_CASE("the target a login test connects to is the one the save leaves: a new server by every way to log in and every route") {
    Home h("grab-test-try-target-add");
    const auto key = h.key_file();
    struct Way {
        std::string what;
        std::function<void(NewServer&)> set;
        std::optional<std::string> secret;
    };
    const std::vector<Way> ways{
        {.what = "password", .set = [](NewServer&) {}, .secret = "fake-typed"},
        {.what = "key", .set = [&](NewServer& s) { s.auth = Auth::key; s.key_file = key; }, .secret = std::nullopt},
        {.what = "key and passphrase", .set = [&](NewServer& s) { s.auth = Auth::key; s.key_file = key; }, .secret = "fake-phrase"},
        {.what = "agent", .set = [](NewServer& s) { s.auth = Auth::agent; }, .secret = std::nullopt},
        {.what = "agent key", .set = [](NewServer& s) { s.auth = Auth::agent; s.agent_key = "SHA256:" + std::string(43, 'A'); }, .secret = std::nullopt},
        {.what = "proxy", .set = [](NewServer& s) { s.proxy = via(proxy::Kind::socks5, "p.example", 1080, "pu", "fake-proxy"); }, .secret = "fake-typed"},
        {.what = "http proxy", .set = [](NewServer& s) { s.proxy = via(proxy::Kind::http, "p.example", 8080); }, .secret = "fake-typed"},
        {.what = "jump", .set = [](NewServer& s) { s.jump = "OLD"; }, .secret = "fake-typed"},
        {.what = "connection keys", .set = [](NewServer& s) { s.connect = keys_of("127.0.0.1", std::chrono::seconds(7), std::chrono::seconds(70)); }, .secret = "fake-typed"},
    };
    for (const auto& way : ways) {
        CAPTURE(way.what);
        h.put(h.conf, old_section);
        h.fill();
        auto s = at("new.example", 2222);
        way.set(s);
        const auto keys = keys_for(s.host, s.port);
        const auto before = h.files();
        const auto tested = server_ops::target_after(h.env(), Save::add, s, way.secret, keys);
        REQUIRE_MESSAGE(tested.has_value(), tested.error_or(""));
        CHECK(h.files() == before);
        const auto added = server_ops::add_server(h.env(), s, way.secret, keys);
        REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
        CHECK(tested == saved_target(h, "box"));
        // Not an empty one compared with an empty one.
        CHECK(tested->host == "new.example");
        if (way.what == "password") CHECK(tested->password == "fake-typed");
        if (way.what == "proxy") CHECK(tested->proxy.password == "fake-proxy");
        if (way.what == "jump") CHECK(tested->jump->target.password == "fake-old");
        if (way.what == "connection keys") CHECK(tested->bind == "127.0.0.1");
    }
}

TEST_CASE("the target a login test connects to is the one the save leaves: an Edit mixing typed and kept values") {
    Home h("grab-test-try-target-edit");
    const auto key = h.key_file();
    const passwords::Binding login{.user = "tester", .host = "box.example", .port = 2222};
    const passwords::Binding by_proxy{.user = "pu", .host = "p.example", .port = 1080};
    const std::string head = std::string(old_section) + "\n[box]\nhost = box.example\nport = 2222\nuser = tester\n";
    struct Start {
        std::string what;
        std::string lines;
        passwords::Store::mapped_type kept;
        NewServer form;
    };
    const auto form = [&](Auth auth) {
        auto s = at("box.example", 2222, auth);
        if (auth == Auth::key) s.key_file = key;
        return s;
    };
    const std::vector<Start> starts{
        {.what = "password", .lines = "auth = password\n", .kept = {{"password", {.binding = login, .value = "fake-kept"}}}, .form = form(Auth::password)},
        {.what = "key", .lines = "auth = key\nkey_file = " + key + "\n", .kept = {{"passphrase", {.binding = login, .value = "fake-phrase"}}}, .form = form(Auth::key)},
        {.what = "stored key", .lines = "auth = stored_key\n", .kept = {{"key_pem", {.binding = login, .value = "fake pem"}}}, .form = form(Auth::stored_key)},
        {.what = "agent key", .lines = "auth = agent\nagent_key = SHA256:" + std::string(43, 'A') + "\n", .kept = {}, .form = form(Auth::agent)},
        {.what = "proxy", .lines = "auth = password\nproxy = socks5://pu@p.example:1080\n",
         .kept = {{"password", {.binding = login, .value = "fake-kept"}}, {"proxy_password", {.binding = by_proxy, .value = "fake-proxy"}}},
         .form = form(Auth::password)},
        {.what = "jump", .lines = "auth = password\njump = old\n", .kept = {{"password", {.binding = login, .value = "fake-kept"}}}, .form = form(Auth::password)},
    };
    struct Change {
        std::string what;
        std::function<void(NewServer&)> set;
        std::optional<std::string> secret;
    };
    const std::vector<Change> changes{
        {.what = "nothing", .set = [](NewServer&) {}, .secret = std::nullopt},
        {.what = "another password typed", .set = [](NewServer& s) { s.auth = Auth::password; }, .secret = "fake-typed"},
        {.what = "another user, its password typed", .set = [](NewServer& s) { s.auth = Auth::password; s.user = "other"; }, .secret = "fake-typed"},
        {.what = "another address, by the agent", .set = [](NewServer& s) { s.auth = Auth::agent; s.host = "moved.example"; }, .secret = std::nullopt},
        {.what = "another agent key", .set = [](NewServer& s) { s.auth = Auth::agent; s.agent_key = "SHA256:" + std::string(43, 'B'); }, .secret = std::nullopt},
        {.what = "a proxy", .set = [](NewServer& s) { s.jump = ""; s.proxy = via(proxy::Kind::socks5, "q.example", 1081, "qu", "fake-q"); }, .secret = std::nullopt},
        {.what = "the same proxy, its password kept", .set = [](NewServer& s) { s.jump = ""; s.proxy = via(proxy::Kind::socks5, "p.example", 1080, "pu"); }, .secret = std::nullopt},
        {.what = "no proxy, a jump host", .set = [](NewServer& s) { s.proxy = proxy::Proxy{}; s.jump = "old"; }, .secret = std::nullopt},
        {.what = "directly", .set = [](NewServer& s) { s.proxy = proxy::Proxy{}; s.jump = ""; }, .secret = std::nullopt},
        {.what = "a bind and times", .set = [](NewServer& s) { s.connect = keys_of("127.0.0.1", std::chrono::seconds(7), std::chrono::seconds(70)); }, .secret = std::nullopt},
    };
    int compared = 0;
    for (const auto& start : starts) {
        for (const auto& change : changes) {
            CAPTURE(start.what);
            CAPTURE(change.what);
            h.put(h.conf, head + start.lines);
            h.fill();
            auto store = h.secrets();
            if (!start.kept.empty()) store["box"] = start.kept;
            REQUIRE(passwords::save(h.store(), store));
            auto s = start.form;
            change.set(s);
            const auto keys = keys_for(s.host, s.port);
            const auto before = h.files();
            const auto tested = server_ops::target_after(h.env(), Save::edit, s, change.secret, keys);
            CHECK(h.files() == before);
            const auto done = server_ops::update_server(h.env(), s, change.secret, keys);
            if (!done) {
                REQUIRE_FALSE(tested.has_value());
                CHECK(tested.error() == done.error());
                continue;
            }
            // (A bind beside a jump host is saved, and refused by both alike: it belongs to the first hop.)
            CHECK(tested == saved_target(h, "box"));
            if (tested) ++compared;
        }
    }
    CHECK(compared >= 50);
}

TEST_CASE("the keys of an address are read before a login only when none that a login takes is trusted there") {
    Home h("grab-test-try-must-read");
    h.put(h.conf, old_section);
    const std::string host = "box.example";
    // Nothing trusted: read; the ones just trusted in the form: not again, for that address only.
    CHECK(server_ops::must_read_keys(h.env(), host, 22));
    CHECK_FALSE(server_ops::must_read_keys(h.env(), host, 22, keys_for(host, 22)));
    CHECK(server_ops::must_read_keys(h.env(), host, 23, keys_for(host, 22)));
    CHECK(server_ops::must_read_keys(h.env(), "other.example", 22, keys_for(host, 22)));
    // known_hosts has them.
    const std::string ours = known_ed25519;
    h.put(grab_known_hosts_path(), host + " " + ours + "\n");
    CHECK_FALSE(server_ops::must_read_keys(h.env(), host, 22));
    CHECK(server_ops::must_read_keys(h.env(), host, 23));
    // Trusted in the form as a new address's, and another key was pinned there meanwhile: the answer doesn't stand,
    // so they are read and asked about again. Ones of another address say nothing of this one.
    CHECK(server_ops::must_read_keys(h.env(), host, 22, keys_for(host, 22)));
    CHECK_FALSE(server_ops::must_read_keys(h.env(), host, 22, keys_for(host, 22, Case::changed)));
    CHECK_FALSE(server_ops::must_read_keys(h.env(), host, 22, keys_for("other.example", 22)));
    // Pinned as a login wouldn't take it (port 22 in brackets, key_check::mended): read, so that it can be mended.
    // A pattern pins nothing.
    for (const auto& line : {"[" + host + "]:22 " + ours + "\n", "*.example " + ours + "\n"}) {
        CAPTURE(line);
        h.put(grab_known_hosts_path(), line);
        CHECK(server_ops::must_read_keys(h.env(), host, 22));
        CHECK_FALSE(key_check::usable(host, 22, line));
    }
    CHECK(key_check::usable(host, 22, host + " " + ours + "\n"));
    CHECK_FALSE(key_check::usable(host, 22, ""));

    // After a login that met another key, or that had no kind of key in common with it, they are read for the
    // changed warning: this server's, never its jump host's.
    for (const auto kind : {ssh::Kind::host_key_changed, ssh::Kind::nothing_in_common, ssh::Kind::host_key_untrusted}) {
        auto why = failed_with(kind);
        CHECK(server_ops::read_keys_after(why));
        why.jump = "Main";
        CHECK_FALSE(server_ops::read_keys_after(why));
    }
    for (const auto kind : {ssh::Kind::password_refused, ssh::Kind::no_answer, ssh::Kind::not_ssh, ssh::Kind::host_key_unsupported}) {
        CHECK_FALSE(server_ops::read_keys_after(failed_with(kind)));
    }
}

TEST_CASE("an Edit logs in before it is saved only when what the login goes by changed") {
    server_ops::ServerInfo cur;
    cur.host = "box.example";
    cur.port = 22;
    cur.user = "tester";
    cur.auth = Auth::password;
    cur.jump = "Main";
    cur.bind = "127.0.0.1";
    const auto same = [] { return at("box.example", 22); };
    using Change = std::pair<std::string, std::function<void(NewServer&)>>;
    const std::optional<std::string> none;
    CHECK_FALSE(server_ops::edit_needs_login(cur, same(), none));
    CHECK_FALSE(server_ops::edit_needs_login(cur, same(), "")); // left blank: kept
    CHECK(server_ops::edit_needs_login(cur, same(), "fake-typed"));
    for (const auto& [what, set] : std::vector<Change>{
             {"host", [](NewServer& s) { s.host = "other.example"; }},
             {"port", [](NewServer& s) { s.port = 23; }},
             {"user", [](NewServer& s) { s.user = "other"; }},
             {"way to log in", [](NewServer& s) { s.auth = Auth::agent; }},
             {"proxy", [](NewServer& s) { s.proxy = via(proxy::Kind::socks5, "p.example", 1080); }},
             {"proxy password", [](NewServer& s) { s.proxy = via(proxy::Kind::none, {}, 0, {}, "fake-proxy"); }},
             {"jump host", [](NewServer& s) { s.jump = ""; }},
             {"bind", [](NewServer& s) { s.connect = keys_of("127.0.0.2"); }},
             {"bind removed", [](NewServer& s) { s.connect = NewServer::ConnectKeys{}; }},
         }) {
        CAPTURE(what);
        auto s = same();
        set(s);
        CHECK(server_ops::edit_needs_login(cur, s, none));
    }
    for (const auto& [what, set] : std::vector<Change>{
             {"search in", [](NewServer& s) { s.search_roots = {"/srv"}; }},
             {"folder levels", [](NewServer& s) { s.max_depth = 9; }},
             {"connections", [](NewServer& s) { s.max_connections = 3; }},
             {"jump only", [](NewServer& s) { s.jump_only = true; }},
             {"times", [](NewServer& s) { s.connect = keys_of("127.0.0.1", std::chrono::seconds(9)); }},
             {"the route as it is", [](NewServer& s) { s.proxy = proxy::Proxy{}; s.jump = "MAIN"; }},
         }) {
        CAPTURE(what);
        auto s = same();
        set(s);
        CHECK_FALSE(server_ops::edit_needs_login(cur, s, none));
    }
    // A key file, its passphrase, and the agent's key.
    cur.auth = Auth::key;
    cur.key_file = "C:/keys/id";
    auto by_key = same();
    by_key.auth = Auth::key;
    by_key.key_file = cur.key_file;
    CHECK_FALSE(server_ops::edit_needs_login(cur, by_key, none));
    CHECK(server_ops::edit_needs_login(cur, by_key, "fake-phrase"));
    by_key.key_file = "C:/keys/other";
    CHECK(server_ops::edit_needs_login(cur, by_key, none));
    cur.auth = Auth::agent;
    cur.agent_key = "SHA256:a";
    auto by_agent = same();
    by_agent.auth = Auth::agent;
    CHECK_FALSE(server_ops::edit_needs_login(cur, by_agent, none)); // not given: kept, the key file beside it too
    by_agent.agent_key = "SHA256:a";
    CHECK_FALSE(server_ops::edit_needs_login(cur, by_agent, none));
    by_agent.agent_key = "";
    CHECK(server_ops::edit_needs_login(cur, by_agent, none));
    // A server grab doesn't connect to for its route, which the lists then show as none: Directly is a change too.
    cur.agent_key.clear();
    cur.jump.clear();
    cur.bind.reset();
    cur.unusable = "[box] connects through a proxy grab won't use";
    by_agent = same();
    by_agent.auth = Auth::agent;
    CHECK_FALSE(server_ops::edit_needs_login(cur, by_agent, none)); // no route given: kept
    by_agent.proxy = proxy::Proxy{};
    CHECK(server_ops::edit_needs_login(cur, by_agent, none));
    by_agent.proxy.reset();
    by_agent.jump = "";
    CHECK(server_ops::edit_needs_login(cur, by_agent, none));
    cur.unusable.clear();
    CHECK_FALSE(server_ops::edit_needs_login(cur, by_agent, none));
    // Details that couldn't be read: nothing to compare with, whatever part of them is there.
    cur = {};
    cur.error = "[box] has no connection details";
    CHECK(server_ops::edit_needs_login(cur, same(), none));
    cur.host = "box.example";
    cur.port = 22;
    cur.user = "tester";
    cur.auth = Auth::password;
    CHECK(server_ops::edit_needs_login(cur, same(), none));
    cur.error.clear();
    CHECK_FALSE(server_ops::edit_needs_login(cur, same(), none));

    // list_servers fills in the key it compares with.
    Home h("grab-test-try-edit-rule");
    h.put(h.conf, "[box]\nhost = box.example\nuser = tester\nauth = agent\nagent_key = SHA256:" + std::string(43, 'A') + "\n");
    const auto listed = server_ops::list_servers(h.env());
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].agent_key == "SHA256:" + std::string(43, 'A'));
}

TEST_CASE("Save anyway: which failures allow it, and what is trusted then") {
    using K = ssh::Kind;
    for (const auto kind : not_reached) {
        CHECK(server_ops::may_save_anyway(failed_with(kind), false) == Anyway::without_key);
        CHECK(server_ops::may_save_anyway(failed_with(kind), true) == Anyway::yes);
    }
    // Something else is there, a key nobody answered for, or what was typed can't log in.
    for (const auto kind : {K::not_ssh, K::nothing_in_common, K::host_key_untrusted, K::host_key_changed, K::host_key_unsupported, K::no_secret,
                            K::key_unreadable, K::key_public, K::key_on_device, K::key_unusable, K::passphrase_needed, K::passphrase_wrong}) {
        CAPTURE(static_cast<int>(kind));
        CHECK(server_ops::may_save_anyway(failed_with(kind), false) == Anyway::no);
        CHECK(server_ops::may_save_anyway(failed_with(kind), true) == Anyway::no);
    }
    // The login and what comes after it, once the key is trusted; never without one.
    for (const auto kind : {K::password_refused, K::password_expired, K::more_than_password, K::key_refused, K::agent_keys_refused, K::too_many_tries,
                            K::no_password_method, K::no_sftp, K::home_unreadable, K::agent_unreachable, K::agent_empty, K::agent_key_missing,
                            K::agent_wont_sign, K::other}) {
        CAPTURE(static_cast<int>(kind));
        CHECK(server_ops::may_save_anyway(failed_with(kind), true) == Anyway::yes);
        CHECK(server_ops::may_save_anyway(failed_with(kind), false) == Anyway::no);
    }
}

TEST_CASE("Save anyway: a server that can't be reached is saved with no key, and grab doesn't connect to it until one is trusted") {
    Home h("grab-test-try-anyway");
    h.put(h.conf, old_section);
    h.put(grab_known_hosts_path(), "old.example ssh-ed25519 AAAAOLD\n");
    const auto s = at("new.example", 22);
    const auto before = h.files();
    // Not where something has to be put right first, nor with a key file that can't log in: nothing is written.
    for (const auto kind : {ssh::Kind::not_ssh, ssh::Kind::host_key_changed, ssh::Kind::password_refused}) {
        const auto refused = server_ops::save_anyway(h.env(), Save::add, s, "fake-typed", std::nullopt, failed_with(kind));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == "not saved: what it said");
        CHECK(h.files() == before);
    }
    // (One that is there: the save itself only looks for the file.)
    h.put(h.dir / "id.txt", "not a key");
    auto bad_key = at("new.example", 22, Auth::key);
    bad_key.key_file = util::path_to_utf8(h.dir / "id.txt");
    const auto beside = h.files();
    const auto no_key = server_ops::save_anyway(h.env(), Save::add, bad_key, std::nullopt, std::nullopt, failed_with(ssh::Kind::no_answer));
    REQUIRE_FALSE(no_key.has_value());
    CHECK_MESSAGE(no_key.error().starts_with("not saved: "), no_key.error());
    CHECK(h.files() == beside);

    const auto saved = server_ops::save_anyway(h.env(), Save::add, s, "fake-typed", std::nullopt, failed_with(ssh::Kind::no_answer));
    REQUIRE_MESSAGE(saved.has_value(), saved.error_or(""));
    CHECK(h.get(grab_known_hosts_path()) == "old.example ssh-ed25519 AAAAOLD\n");
    CHECK(h.secrets().at("box").at("password").value == "fake-typed");
    CHECK(h.get(h.conf).contains("[box]\nhost = new.example\n"));
    // A save with no key to pin leaves the warning about an address's changed key alone.
    h.put(grab_known_hosts_path(), std::string("old.example ssh-ed25519 AAAAOLD\nseen.example ") + known_ed25519 + "\n");
    key_check::note_changed("seen.example", 22, {{.type = "ssh-ed25519", .key = "AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe", .fingerprint = {}}});
    auto seen = at("seen.example", 22);
    seen.name = "seen";
    REQUIRE(server_ops::save_anyway(h.env(), Save::add, seen, "fake-typed", std::nullopt, failed_with(ssh::Kind::no_answer)).has_value());
    CHECK(key_check::changed("seen.example", 22, h.get(grab_known_hosts_path())));
    key_check::forget_changed("seen.example", 22);
    // As with a server that lost its key: nothing is dialled.
    const auto ctx = engine::load_context(h.conf, std::string("box"), false);
    REQUIRE(ctx.has_value());
    CHECK_FALSE(engine::check_pinned(*ctx).has_value());
    // With keys trusted before a login that failed: they are saved with it, and that ends the warning.
    auto second = at("second.example", 22);
    second.name = "second";
    key_check::note_changed("second.example", 22, {{.type = "ssh-ed25519", .key = "AAAAOTHER", .fingerprint = {}}});
    const auto with_key = server_ops::save_anyway(h.env(), Save::add, second, "fake-typed", keys_for("second.example", 22), failed_with(ssh::Kind::password_refused));
    REQUIRE_MESSAGE(with_key.has_value(), with_key.error_or(""));
    CHECK(h.get(grab_known_hosts_path()).contains("second.example ssh-ed25519 AAAANEW"));
    CHECK_FALSE(key_check::changed("second.example", 22, h.get(grab_known_hosts_path())));
    // An Edit too: its new address, unreached, takes the old one's pins with it only as every Edit does.
    auto moved = at("moved.example", 22);
    REQUIRE(server_ops::save_anyway(h.env(), Save::edit, moved, "fake-typed", std::nullopt, failed_with(ssh::Kind::no_such_name)).has_value());
    CHECK(h.get(h.conf).contains("[box]\nhost = moved.example\n"));
    CHECK_FALSE(h.get(grab_known_hosts_path()).contains("moved.example"));
}

TEST_CASE("keys read again beside the ones just trusted: only what was answered for is taken, and the address's own pins come first") {
    Home h("grab-test-try-compare");
    h.put(h.conf, old_section);
    const std::string a = std::string("box.example ") + known_ed25519;
    const std::string rsa = "box.example ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAAAR";
    const std::string x = "box.example ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe";
    const auto keys = [](std::vector<std::string> lines, Case as) { return HostKeys{.lines = std::move(lines), .fingerprints = {}, .as = as}; };
    const auto again = [&](const std::string& known, const std::vector<std::string>& shown, const std::optional<HostKeys>& kept) {
        return server_ops::compare_keys("box.example", 22, known, keys(shown, Case::fresh), kept);
    };
    // The trusted key again, and beside it one of a type nobody was asked about: it isn't taken, in memory or by the save.
    const auto kept = keys({a}, Case::fresh);
    auto got = again("", {a, rsa}, kept);
    CHECK(got.check.is == Case::same);
    CHECK(got.check.beside.size() == 1);
    CHECK_FALSE(got.pinned);
    CHECK(got.keys.lines == kept.lines);
    CHECK(got.keys.as == Case::fresh);
    REQUIRE(server_ops::add_server(h.env(), at("box.example", 22), "fake-typed", got.keys).has_value());
    CHECK(h.get(grab_known_hosts_path()) == a + "\n");
    // The same after the changed warning.
    got = again(x + "\n", {a, rsa}, keys({a}, Case::changed));
    CHECK(got.keys.lines == kept.lines);
    CHECK(got.keys.as == Case::changed);
    // Another key than the kept one: changed. All that is shown is asked about, so all of it is taken with a yes.
    got = again("", {x, rsa}, kept);
    CHECK(got.check.is == Case::changed);
    CHECK(got.keys.lines == std::vector{x, rsa});
    CHECK(got.keys.as == Case::changed);
    // known_hosts' own key again, after another one was answered for and not saved: the trusted one, no change.
    got = again(x + "\n", {x}, keys({a}, Case::changed));
    CHECK(got.check.is == Case::same);
    CHECK(got.keys.as == Case::same);
    CHECK(got.pinned);
    // Nothing kept, and kept keys that no longer stand (another grab pinned one there since): known_hosts alone.
    CHECK(again("", {a}, std::nullopt).check.is == Case::fresh);
    got = again(x + "\n", {a}, kept);
    CHECK(got.check.is == Case::changed);
    CHECK_FALSE(got.pinned);
}

TEST_CASE("a save writes what the login test learned, for the login that answered only") {
    Home h("grab-test-try-findings");
    h.put(h.conf, "[old]\nhost = old.example\nuser = o\nauth = agent\n");
    const auto s = at("new.example", 2222);
    auto found = learned_at("new.example", 2222);
    const auto added = server_ops::add_server(h.env(), s, "fake-typed", keys_for(s.host, s.port), found);
    REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
    const auto text = h.get(h.conf);
    CHECK_MESSAGE(text.contains("shell_type = unix\nmd5sum_command = md5sum\nsha1sum_command = sha1sum\n"), text);
    CHECK(text.contains("default_remote = box\n")); // there was none
    CHECK(h.get(grab_known_hosts_path()).contains("[new.example]:2222 ssh-ed25519 AAAANEW"));
    CHECK_MESSAGE(h.get(h.limits()).contains("tester@new.example"), h.get(h.limits()));
    // The Edit that moves it: the answer of the new address, not the old one's; keys it has stay.
    auto moved = at("moved.example", 22);
    found = learned_at("moved.example", 22, "gmd5sum");
    REQUIRE(server_ops::update_server(h.env(), moved, "fake-typed", keys_for("moved.example", 22), found).has_value());
    CHECK(h.get(h.conf).contains("md5sum_command = gmd5sum\n"));
    CHECK_MESSAGE(h.get(h.limits()).contains("tester@moved.example"), h.get(h.limits()));
    // An answer from another login is nobody's here.
    const auto limits = h.get(h.limits());
    found.login.user = "else";
    found.commands.md5sum_command = "evil";
    auto third = at("third.example", 22);
    third.name = "third";
    REQUIRE(server_ops::add_server(h.env(), third, "fake-typed", keys_for("third.example", 22), found).has_value());
    CHECK_FALSE(h.get(h.conf).contains("evil"));
    CHECK(h.get(h.limits()) == limits);
}

#ifdef _WIN32
namespace {

// A save with everything to write, failing at each of its writes in turn.
void fail_each_write(const std::string& name, bool edit) {
    const Home h(name);
    const auto found = learned_at("box.example", 2222);
    const auto s = at("box.example", 2222);
    // An Edit to another port of a server that is there, whose pins go to the new one.
    const std::string edited = std::string(old_section) + "\n[box]\nhost = box.example\nport = 22\nuser = tester\nauth = password\n";
    const auto save = [&] {
        const auto keys = keys_for(s.host, s.port);
        return edit ? server_ops::update_server(h.env(), s, "fake-typed", keys, found) : server_ops::add_server(h.env(), s, "fake-typed", keys, found);
    };
    for (const auto& file : {h.store(), h.conf, h.limits(), grab_known_hosts_path()}) {
        CAPTURE(util::path_to_utf8(file));
        h.put(h.conf, edit ? edited : old_section);
        h.fill();
        const auto before = h.files();
        read_only(file, true);
        const auto refused = save();
        read_only(file, false);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().contains(util::path_to_utf8(file.filename())));
        CHECK_FALSE(refused.error().contains("could not be put back"));
        CHECK(h.files() == before);
        if (file == h.conf) continue; // (without a grab.conf there is nothing to save into)
        // A folder where the file belongs, and none of the others there yet.
        for (const auto& gone : {h.store(), h.limits(), grab_known_hosts_path()}) std::filesystem::remove(gone);
        std::filesystem::create_directories(file / "in the way");
        const auto bare = h.files();
        CHECK_FALSE(save().has_value());
        CHECK(h.files() == bare);
        std::filesystem::remove_all(file);
    }
    // The same save goes through once nothing is in the way: the pins too.
    h.put(h.conf, edit ? edited : old_section);
    h.fill();
    const auto done = save();
    REQUIRE_MESSAGE(done.has_value(), done.error_or(""));
    CHECK(h.get(grab_known_hosts_path()).contains("[box.example]:2222 ssh-ed25519 AAAANEW"));
}

} // namespace

TEST_CASE("a new server's save that fails at any of its writes leaves every file as it was, to the byte") {
    fail_each_write("grab-test-try-rollback-add", false);
}

TEST_CASE("an Edit's save that fails at any of its writes leaves every file as it was, to the byte") {
    fail_each_write("grab-test-try-rollback-edit", true);
}

TEST_CASE("a save that fails puts a store that can't be decrypted back where it was, with no copy beside it") {
    Home h("grab-test-try-rollback-store");
    h.put(h.conf, old_section);
    h.fill();
    h.put(h.store(), "grab-passwords-sealed 1\nanother account's");
    const auto before = h.files();
    const auto s = at("box.example", 2222);
    // A login test reads it as the save would leave it, and moves nothing.
    REQUIRE(server_ops::target_after(h.env(), Save::add, s, "fake-typed", keys_for(s.host, s.port)).has_value());
    CHECK(h.files() == before);
    read_only(h.conf, true);
    const auto refused = server_ops::add_server(h.env(), s, "fake-typed", keys_for(s.host, s.port));
    read_only(h.conf, false);
    REQUIRE_FALSE(refused.has_value());
    CHECK(h.files() == before);
}

TEST_CASE("the target a login test connects to is the one the save leaves: its jump host's secrets too, beside a store that can't be decrypted") {
    // The save sets that store aside, and with it what kept grab off the jump host, which logs in by the agent.
    Home h("grab-test-try-target-store");
    h.put(h.conf, std::string(old_section) + "\n[gate]\nhost = gate.example\nuser = g\nauth = agent\n");
    h.fill();
    h.put(grab_known_hosts_path(), std::string("gate.example ") + known_ed25519 + "\n");
    h.put(h.store(), "grab-passwords-sealed 1\nanother account's");
    auto s = at("box.example", 2222);
    s.jump = "gate";
    const auto keys = keys_for(s.host, s.port);
    const auto before = h.files();
    const auto tested = server_ops::target_after(h.env(), Save::add, s, "fake-typed", keys);
    REQUIRE_MESSAGE(tested.has_value(), tested.error_or(""));
    CHECK(h.files() == before);
    const auto added = server_ops::add_server(h.env(), s, "fake-typed", keys);
    REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
    CHECK(tested == saved_target(h, "box"));
    REQUIRE(static_cast<bool>(tested->jump));
    CHECK(tested->jump->target.host == "gate.example");
}

TEST_CASE("a save whose keys another grab changed meanwhile writes nothing at all") {
    Home h("grab-test-try-meanwhile");
    h.put(h.conf, old_section);
    h.fill();
    const auto s = at("box.example", 2222);
    const std::string theirs = std::string("[box.example]:2222 ") + known_ed25519 + "\n";
    h.put(grab_known_hosts_path(), theirs);
    const auto before = h.files();
    const auto keys = keys_for(s.host, s.port); // trusted when nothing was pinned there
    for (const bool tried : {true, false}) {
        CAPTURE(tried);
        const auto refused = tried ? server_ops::target_after(h.env(), Save::add, s, "fake-typed", keys).transform([](const auto&) { return std::string{}; })
                                   : server_ops::add_server(h.env(), s, "fake-typed", keys);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == "the host key trusted for box.example:2222 was changed by another grab meanwhile: try again");
        CHECK(h.files() == before);
    }
    // The changed warning answered: it takes its place.
    const auto done = server_ops::add_server(h.env(), s, "fake-typed", keys_for(s.host, s.port, Case::changed));
    REQUIRE_MESSAGE(done.has_value(), done.error_or(""));
    CHECK(h.get(grab_known_hosts_path()) == "[box.example]:2222 ssh-ed25519 AAAANEW\n");
}

TEST_CASE("two saves at the same moment, twenty times over, lose no server, password or pin") {
    Home h("grab-test-try-two-saves");
    h.put(h.conf, old_section);
    h.fill();
    h.put(pins::path_for(h.conf), "{}");
    h.put(saveto::path_for(h.conf), "{}");
    const auto stale = h.env(); // what both looked at before either saved
    const auto one = [&](const std::string& who, std::vector<std::string>& failed) {
        for (int i = 0; i < 20; ++i) {
            const auto host = std::format("{}{}.example", who, i);
            auto s = at(host, 22);
            s.name = std::format("{}{}", who, i);
            const auto found = learned_at(host, 22);
            const auto done = server_ops::add_server(stale, s, "fake-" + s.name, keys_for(host, 22), found);
            if (!done) failed.push_back(done.error());
        }
    };
    std::vector<std::string> a;
    std::vector<std::string> b;
    {
        const std::jthread first([&] { one("a", a); });
        const std::jthread second([&] { one("b", b); });
    }
    CHECK_MESSAGE(a.empty(), util::join(a, "; "));
    CHECK_MESSAGE(b.empty(), util::join(b, "; "));
    const auto store = h.secrets();
    const auto pinned = h.get(grab_known_hosts_path());
    const auto text = h.get(h.conf);
    const auto limits = h.get(h.limits());
    for (int i = 0; i < 20; ++i) {
        for (const char* who : {"a", "b"}) {
            const auto name = std::format("{}{}", who, i);
            CAPTURE(name);
            REQUIRE(store.contains(name));
            CHECK(store.at(name).at("password").value == "fake-" + name);
            CHECK(pinned.contains(std::format("{}.example ssh-ed25519 AAAANEW", name)));
            CHECK(text.contains(std::format("[{}]\n", name)));
            CHECK(limits.contains(std::format("tester@{}.example", name)));
        }
    }
    CHECK(store.at("old").at("password").value == "fake-old");
}

namespace {

// rclone serve sftp as a form's details have it: its address, and its key read and just trusted.
struct Typed {
    NewServer server;
    HostKeys keys;
    explicit Typed(const test::SftpServe& serve) : server(at("127.0.0.1", serve.target().port)) {
        keys.lines = {std::string(util::trim(util::read_file(serve.dir() / "known_hosts").value_or("")))};
    }
};

// Another ed25519 key for the same address, as a server that isn't the trusted one would show against it.
HostKeys other_key(int port, Case as) {
    return HostKeys{.lines = {std::format("[127.0.0.1]:{} {}", port, known_ed25519)}, .fingerprints = {}, .as = as};
}

} // namespace

TEST_CASE("try_login: a wrong password is one login, and nothing is written; a right one hands the save all it needs (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-try-login");
    h.put(h.conf, "[old]\nhost = old.example\nuser = o\nauth = agent\n");
    h.fill();
    const Typed typed(serve);
    const auto before = h.files();
    const Logged logging(h);

    auto tried = server_ops::try_login(h.env(), Save::add, typed.server, "fake-wrong-pw", typed.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    auto why = tried->problem.value_or(ssh::Problem{});
    CHECK(why.kind == ssh::Kind::password_refused);
    CHECK(why.field == "secret");
    CHECK_FALSE(tried->result.ok());
    // The host as typed: no saved server's name in a form's words.
    CHECK_MESSAGE(why.what.contains("127.0.0.1"), why.what);
    CHECK_FALSE(why.what.contains("box"));
    CHECK(tried->anyway == Anyway::yes);
    CHECK_FALSE(tried->read_keys);
    CHECK_FALSE(tried->found.find.has_value());
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    CHECK(h.files() == before);
    // What Save anyway gives the new server's pool, in that server's words, the password in none.
    const auto kept = tried->refused;
    REQUIRE(kept.has_value());
    if (kept) {
        CHECK_MESSAGE(kept->error.problem.what.contains("box"), kept->error.problem.what);
        CHECK(kept->error.problem.kind == ssh::Kind::password_refused);
    }
    CHECK_FALSE(std::format("{}{}{}", why.what, why.hint, why.detail).contains("fake-wrong-pw"));
    // The log names the server as typed, which its words don't, and never the password.
    const auto logged = h.get(h.dir / "grab.log");
    CHECK_MESSAGE(logged.contains("login\tbox\ttester@127.0.0.1"), logged);
    CHECK_MESSAGE(logged.contains("server\ttried\tbox\tfailed"), logged);
    CHECK_FALSE(logged.contains("fake-wrong-pw"));

    // The same details once more: a person asked, so it is one more login, not a refusal kept in the program.
    tried = server_ops::try_login(h.env(), Save::add, typed.server, "fake-wrong-pw", typed.keys);
    REQUIRE(tried.has_value());
    CHECK_MESSAGE(serve.password_attempts() == 2, serve.log());

    tried = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", typed.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
    CHECK(tried->result.ok());
    CHECK_FALSE(tried->result.grab_search.empty());
    CHECK_FALSE(tried->result.checksums.empty());
    CHECK_FALSE(tried->refused.has_value());
    CHECK(tried->found.find.has_value());
    CHECK_MESSAGE(serve.password_attempts() == 3, serve.log()); // the whole of it on one login
    CHECK(h.files() == before);

    // Saved with what it learned, and nothing asked again.
    h.put(pins::path_for(h.conf), "{}");
    h.put(saveto::path_for(h.conf), "{}");
    const auto added = server_ops::add_server(h.env(), typed.server, "fake-right-pw", typed.keys, tried->found);
    REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
    CHECK(h.get(h.limits()).contains(std::format("tester@127.0.0.1:{}", typed.server.port)));
    CHECK(h.get(grab_known_hosts_path()).contains(typed.keys.lines.front()));
    CHECK(serve.password_attempts() == 3);

    // A server used only as a jump host is only logged in to, as by Test.
    auto only = typed.server;
    only.name = "only";
    only.jump_only = true;
    tried = server_ops::try_login(h.env(), Save::add, only, "fake-right-pw", typed.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK(tried->ok());
    CHECK(tried->result.login_only);
    CHECK_FALSE(tried->found.find.has_value());
    CHECK(serve.password_attempts() == 4);

    // An Edit with nothing typed: the saved password, from the store.
    const auto saved = h.files();
    tried = server_ops::try_login(h.env(), Save::edit, typed.server, std::nullopt, std::nullopt);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
    CHECK(serve.password_attempts() == 5);
    CHECK(h.files() == saved);
}

TEST_CASE("try_login: a key that differs from the ones just trusted is refused as from the file, before the password is sent (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-key-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-try-key");
    h.put(h.conf, old_section);
    const Typed typed(serve);
    const int port = typed.server.port;
    const auto problem = [](const std::expected<server_ops::Tried, std::string>& t) {
        REQUIRE_MESSAGE(t.has_value(), t.error_or(""));
        return t->problem.value_or(ssh::Problem{});
    };
    // In memory, and the same key in the file: the same words, the same refusal.
    const auto in_memory = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", other_key(port, Case::fresh));
    h.put(grab_known_hosts_path(), other_key(port, Case::same).lines.front() + "\n");
    const auto from_file = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", std::nullopt);
    const auto by_memory = problem(in_memory);
    const auto by_file = problem(from_file);
    CHECK(by_memory.kind == ssh::Kind::host_key_changed);
    CHECK(by_memory == by_file);
    for (const auto* t : {&in_memory, &from_file}) {
        CHECK((*t)->read_keys); // the changed warning is due
        CHECK((*t)->anyway == Anyway::no);
        CHECK_FALSE((*t)->refused.has_value());
    }
    // Trusted in the file, and the right key in memory only by an answer to the changed warning.
    const auto unasked = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", typed.keys);
    REQUIRE_FALSE(unasked.has_value());
    CHECK(unasked.error().contains("was changed by another grab meanwhile"));
    CHECK_MESSAGE(serve.password_attempts() == 0, serve.log());
    // The card of a server pinned there still warns after a login by keys only the form trusts.
    REQUIRE(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
    auto answered = typed.keys;
    answered.as = Case::changed;
    const auto before = h.files();
    const auto tried = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", answered);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
    CHECK(serve.password_attempts() == 1);
    CHECK(h.files() == before);
    CHECK(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
    // The save settles it.
    REQUIRE(server_ops::add_server(h.env(), typed.server, "fake-right-pw", answered, tried->found).has_value());
    CHECK_FALSE(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
}

TEST_CASE("keys read again after a login that met others are compared with the ones just trusted: changed, not new (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-again-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-try-again");
    h.put(h.conf, old_section);
    const Typed typed(serve);
    const int port = typed.server.port;
    const auto read = [&](const std::optional<HostKeys>& kept) {
        auto r = server_ops::read_host_keys(h.env(), "127.0.0.1", port, {}, {}, kept);
        REQUIRE_MESSAGE(r.has_value(), (r ? "" : r.error().what));
        return std::move(*r);
    };
    CHECK(read({}).check.is == Case::fresh);
    // Another key was trusted a moment ago, in memory only: the warning, and its answer makes the save's.
    auto again = read(other_key(port, Case::fresh));
    CHECK(again.check.is == Case::changed);
    CHECK(again.keys.as == Case::changed);
    CHECK_FALSE(again.check.trusted.empty());
    const auto tried = server_ops::try_login(h.env(), Save::add, typed.server, "fake-right-pw", again.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
    // The same key as the one just trusted: no question, and it is saved as the new one it was.
    again = read(typed.keys);
    CHECK(again.check.is == Case::same);
    CHECK(again.keys.as == Case::fresh);
    CHECK(again.keys.lines == typed.keys.lines);
    REQUIRE(server_ops::add_server(h.env(), typed.server, "fake-right-pw", again.keys).has_value());
    CHECK(h.get(grab_known_hosts_path()).contains(typed.keys.lines.front()));
    // known_hosts has another one, the warning was answered: that key again asks nothing, and the card of the
    // server there still warns until the save.
    h.put(grab_known_hosts_path(), other_key(port, Case::same).lines.front() + "\n");
    auto answered = read({}).keys;
    CHECK(answered.as == Case::changed);
    again = read(answered);
    CHECK(again.check.is == Case::same);
    CHECK(again.keys.as == Case::changed);
    CHECK(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
    REQUIRE(server_ops::update_server(h.env(), typed.server, "fake-right-pw", again.keys).has_value());
    CHECK_FALSE(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
    // The key known_hosts has, although another was answered for since: no warning, and it ends the card's.
    key_check::note_changed("127.0.0.1", port, {{.type = "ssh-ed25519", .key = "AAAAOTHER", .fingerprint = {}}});
    again = read(other_key(port, Case::changed));
    CHECK(again.check.is == Case::same);
    CHECK(again.keys.as == Case::same);
    CHECK_FALSE(key_check::changed("127.0.0.1", port, h.get(grab_known_hosts_path())));
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log()); // reading them never logs in
}

TEST_CASE("try_login: nothing is dialled without a trusted key, its own or its jump host's") {
    Home h("grab-test-try-untrusted");
    h.put(h.conf, old_section);
    test::OneShotServer server("", test::Shot::hang_up);
    auto s = at("127.0.0.1", server.port);
    auto tried = server_ops::try_login(h.env(), Save::add, s, "fake-typed", std::nullopt);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK(tried->problem.value_or(ssh::Problem{}).kind == ssh::Kind::host_key_untrusted);
    CHECK(tried->read_keys);
    CHECK(tried->anyway == Anyway::no);
    s.jump = "old";
    const auto keys = keys_for("127.0.0.1", server.port);
    tried = server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    const auto why = tried->problem.value_or(ssh::Problem{});
    CHECK(why.kind == ssh::Kind::host_key_untrusted);
    CHECK(why.field == "jump");
    CHECK(why.jump == "old");
    CHECK_FALSE(tried->read_keys);
    CHECK_FALSE(server.accepted());
    // Bad input is the save's own error: nothing to try.
    s.jump = "nowhere";
    CHECK_FALSE(server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys).has_value());
    s.jump.reset();
    CHECK(server_ops::try_login(h.env(), Save::add, s, "", keys).error_or("") == "enter the password");
    CHECK_FALSE(server.accepted());
}

TEST_CASE("try_login: a secret that isn't in grab's store any more is the form's field to fill in, not an error of the save") {
    Home h("grab-test-try-no-secret");
    test::OneShotServer server("", test::Shot::hang_up);
    const std::string address = std::format("host = 127.0.0.1\nport = {}\nuser = tester\n", server.port);
    const auto keys = keys_for("127.0.0.1", server.port);
    const auto why_of = [&](const std::string& auth, const NewServer& s, ssh::Kind kind = ssh::Kind::no_secret) {
        h.put(h.conf, "[gate]\nhost = gate.example\nuser = tester\nauth = password\n\n[box]\n" + address + "auth = " + auth + "\n");
        const auto tried = server_ops::try_login(h.env(), Save::edit, s, std::nullopt, keys);
        REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
        CHECK_FALSE(tried->result.ok());
        CHECK_FALSE(server_ops::test_lines(tried->result).empty());
        CHECK(tried->anyway == Anyway::no);
        CHECK_FALSE(tried->refused.has_value());
        const auto why = tried->problem.value_or(ssh::Problem{});
        CHECK(why.stage == ssh::Stage::this_pc);
        CHECK(why.kind == kind);
        return why;
    };
    auto why = why_of("password", at("127.0.0.1", server.port));
    CHECK(why.field == "secret");
    CHECK_MESSAGE(why.what.starts_with("enter the password"), why.what);
    CHECK_FALSE(why.what.contains("Edit"));
    why = why_of("stored_key", at("127.0.0.1", server.port, Auth::stored_key));
    CHECK(why.field == "auth");
    CHECK_FALSE(why.what.contains("Edit"));
    REQUIRE(passwords::save(h.store(), {{"box", {{"key_pem", {.binding = {.user = "tester", .host = "127.0.0.1", .port = server.port}, .value = "not \"a key"}}}}}));
    why = why_of("stored_key", at("127.0.0.1", server.port, Auth::stored_key), ssh::Kind::key_unusable);
    CHECK(why.field == "auth");
    CHECK_MESSAGE(why.what.contains("can't be read"), why.what);
    // The jump host's own: put right there.
    h.put(grab_known_hosts_path(), std::string("gate.example ") + known_ed25519 + "\n");
    auto behind = at("127.0.0.1", server.port, Auth::agent);
    behind.jump = "gate";
    why = why_of("agent", behind);
    CHECK(why.field == "jump");
    CHECK(why.jump == "gate");
    CHECK_FALSE(server.accepted());
}

namespace {

// The jump-host registry with `host` as every jump host, as it was again after, every login stopped.
struct Jumps {
    jump::Options before = jump::options();
    explicit Jumps(const std::shared_ptr<test::FakeJumpHost>& host) {
        jump::Options o;
        o.log_in = host->log_in();
        jump::set_options(std::move(o));
    }
    ~Jumps() {
        try {
            jump::stop_all();
            jump::set_options(before);
        } catch (...) {
            std::fputs("the jump hosts' logins didn't stop\n", stderr);
        }
    }
    Jumps(const Jumps&) = delete;
    Jumps& operator=(const Jumps&) = delete;
};

// grab.conf with the jump host "gate" at `host`:`port`, its password in the store.
void save_gate(const Home& h, const std::string& host, int port) {
    h.put(h.conf, std::format("[gate]\nhost = {}\nport = {}\nuser = tester\nauth = password\n", host, port));
    REQUIRE(passwords::save(h.store(), {{"gate", {{"password", {.binding = {.user = "tester", .host = host, .port = port}, .value = "fake-gate"}}}}}));
}

} // namespace

TEST_CASE("try_login: through a jump host typed, one login on each; the keys just trusted are the server's, never the jump host's (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-jump-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-try-jump");
    save_gate(h, "gate.example", 22);
    h.put(grab_known_hosts_path(), std::string("gate.example ") + known_ed25519 + "\n");
    const auto host = std::make_shared<test::FakeJumpHost>();
    host->relay_to_localhost();
    const Jumps jumps(host);
    const auto logins = [&] {
        int n = 0;
        host->with([&](test::FakeJumpHost& f) { n = f.logins; });
        return n;
    };
    const Typed typed(serve);
    auto s = typed.server;
    s.jump = "gate";
    const auto before = h.files();
    auto tried = server_ops::try_login(h.env(), Save::add, s, "fake-right-pw", typed.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
    CHECK(tried->result.jump == "gate");
    CHECK(logins() == 1);
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    CHECK(h.files() == before);
    // Another key trusted in memory: refused through the tunnel too, before the password is sent.
    tried = server_ops::try_login(h.env(), Save::add, s, "fake-right-pw", other_key(s.port, Case::fresh));
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK(tried->problem.value_or(ssh::Problem{}).kind == ssh::Kind::host_key_changed);
    CHECK(tried->problem.value_or(ssh::Problem{}).jump.empty());
    CHECK(tried->read_keys);
    CHECK(serve.password_attempts() == 1);
    // A jump host at the address whose key only the form trusts: known_hosts doesn't, and nothing is dialled.
    const int so_far = logins();
    save_gate(h, "127.0.0.1", s.port);
    tried = server_ops::try_login(h.env(), Save::add, s, "fake-right-pw", typed.keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    CHECK(tried->problem.value_or(ssh::Problem{}).kind == ssh::Kind::host_key_untrusted);
    CHECK(tried->problem.value_or(ssh::Problem{}).field == "jump");
    CHECK(tried->anyway == Anyway::no);
    CHECK(logins() == so_far);
    CHECK(serve.password_attempts() == 1);
}

TEST_CASE("try_login: a jump host's own refused login stays the jump host's, through Save anyway too") {
    Home h("grab-test-try-jump-refused");
    save_gate(h, "gate.example", 22);
    h.put(grab_known_hosts_path(), std::string("gate.example ") + known_ed25519 + "\n");
    const auto host = std::make_shared<test::FakeJumpHost>();
    host->login_errors = {test::refused_login()};
    const Jumps jumps(host);
    auto s = at("box.example", 22);
    s.jump = "gate";
    const HostKeys keys{.lines = {std::string("box.example ") + known_ed25519}, .fingerprints = {}, .as = Case::fresh};
    const auto tried = server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys);
    REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
    const auto why = tried->problem.value_or(ssh::Problem{});
    CHECK(why.jump == "gate");
    CHECK(why.kind == ssh::Kind::password_refused);
    CHECK(tried->anyway == Anyway::yes);
    CHECK_FALSE(tried->refused.has_value()); // not the new server's pool's
    const auto gate = saved_target(h, "gate");
    REQUIRE(gate.has_value());
    CHECK(jump::kept_failure(*gate).has_value());
    // The save changes nothing about the jump host, so nothing logs in to it by itself after it.
    REQUIRE(server_ops::save_anyway(h.env(), Save::add, s, "fake-typed", keys, why).has_value());
    CHECK(jump::kept_failure(*gate).has_value());
    REQUIRE(server_ops::save_anyway(h.env(), Save::edit, s, "fake-typed", std::nullopt, why).has_value());
    CHECK(jump::kept_failure(*gate).has_value());
    host->with([](test::FakeJumpHost& f) { CHECK(f.logins == 1); });
    // Any other save has it tried again, as before.
    REQUIRE(server_ops::save_anyway(h.env(), Save::edit, s, "fake-typed", std::nullopt, failed_with(ssh::Kind::password_refused)).has_value());
    CHECK_FALSE(jump::kept_failure(*gate).has_value());
}

TEST_CASE("Save anyway: a new server that is down behind a proxy or a jump host is saved with no key") {
    Home h("grab-test-try-behind");
    save_gate(h, "gate.example", 22);
    const auto may = [&](const ssh::Reach& reach) {
        const auto read = server_ops::read_host_keys(h.env(), "box.example", 22, {}, reach);
        REQUIRE_FALSE(read.has_value());
        CAPTURE(read.error().what);
        CHECK(read.error().kind == ssh::Kind::not_reached_onward);
        return server_ops::may_save_anyway(read.error(), false);
    };
    test::ProxyScript socks;
    socks.rep = 0x05;
    test::ProxyScript http;
    http.kind = proxy::Kind::http;
    http.answer = "HTTP/1.1 502 Bad Gateway\r\n\r\n";
    test::ProxyScript drops;
    drops.close_after = true; // ssh -D answers success before it has reached the server
    for (const auto& script : {socks, http, drops}) {
        const test::FakeProxy proxy(script);
        CHECK(may({.bind = "", .bind_from = "", .connect_timeout = std::nullopt, .proxy = proxy.proxy(), .jump = {}}) == Anyway::without_key);
    }
    const auto host = std::make_shared<test::FakeJumpHost>();
    host->refuse = "Channel open failure (connect failed)";
    const Jumps jumps(host);
    ssh::Target gate;
    gate.host = "gate.example";
    gate.user = "tester";
    CHECK(may({.bind = "", .bind_from = "", .connect_timeout = std::nullopt, .proxy = {},
               .jump = ssh::JumpRef(ssh::Jump{.name = "gate", .target = gate, .server = {}})}) == Anyway::without_key);
    // A proxy that turns grab down says nothing of the server.
    test::ProxyScript no;
    no.rep = 0x07;
    const test::FakeProxy proxy(no);
    const auto read = server_ops::read_host_keys(h.env(), "box.example", 22, {}, {.bind = "", .bind_from = "", .connect_timeout = std::nullopt, .proxy = proxy.proxy(), .jump = {}});
    REQUIRE_FALSE(read.has_value());
    CHECK(server_ops::may_save_anyway(read.error(), false) == Anyway::no);
}

TEST_CASE("try_login: Cancel ends it, and a seat is taken first and held for the whole of it") {
    Home h("grab-test-try-cancel");
    h.put(h.conf, old_section);
    h.fill();
    const auto before = h.files();
    test::OneShotServer silent("", test::Shot::silent);
    const auto s = at("127.0.0.1", silent.port);
    const auto keys = keys_for("127.0.0.1", silent.port);
    // Stopped while it waits for its seat: nothing is dialled.
    std::stop_source stop;
    const ssh::Watch watch{.stop = stop.get_token(), .trying = {}};
    const auto no_seat = server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys, watch,
                                               [](const std::stop_token&) -> std::expected<std::shared_ptr<void>, std::string> { return nullptr; });
    CHECK(no_seat.error_or("") == "cancelled");
    const auto refused_seat = server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys, watch,
                                                    [](const std::stop_token&) -> std::expected<std::shared_ptr<void>, std::string> { return util::fail("no seat"); });
    CHECK(refused_seat.error_or("") == "no seat");
    CHECK_FALSE(silent.accepted());
    // Stopped while a silent server is waited for, the seat held until then: the connection itself is given up, not
    // left to its own time (which its line in the log would say).
    const Logged logging(h);
    auto seat = std::make_shared<int>(0);
    const std::weak_ptr<int> held = seat;
    bool held_there = false;
    std::expected<server_ops::Tried, std::string> tried;
    {
        const std::jthread canceller([&] {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30); // should it never be dialled
            while (!silent.accepted() && std::chrono::steady_clock::now() < until) std::this_thread::yield();
            held_there = silent.accepted() && !held.expired();
            stop.request_stop();
        });
        tried = server_ops::try_login(h.env(), Save::add, s, "fake-typed", keys, watch,
                                      [&seat](const std::stop_token&) -> std::expected<std::shared_ptr<void>, std::string> { return std::exchange(seat, nullptr); });
    }
    CHECK(tried.error_or("") == "cancelled");
    CHECK(held_there);
    CHECK(held.expired());
    const auto logged = h.get(h.dir / "grab.log");
    CHECK_MESSAGE(logged.contains("\tdirectly\tcancelled"), logged);
    CHECK(h.files() == before);
}

TEST_CASE("try_login: through a proxy typed with its password, one connection and one login; a refused one is the proxy's (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-proxy-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Home h("grab-test-try-proxy");
    h.put(h.conf, old_section);
    h.fill();
    const Typed typed(serve);
    const auto before = h.files();
    int logins = 0;
    for (const auto kind : {proxy::Kind::socks5, proxy::Kind::http}) {
        CAPTURE(static_cast<int>(kind));
        test::ProxyScript script;
        script.kind = kind;
        script.user = "pu";
        script.password = "fake-proxy-pw";
        script.relay_port = typed.server.port;
        const test::FakeProxy proxy(script);
        auto s = typed.server;
        s.proxy = proxy.proxy("pu", "fake-proxy-pw");
        auto tried = server_ops::try_login(h.env(), Save::add, s, "fake-right-pw", typed.keys);
        REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
        CHECK_MESSAGE(tried->ok(), tried->result.grab_error);
        CHECK(tried->result.proxy.kind == kind);
        CHECK(tried->result.proxy.password.empty());
        CHECK(proxy.connections() == 1);
        CHECK(serve.password_attempts() == ++logins);
        s.proxy = proxy.proxy("pu", "fake-other-pw");
        tried = server_ops::try_login(h.env(), Save::add, s, "fake-right-pw", typed.keys);
        REQUIRE_MESSAGE(tried.has_value(), tried.error_or(""));
        CHECK_FALSE(tried->ok());
        CHECK(serve.password_attempts() == logins); // the server was never reached
        CHECK(h.files() == before);
    }
}

TEST_CASE("ssh login: known_hosts is read while another grab's save still has it open") {
    Home h("grab-test-try-kh-open");
    test::OneShotServer server("", test::Shot::hang_up);
    h.put(grab_known_hosts_path(), std::format("[127.0.0.1]:{} {}\n", server.port, known_ed25519));
    // As write_file_atomic has it for a moment after its rename: open with the right to delete it.
    const HANDLE writing = CreateFileW(grab_known_hosts_path().c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(writing != INVALID_HANDLE_VALUE);
    ssh::Target t;
    t.host = "127.0.0.1";
    t.port = server.port;
    t.user = "tester";
    t.password = "fake-typed";
    t.known_hosts = grab_known_hosts_path();
    try {
        (void)ssh::open_session(t, "box");
        FAIL("logged in");
    } catch (const ssh::Error& e) {
        CHECK_MESSAGE(e.problem.kind == ssh::Kind::closed_early, std::string(e.what())); // dialled: its key was found
    }
    CloseHandle(writing);
    CHECK(server.accepted());
}

TEST_CASE("ssh login: the keys an open brings are checked in place of known_hosts', for that open only (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-try-watch-serve", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    target.password = "fake-right-pw";
    const auto trusted = util::read_file(target.known_hosts).value_or("");
    REQUIRE_FALSE(trusted.empty());
    const auto kind_of = [&](const std::optional<std::string>& brought) -> std::optional<ssh::Kind> {
        try {
            (void)ssh::open_session(target, {}, ssh::Watch{.stop = {}, .trying = {}, .known_hosts = brought});
            return std::nullopt;
        } catch (const ssh::Error& e) {
            return e.problem.kind;
        }
    };
    // The file trusts it, what is brought doesn't: what is brought counts, and the other way round.
    CHECK(kind_of("") == ssh::Kind::host_key_untrusted);
    CHECK(kind_of(other_key(target.port, Case::fresh).lines.front() + "\n") == ssh::Kind::host_key_changed);
    CHECK_FALSE(kind_of(std::nullopt).has_value());
    target.known_hosts = serve.dir() / "none";
    CHECK(kind_of(std::nullopt) == ssh::Kind::host_key_untrusted);
    CHECK_FALSE(kind_of(trusted).has_value());
    CHECK_MESSAGE(serve.password_attempts() == 2, serve.log());
}
#endif
