// grab's logins against a real SSH server on this PC (ADD-SERVER.md 5.9, chunk 1a): the test rclone's
// `serve sftp` with a password or user keys, its login attempts counted from its log (-vv), and a
// fake SSH agent on a pipe of its own. A wrong password costs one failed login however many callers
// ask; a failure on this PC (the agent, a key file) is never kept. Skipped without
// build\<preset>\test-tools\rclone.exe or Windows' ssh-keygen. Nothing leaves 127.0.0.1.

#include "conn_budget.hpp"
#include "fetch.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "key_file.hpp"
#include "log.hpp"
#include "login_turn.hpp"
#include "refusal.hpp"
#include "server_ops.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_walk.hpp"
#include "ssh_words.hpp"
#include "test_tools.hpp"
#include "throwaway_key.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "fake_agent.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"
#include "scoped_env.hpp"

#include <processthreadsapi.h> // GetCurrentProcessId

using namespace grab;
namespace fs = std::filesystem;

namespace {

// Files the fake serves, for walks and downloads.
void serve_files(const test::SftpServe& serve, int count) {
    fs::create_directories(serve.served() / "folder" / "sub");
    for (int i = 0; i < count; ++i) {
        const fs::path where = serve.served() / "folder" / (i % 2 == 0 ? "" : "sub") / std::format("f{:02}.bin", i);
        REQUIRE(util::write_file_atomic(where, std::string(1000 + static_cast<std::size_t>(i), 'x')));
    }
}

// A pool on `target` as the programs make one (Pools::download_options), its logins counted.
struct Counted {
    std::shared_ptr<std::atomic<int>> logins = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<ssh::Pool> pool;
    explicit Counted(const ssh::Target& target, int limit = 4) {
        auto o = ssh::Pools::download_options(limit);
        o.idle_timer = false;
        pool = std::make_shared<ssh::Pool>([t = std::make_shared<const ssh::Target>(target), n = logins] {
            ++*n;
            return ssh::open_session(*t);
        }, o);
    }
};

// What an acquire threw (an ssh::Error), or nullopt when it gave a connection.
std::optional<ssh::Error> thrown(const std::function<std::optional<ssh::Pool::Lease>()>& acquire) {
    try {
        const auto lease = acquire();
        return std::nullopt;
    } catch (const ssh::Error& e) {
        return e;
    }
}

// What an acquire threw; the case fails when it gave a connection.
ssh::Error refusal_of(const std::function<std::optional<ssh::Pool::Lease>()>& acquire) {
    auto e = thrown(acquire);
    REQUIRE(e.has_value());
    if (!e) throw std::logic_error("no error"); // REQUIRE ended the case already
    return *e;
}

// The refusal `pool` remembers; the case fails without one.
ssh::Pool::Remembered kept_by(const ssh::Pool& pool) {
    auto kept = pool.remembered();
    REQUIRE(kept.has_value());
    if (!kept) throw std::logic_error("nothing remembered"); // REQUIRE ended the case already
    return *kept;
}

// A refused password (ADD-SERVER.md 5.6), after the server's name.
constexpr std::string_view didnt_accept = " didn't accept this user name and password";

fetch::Download download(const fs::path& target, std::shared_ptr<ssh::Pool> pool, int id, const std::string& path) {
    fetch::Download d;
    d.source = fetch::Source{.rclone_remote = "Fake", .path = path};
    d.server = "Fake";
    d.id = id;
    d.target = target;
    d.pool = std::move(pool);
    return d;
}

} // namespace

TEST_CASE("ssh login: a wrong password on a cold pool is one failed login: a walk's 8 workers, then 5 queued files (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-burst", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    serve_files(serve, 10);
    auto target = serve.target();
    target.password = "fake-wrong-pw";
    ssh::Pools pools;
    const auto pool = pools.get("Fake", target, 12); // as a program's pool: a cold one, budget 12
    // A folder download's walk (folder_job: min(budget, 8) workers), each worker asking for a login.
    const ssh::WalkOptions eight{.connections = 8,
                                 .folders = false,
                                 .max_depth = 0,
                                 .skip_hidden = false,
                                 .max_entries = sftp::max_listing,
                                 .max_bytes = sftp::max_listing_bytes,
                                 .in_flight = 32,
                                 .progress = {},
                                 .retry_refused = std::nullopt};
    const auto walked = ssh::walk(*pool, "folder", eight, {});
    REQUIRE_FALSE(walked);
    CHECK_MESSAGE(walked.error().contains(didnt_accept), walked.error());
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    // A queue of 5 files of the server, one after another, as the window's queue runs them.
    const fs::path dest = fs::temp_directory_path() / "grab-test-login-burst-dest";
    std::error_code ec;
    fs::remove_all(dest, ec);
    fs::create_directories(dest);
    fetch::Connections connections;
    connections.configure("Fake", 12);
    for (int i = 0; i < 5; ++i) {
        const auto name = std::format("f{:02}.bin", 2 * i);
        const auto r = fetch::run(download(dest / name, pool, i + 1, "folder/" + name), connections, {}, {});
        CHECK(r.outcome == fetch::Outcome::failed);
        CHECK_MESSAGE(r.error.contains(didnt_accept), r.error);
    }
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    fs::remove_all(dest, ec);
}

TEST_CASE("ssh login: a refused password is held for every caller with its time; a Test tries once more, Trust or a save logs in again (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-held", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto wrong = serve.target();
    wrong.password = "fake-wrong-pw";
    ssh::Pools pools;
    const auto pool = pools.get("Fake", wrong, 4);
    const auto before = std::chrono::system_clock::now();
    const auto first = refusal_of([&] { return pool->acquire(); });
    CHECK(first.kind == budget::Failure::fatal);
    CHECK(first.problem.stage == ssh::Stage::login);
    CHECK(first.problem.kind == ssh::Kind::password_refused);
    CHECK_FALSE(first.remembered);
    CHECK(std::string(first.what()) == std::format("Fake (tester@127.0.0.1:{}){}", wrong.port, didnt_accept));
    CHECK(first.problem.what == first.what());
    CHECK(first.problem.field == "secret");
    CHECK(first.problem.hint == "Check both; they are case-sensitive. Servers don't say which of the two is wrong. A server that "
                                "also asks for a second step looks the same: grab can't answer two-step logins. Edit Fake to "
                                "change them.");
    CHECK(serve.password_attempts() == 1);
    const auto kept = kept_by(*pool);
    CHECK(kept.at >= before);
    CHECK(kept.at <= std::chrono::system_clock::now());
    // Every caller gets it without logging in: downloads and Browse (acquire), previews and Play
    // (acquire_remembered), a command refused beside SFTP (acquire_new).
    for (const auto& again : {refusal_of([&] { return pool->acquire(); }), refusal_of([&] { return pool->acquire_remembered(); }),
                              refusal_of([&] { return pool->acquire_new(); })}) {
        CHECK(again.remembered);
        CHECK(again.problem.kind == ssh::Kind::password_refused);
        CHECK(std::string(again.what()) == first.what());
    }
    CHECK(serve.password_attempts() == 1);
    // A Test the person asked for tries once more; refused again, it is kept with the new time. It clears what
    // the program shares of that login first (server_ops::test_connection).
    ssh::forget_refusal(wrong);
    const auto tested = refusal_of([&] { return pool->acquire_new({}, ssh::interactive_retry, true); });
    CHECK_FALSE(tested.remembered);
    CHECK(serve.password_attempts() == 2);
    CHECK(kept_by(*pool).at >= kept.at);
    // Trust, or a save of the same login: the next caller logs in again.
    pools.forget_login_failure("Fake");
    CHECK_FALSE(pool->remembered());
    CHECK(thrown([&] { return pool->acquire(); }));
    CHECK(serve.password_attempts() == 3);
    // What the window asks before it lists again by itself: refused, and by what, until a click.
    const auto said = pools.refused("Fake");
    REQUIRE(said.has_value());
    if (said) CHECK(refusal::cause(*said) == "login");
    pools.try_again("Fake");
    CHECK_FALSE(pools.refused("Fake"));
    CHECK(serve.password_attempts() == 3); // the click itself makes no login
    // A save with the right password is another login: a pool of its own, which logs in.
    auto right = serve.target();
    right.password = "fake-right-pw";
    const auto fixed = pools.get("Fake", right, 4);
    CHECK(fixed != pool);
    CHECK_FALSE(fixed->remembered());
    CHECK_FALSE(thrown([&] { return fixed->acquire(); }));
    CHECK(serve.password_attempts() == 4);
}

TEST_CASE("ssh login: a key file that can't be read isn't held: the next acquire logs in once it can (rclone serve sftp)") {
    const auto keygen = test::ssh_keygen();
    const fs::path keys = fs::temp_directory_path() / "grab-test-login-keyfile-keys";
    std::error_code ec;
    fs::remove_all(keys, ec);
    fs::create_directories(keys);
    if (keygen) test::make_key(*keygen, keys / "user", {"-t", "ed25519"}, "");
    const test::SftpServe serve("grab-test-login-keyfile",
                                {.user = "tester", .password = {}, .authorized = util::read_file(keys / "user.pub").value_or("")});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        fs::remove_all(keys, ec);
        return;
    }
    auto target = serve.target();
    target.key_file = keys / "later";
    Counted c(target);
    const auto unreadable = refusal_of([&] { return c.pool->acquire(); });
    CHECK(unreadable.problem.stage == ssh::Stage::this_pc);
    CHECK(unreadable.problem.kind == ssh::Kind::key_unreadable);
    CHECK_FALSE(c.pool->remembered());
    CHECK(serve.key_attempts() == 0); // nothing reached the server's login
    // Previews and Play don't keep it either.
    CHECK(thrown([&] { return c.pool->acquire_remembered(); }));
    CHECK(*c.logins == 2);
    fs::copy_file(keys / "user", keys / "later");
    CHECK_FALSE(thrown([&] { return c.pool->acquire(); }));
    CHECK(*c.logins == 3);
    c.pool.reset();
    fs::remove_all(keys, ec);
}

TEST_CASE("ssh login: a wrong passphrase for an encrypted PEM key is this PC's, never held, and nothing is connected for it (rclone serve sftp)") {
    const auto keygen = test::ssh_keygen();
    const fs::path keys = fs::temp_directory_path() / "grab-test-login-passphrase-keys";
    std::error_code ec;
    fs::remove_all(keys, ec);
    fs::create_directories(keys);
    if (keygen) test::make_key(*keygen, keys / "user", {"-t", "ecdsa", "-m", "PEM"}, "fake-phrase-1");
    const test::SftpServe serve("grab-test-login-passphrase",
                                {.user = "tester", .password = {}, .authorized = util::read_file(keys / "user.pub").value_or("")});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        fs::remove_all(keys, ec);
        return;
    }
    auto target = serve.target();
    target.key_file = keys / "user";
    target.key_passphrase = "fake-wrong-phrase";
    Counted c(target);
    const auto wrong = refusal_of([&] { return c.pool->acquire(); });
    CHECK(wrong.problem.stage == ssh::Stage::this_pc);
    CHECK(wrong.problem.kind == ssh::Kind::passphrase_wrong);
    CHECK(std::string(wrong.what()) == "this passphrase doesn't open the key");
    CHECK_FALSE(wrong.remembered);
    CHECK_FALSE(c.pool->remembered());
    // Previews and Play don't keep it either: each logs in again.
    CHECK(thrown([&] { return c.pool->acquire_remembered(); }));
    CHECK(thrown([&] { return c.pool->acquire_remembered(); }));
    CHECK(*c.logins == 3);
    c.pool.reset();
    CHECK(serve.key_attempts() == 0);
    target.key_passphrase = "fake-phrase-1";
    Counted right(target);
    CHECK_FALSE(thrown([&] { return right.pool->acquire(); }));
    CHECK(serve.key_attempts() > 0);
    fs::remove_all(keys, ec);
}

TEST_CASE("ssh login: an agent that can't be reached, holds no keys or won't sign isn't held; one whose keys are refused is (fake agent, rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::Ed25519Key known;
    const test::Ed25519Key unknown;
    const test::SftpServe serve("grab-test-login-agent", {.user = "tester", .password = {}, .authorized = known.authorized_line()});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    target.agent = true;
    Counted c(target);
    const auto failed = [&](ssh::Kind kind, ssh::Stage stage) {
        const auto e = refusal_of([&] { return c.pool->acquire(); });
        CHECK(e.problem.stage == stage);
        CHECK(e.problem.kind == kind);
        CHECK_FALSE(e.remembered);
        return e;
    };
    {
        // No agent at all: a pipe name nobody serves (never this PC's own agent).
        const test::AgentSock none(std::format(R"(\\.\pipe\grab-test-no-agent-{})", GetCurrentProcessId()));
        (void)failed(ssh::Kind::agent_unreachable, ssh::Stage::this_pc);
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 1);
    }
    {
        const test::FakeAgent empty(nullptr);
        const test::AgentSock sock(empty.pipe());
        (void)failed(ssh::Kind::agent_empty, ssh::Stage::this_pc);
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 2);
        CHECK(serve.key_attempts() == 0);
    }
    {
        // The server takes the key and asks for its signature; the agent declines (locked, denied).
        const test::FakeAgent declines(&known, false);
        const test::AgentSock sock(declines.pipe());
        const auto e = failed(ssh::Kind::agent_wont_sign, ssh::Stage::this_pc);
        CHECK(std::string(e.what()) ==
              "ssh-agent didn't sign with the key grab-test-agent: it may be locked or waiting for your approval");
        CHECK(e.problem.hint == "Unlock it or approve the request, then try again. Nothing was refused by the server.");
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 3);
        CHECK(declines.signatures() == 0);
    }
    {
        // The server said no to another of its keys first: then nothing is said of what it refused.
        Counted two(target);
        const test::FakeAgent declines({{.key = &unknown}, {.key = &known}}, test::FakeAgent::How::declines);
        const test::AgentSock sock(declines.pipe());
        const auto e = refusal_of([&] { return two.pool->acquire(); });
        CHECK(e.problem.kind == ssh::Kind::agent_wont_sign);
        CHECK(e.problem.hint == "Unlock it or approve the request, then try again.");
        CHECK_FALSE(two.pool->remembered());
    }
    {
        // Reachable, with the key the server knows: the next acquire logs in.
        const test::FakeAgent agent(&known);
        const test::AgentSock sock(agent.pipe());
        CHECK_FALSE(thrown([&] { return c.pool->acquire(); }));
        CHECK(*c.logins == 4);
        CHECK(agent.signatures() == 1);
    }
    {
        // An agent whose only key the server refuses: the server counted it, so it is held.
        Counted refused(target);
        const test::FakeAgent other(&unknown);
        const test::AgentSock sock(other.pipe());
        const auto e = refusal_of([&] { return refused.pool->acquire(); });
        CHECK(e.problem.stage == ssh::Stage::login);
        CHECK(e.problem.kind == ssh::Kind::agent_keys_refused);
        CHECK(std::string(e.what()) == "127.0.0.1 didn't accept ssh-agent's only key, grab-test-agent, for tester");
        CHECK(e.problem.hint == "Add the key the server knows with ssh-add, or put the public half of this one in "
                                "~/.ssh/authorized_keys for that user on the server.");
        CHECK(refused.pool->remembered());
        CHECK(refusal_of([&] { return refused.pool->acquire(); }).remembered);
        CHECK(*refused.logins == 1);
    }
}

TEST_CASE("ssh login: a server that ends the login after too many keys: its words, what to do, and nothing more tried on it (fake agent, rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const std::vector<test::Ed25519Key> made(9); // it ends the login at the 6th
    const test::Ed25519Key known;
    const test::SftpServe serve("grab-test-login-nine",
                                {.user = "tester", .password = "fake-right-pw", .authorized = known.authorized_line()});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    std::vector<test::Held> held;
    for (const auto& key : made) held.push_back({.key = &key, .comment = std::format("key {}", held.size() + 1)});
    const test::FakeAgent agent(held);
    const test::AgentSock sock(agent.pipe());
    auto target = serve.target();
    target.agent = true;
    target.password = "fake-right-pw"; // after the agent's keys: the login has ended by then
    Counted c(target);
    const auto e = refusal_of([&] { return c.pool->acquire(); });
    CHECK(e.problem.kind == ssh::Kind::too_many_tries);
    CHECK_MESSAGE(std::string(e.what()) == "127.0.0.1 ended the login after too many tries (\"too many authentication failures\")", e.what());
    CHECK(e.problem.hint == "ssh-agent holds 9 keys, and the server counts each one it is offered. Name the right one in grab.conf, "
                            "as agent_key = SHA256:... (`ssh-add -l` lists them).");
    CHECK_MESSAGE(e.problem.detail.ends_with("; disconnect 2: too many authentication failures"), e.problem.detail);
    CHECK_MESSAGE(serve.key_attempts() == 6, serve.log());
    CHECK(serve.password_attempts() == 0);
    // Nothing was tried after its end: no other key (the end may be read only as the 7th is offered), no password.
    REQUIRE(e.login);
    CHECK(e.login->ways.size() == 1);
    CHECK(e.login->ways.front().offered <= 7);
    CHECK(refusal_of([&] { return c.pool->acquire(); }).remembered);
    CHECK(*c.logins == 1);
    // As the hint says: one key named, and the server doesn't know it either.
    target.password.clear();
    target.agent_key = ssh::fingerprint(made[6].blob());
    Counted named(target);
    const auto one = refusal_of([&] { return named.pool->acquire(); });
    CHECK(one.problem.kind == ssh::Kind::agent_keys_refused);
    CHECK(std::string(one.what()) == "127.0.0.1 didn't accept ssh-agent's key key 7 for tester");
    CHECK(one.problem.hint.starts_with("Only this key was offered, the one the server's agent_key names."));
    CHECK(serve.key_attempts() == 7);
}

TEST_CASE("ssh login: a server that asks for nothing is logged in to without the password, said so in the log (rclone serve sftp)") {
    const test::SftpServe open("grab-test-login-no-auth", {.user = "tester", .password = {}, .authorized = {}, .no_auth = true});
    if (!open.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    struct Off {
        log::Settings before = log::settings();
        ~Off() { log::configure(before, {}); }
    } const off;
    log::configure({.on = true, .file = open.dir() / "grab.log", .keep = 1}, open.dir() / "grab.conf");
    auto target = open.target();
    target.password = "fake-pw";
    const auto session = ssh::open_session(target, "Open");
    REQUIRE(session->connection() != nullptr);
    CHECK(session->connection()->without_password());
    CHECK_MESSAGE(open.password_attempts() == 0, open.log());
    const std::string log = util::read_file(open.dir() / "grab.log").value_or("");
    CHECK_MESSAGE(log.contains("ok without a password (the server asks for none) in "), log);
    CHECK_FALSE(log.contains("fake-pw"));
}

TEST_CASE("ssh login: a password with spaces at its ends and other letters works; refused, only its spaces are told (rclone serve sftp)") {
    const std::string odd = " p\"w\u10D0 %x&\u00E9 ";
    const test::SftpServe serve("grab-test-login-odd", {.user = "tester", .password = odd, .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    target.password = odd;
    {
        const Counted right(target);
        CHECK_FALSE(thrown([&] { return right.pool->acquire(); }));
    }
    target.password = "fake-odd-pw ";
    const auto e = refusal_of([&] { return Counted(target).pool->acquire(); });
    CHECK(e.problem.hint.contains(" The password you typed ends with a space. "));
    CHECK_FALSE((std::string(e.what()) + e.problem.hint + e.problem.detail).contains("fake-odd"));
}

TEST_CASE("ssh login: a login refused on one path isn't made on another, and grab.log has it once; a changed host key names what shows it (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-once", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    struct Off {
        log::Settings before = log::settings();
        ~Off() { log::configure(before, {}); }
    } const off;
    log::configure({.on = true, .file = serve.dir() / "grab.log", .keep = 1}, serve.dir() / "grab.conf");
    auto target = serve.target();
    target.password = "fake-wrong-pw";
    std::optional<std::chrono::system_clock::time_point> at;
    for (int i = 0; i < 3; ++i) { // three pools: a queue's, a Test's, another one after an Edit of something else
        ssh::Pools pools;
        const auto e = refusal_of([&] { return pools.get("Fake", target, 4)->acquire(); });
        CHECK(e.remembered == (i > 0));
        CHECK(std::string(e.what()) == std::format("Fake (tester@127.0.0.1:{}){}", target.port, didnt_accept));
        if (at) CHECK(e.refused_at == at);
        at = e.refused_at;
    }
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    CHECK(test::count_lines(serve.dir() / "grab.log", "\tlogin\tFake\t") == 1);
    // Another key than the pinned one.
    REQUIRE(util::write_file_atomic(serve.dir() / "known_hosts",
                                    std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq\n",
                                                target.port)));
    target.password = "fake-right-pw";
    ssh::Pools pools;
    const auto e = refusal_of([&] { return pools.get("Fake", target, 4)->acquire(); });
    CHECK(e.problem.kind == ssh::Kind::host_key_changed);
    CHECK(std::string(e.what()) ==
          std::format("Fake (tester@127.0.0.1:{})'s host key has changed: grab won't log in until you trust it again", target.port));
    CHECK(e.problem.hint == "Check it with Host key… on its card in Settings, or `grab server trust Fake`.");
    CHECK(serve.password_attempts() == 1); // nothing sent to it
}

TEST_CASE("ssh login: once the key at an address is settled, the servers stopped at it go on, and no login stopped by anything else (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-key-settled", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    using Names = std::vector<std::string>;
    const auto known_hosts = serve.dir() / "known_hosts";
    const std::string right = util::read_file(known_hosts).value_or("");
    auto target = serve.target();
    ssh::Pools pools;
    // Mistyped is refused its password while the key is the trusted one; then the key changes for the others.
    target.password = "fake-wrong-pw";
    CHECK(refusal_of([&] { return pools.get("Mistyped", target, 2)->acquire(); }).problem.kind == ssh::Kind::password_refused);
    REQUIRE(util::write_file_atomic(known_hosts, std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe\n",
                                                             target.port)));
    target.password = "fake-right-pw";
    const auto box = pools.get("Box", target, 2);
    CHECK(refusal_of([&] { return box->acquire(); }).problem.kind == ssh::Kind::host_key_changed);
    REQUIRE(util::write_file_atomic(known_hosts, right));
    CHECK(refusal_of([&] { return box->acquire(); }).remembered);
    CHECK(pools.stopped_by_key("127.0.0.1", target.port) == Names{"Box"});
    CHECK(pools.refused("Box").has_value()); // asked only
    // The key of another address has nothing to do with it.
    CHECK(pools.key_settled("127.0.0.1", target.port + 1).empty());
    CHECK(pools.key_settled("localhost", target.port).empty());
    CHECK(pools.refused("Box").has_value());
    CHECK(pools.key_settled("127.0.0.1", target.port) == Names{"Box"});
    CHECK_FALSE(pools.refused("Box"));
    CHECK_FALSE(thrown([&] { return box->acquire(); }));
    CHECK(pools.refused("Mistyped").has_value());
}

TEST_CASE("ssh login: a connection that meets another host key puts it on record with no password sent, and one whose key matches ends that (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-key-record", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    const auto known_hosts = serve.dir() / "known_hosts";
    const std::string right = util::read_file(known_hosts).value_or("");
    auto target = serve.target();
    target.password = "fake-right-pw";
    const std::string other =
        std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe\n", target.port);
    REQUIRE(util::write_file_atomic(known_hosts, other));
    CHECK_FALSE(key_check::changed("127.0.0.1", target.port, other));
    CHECK(refusal_of([&] { return Counted(target).pool->acquire(); }).problem.kind == ssh::Kind::host_key_changed);
    CHECK(key_check::changed("127.0.0.1", target.port, other));
    CHECK_FALSE(key_check::changed("127.0.0.1", target.port, right)); // the key it showed, once that is trusted
    CHECK(serve.password_attempts() == 0);
    REQUIRE(util::write_file_atomic(known_hosts, right));
    const Counted again(target);
    CHECK_FALSE(thrown([&] { return again.pool->acquire(); }));
    CHECK_FALSE(key_check::changed("127.0.0.1", target.port, other));
}

TEST_CASE("ssh login: a server's keys read for Trust are new, the same or changed beside its pins; a changed one is logged with both fingerprints (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-key-read", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    struct Off {
        log::Settings before = log::settings();
        ~Off() { log::configure(before, {}); }
    } const off;
    const auto log_file = serve.dir() / "grab.log";
    log::configure({.on = true, .file = log_file, .keep = 1}, serve.dir() / "grab.conf");
    const int port = serve.target().port;
    const std::string pinned = util::read_file(serve.dir() / "known_hosts").value_or("");
    const std::string old = std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe\n", port);
    REQUIRE(util::write_file_atomic(serve.dir() / "grab.conf",
                                    std::format("[grab]\n\n[Fake]\nhost = 127.0.0.1\nport = {}\nuser = tester\nauth = agent\n", port)));
    auto env = server_ops::load_env(serve.dir() / "grab.conf");
    REQUIRE_MESSAGE(env.has_value(), env.error_or(""));
    env->known_hosts = serve.dir() / "known_hosts";
    const auto read = [&](const std::string& known) {
        REQUIRE(util::write_file_atomic(env->known_hosts, known));
        auto r = server_ops::read_host_keys(*env, "127.0.0.1", port);
        REQUIRE_MESSAGE(r.has_value(), r.error_or(ssh::Problem{}).what);
        CHECK(r->keys.as == r->check.is);
        CHECK(r->servers == std::vector<std::string>{"Fake"});
        CHECK(util::read_file(env->known_hosts).value_or("") == known); // reading changes nothing
        return std::move(*r);
    };
    CHECK(read("").check.is == key_check::Case::fresh);
    CHECK_FALSE(key_check::changed("127.0.0.1", port, old));
    const auto changed = read(old);
    CHECK(changed.check.is == key_check::Case::changed);
    CHECK(key_check::changed("127.0.0.1", port, old));
    REQUIRE(changed.check.shown.size() == 1);
    const std::string logged = util::read_file(log_file).value_or("");
    CHECK(logged.contains(std::format("\tserver\thost key changed\t127.0.0.1:{}\ttrusted ED25519 SHA256:ywO1vGcuyWrau4ru/uJwsZ9LRq+tgqE10Pd8d0IsAU4\t"
                                      "now ED25519 {}", port, changed.check.shown[0].fingerprint)));
    // The trusted key is back (or another grab trusted this one): the record ends with it.
    CHECK(read(pinned).check.is == key_check::Case::same);
    CHECK_FALSE(key_check::changed("127.0.0.1", port, old));
    CHECK(serve.password_attempts() + serve.key_attempts() == 0);
}

TEST_CASE("ssh login: a refused key file names the key and where its public half goes (rclone serve sftp)") {
    const auto keygen = test::ssh_keygen();
    const test::SftpServe serve("grab-test-login-key-refused", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here() || !keygen) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    test::make_key(*keygen, serve.dir() / "id_other", {"-t", "ed25519"}, "");
    // Its authorized_keys is empty.
    auto target = serve.target();
    target.key_file = serve.dir() / "id_other";
    const auto e = refusal_of([&] { return Counted(target).pool->acquire(); });
    CHECK(e.problem.kind == ssh::Kind::key_refused);
    CHECK(e.problem.field == "keyFile");
    CHECK(std::string(e.what()) == "127.0.0.1 didn't accept the key id_other for tester");
    CHECK(e.problem.hint == "Its public half (id_other.pub) must be in ~/.ssh/authorized_keys for that user on the server.");
}

TEST_CASE("ssh login: with several ways, what the server counted decides: no agent and a refused password are held as the password (rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::SftpServe serve("grab-test-login-ways", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    target.agent = true; // tried first: nothing reached the server for it
    target.password = "fake-wrong-pw";
    const test::AgentSock none(std::format(R"(\\.\pipe\grab-test-no-agent-{})", GetCurrentProcessId()));
    Counted c(target);
    const auto e = refusal_of([&] { return c.pool->acquire(); });
    CHECK(e.problem.stage == ssh::Stage::login);
    CHECK(e.problem.kind == ssh::Kind::password_refused);
    CHECK(std::string(e.what()) ==
          std::format("127.0.0.1{}; on this PC: grab can't reach an SSH agent on this PC", didnt_accept));
    CHECK(e.problem.field == "secret");
    CHECK(refusal_of([&] { return c.pool->acquire(); }).remembered);
    CHECK(*c.logins == 1);
    CHECK(serve.password_attempts() == 1);
}

// ---- before connecting (chunk 1b) ---------------------------------------------------------------------

namespace {

// A server that takes a connection and hangs up, pinned: whether anything connected to it at all.
struct Listening {
    explicit Listening(const std::string& name) : dir(fs::temp_directory_path() / name) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
        // Any ed25519 key: the connection ends before one is compared.
        REQUIRE(util::write_file_atomic(
            dir / "known_hosts",
            std::format("[127.0.0.1]:{} ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq\n",
                        server.port)));
    }
    ~Listening() {
        try {
            std::error_code ec;
            fs::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("a test folder wasn't removed\n", stderr);
        }
    }
    Listening(const Listening&) = delete;
    Listening& operator=(const Listening&) = delete;
    Listening(Listening&&) = delete;
    Listening& operator=(Listening&&) = delete;
    // Its address, user and pin; no way to log in yet.
    [[nodiscard]] ssh::Target target() const {
        ssh::Target t;
        t.host = "127.0.0.1";
        t.port = server.port;
        t.user = "tester";
        t.known_hosts = dir / "known_hosts";
        t.connect_timeout = std::chrono::seconds(10);
        t.timeout = std::chrono::seconds(10);
        return t;
    }
    test::OneShotServer server{"", test::Shot::hang_up};
    fs::path dir;
};

// A pipe name nobody serves (never this PC's own agent).
std::string no_agent() { return std::format(R"(\\.\pipe\grab-test-no-agent-{})", GetCurrentProcessId()); }

constexpr const char* unreachable_words = "grab can't reach an SSH agent on this PC";
constexpr const char* none_words = "ssh-agent holds no keys";

} // namespace

TEST_CASE("ssh login: with no login way that can work on this PC nothing is connected, however often it is asked, and it is said as this PC's") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    using K = ssh::Kind;
    const Listening there("grab-test-login-nothing-dialled");
    // A queue of 20 files, say: each asks the server's pool for a connection.
    const auto twenty = [&](const ssh::Target& target, K kind, const std::string& words) {
        CAPTURE(words);
        Counted c(target);
        for (int i = 0; i < 20; ++i) {
            const auto e = refusal_of([&] { return c.pool->acquire(); });
            CHECK(e.kind == budget::Failure::fatal);
            CHECK(e.step == ssh::LoginStep::login);
            CHECK(e.problem.stage == ssh::Stage::this_pc);
            CHECK(e.problem.kind == kind);
            CHECK(e.problem.what == words);
            if (kind == K::agent_unreachable || kind == K::agent_empty) CHECK(e.problem.detail.contains("grab-test-"));
            CHECK_FALSE(e.remembered); // never held: the next one looks again
            CHECK(std::string(e.what()) == words);
            REQUIRE_FALSE(there.server.accepted()); // it takes one connection: another would wait for good
        }
        CHECK(*c.logins == 20);
    };
    auto agent = there.target();
    agent.agent = true;
    auto file = there.target();
    file.key_file = there.dir / "gone";
    const std::string gone =
        std::format("grab can't read {}: {}", util::path_to_utf8(file.key_file), key_file::look(file.key_file, "").reason);
    {
        const test::AgentSock none(no_agent());
        twenty(agent, K::agent_unreachable, unreachable_words);
        auto both = agent;
        both.key_file = file.key_file;
        twenty(both, K::agent_unreachable, std::string(unreachable_words) + "; " + gone);
    }
    {
        const test::FakeAgent empty(nullptr);
        const test::AgentSock sock(empty.pipe());
        twenty(agent, K::agent_empty, none_words);
        CHECK(empty.lists() == 20);
    }
    twenty(file, K::key_unreadable, gone);
    twenty(there.target(), K::no_secret, "there is no agent, key or password to log in with");
    // A key file of each kind that can't log in.
    const auto with = [&](std::string_view text, const std::string& passphrase = {}) {
        file.key_file = there.dir / "key";
        file.key_passphrase = passphrase;
        REQUIRE(util::write_file_atomic(file.key_file, text));
        return file;
    };
    twenty(with("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB6Bsa4oXG6xHsftTM6N3ppyaddx/DT22OmQ7A6jE8Tq me@pc\n"), K::key_public,
           "this is a public key (.pub): choose the private key");
    twenty(with("PuTTY-User-Key-File-3: ssh-ed25519\r\nEncryption: none\r\n"), K::key_unusable,
           "this file isn't a private key grab can read");
    if (const auto keygen = test::ssh_keygen()) {
        // One protected as ssh-keygen does it, each look at it costing its bcrypt rounds.
        test::make_key(*keygen, there.dir / "locked", {"-t", "ed25519"}, "fake-phrase-1");
        file.key_file = there.dir / "locked";
        for (const std::string passphrase : {"", "fake-wrong-phrase"}) {
            file.key_passphrase = passphrase;
            const auto e = refusal_of([&] { return Counted(file).pool->acquire(); });
            CHECK(e.problem.kind == (passphrase.empty() ? K::passphrase_needed : K::passphrase_wrong));
            CHECK(std::string(e.what()) == (passphrase.empty() ? "this key is protected by a passphrase: enter it"
                                                               : "this passphrase doesn't open the key"));
            CHECK_FALSE(e.problem.hint.contains("fake-"));
            CHECK_FALSE(e.problem.detail.contains("fake-"));
        }
        CHECK_FALSE(there.server.accepted());
    }
    // And the one kept in grab's store.
    auto stored = there.target();
    stored.key_pem = "-----BEGIN OPENSSH PRIVATE KEY-----\nFAKEKEYBYTES\n-----END OPENSSH PRIVATE KEY-----\n";
    twenty(stored, K::key_unusable, "the key kept in grab's store isn't a private key grab can read");
}

TEST_CASE("ssh login: another login way that can work is tried: a password or a key file beside an agent that isn't there connects") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::AgentSock none(no_agent());
    for (const bool password : {true, false}) {
        CAPTURE(password);
        const Listening there("grab-test-login-other-way");
        auto target = there.target();
        target.agent = true;
        if (password) {
            target.password = "fake-pw";
        } else {
            target.key_file = there.dir / "id";
            REQUIRE(util::write_file_atomic(target.key_file, test::throwaway_key()));
        }
        const auto e = thrown([&] {
            Counted c(target);
            return c.pool->acquire();
        });
        REQUIRE(e.has_value());
        if (e) CHECK(e->problem.stage != ssh::Stage::this_pc); // the server hung up: its own failure
        CHECK(there.server.accepted());
    }
}

TEST_CASE("ssh login: the agent's keys are listed once a connection, and it isn't kept open while the server is reached (fake agent, rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::Ed25519Key known;
    const test::SftpServe serve("grab-test-login-list-once",
                                {.user = "tester", .password = "fake-right-pw", .authorized = known.authorized_line()});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    const test::FakeAgent agent(&known);
    const test::AgentSock sock(agent.pipe());
    auto target = serve.target();
    target.agent = true;
    {
        Counted c(target);
        CHECK_FALSE(thrown([&] { return c.pool->acquire(); }));
        CHECK(agent.lists() == 1);
        CHECK(agent.signatures() == 1);
        CHECK(agent.clients() == 2); // to list, then to sign: let go of in between
    }
    // With a password beside it the agent is asked at the login only, once too.
    target.password = "fake-right-pw";
    Counted c(target);
    CHECK_FALSE(thrown([&] { return c.pool->acquire(); }));
    CHECK(agent.lists() == 2);
    CHECK(agent.signatures() == 2);
    // A server that doesn't log in with ssh-agent never asks it: a key manager may raise its unlock prompt.
    const int clients = agent.clients();
    target.agent = false;
    {
        const Counted by_password(target);
        CHECK_FALSE(thrown([&] { return by_password.pool->acquire(); }));
    }
    target.password.clear();
    target.key_file = serve.dir() / "not known";
    REQUIRE(util::write_file_atomic(target.key_file, test::throwaway_key()));
    {
        const Counted by_key(target); // the server doesn't know this key: it is offered all the same
        CHECK(thrown([&] { return by_key.pool->acquire(); }));
    }
    CHECK(agent.clients() == clients);
    CHECK(agent.lists() == 2);
}

TEST_CASE("ssh login: through a jump host nothing is asked of it when the server's own login can't work here, nor connected when the jump host's can't") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::AgentSock none(no_agent());
    const Listening bastion("grab-test-login-bastion");
    const Listening behind("grab-test-login-behind");
    auto jump_login = bastion.target();
    auto server = behind.target();
    const auto refused = [&](const ssh::Target& t) { return refusal_of([&] { return Counted(t).pool->acquire(); }); };
    // The server's: the jump host's login (a password) would work, and isn't tried for it.
    jump_login.password = "fake-pw";
    server.agent = true;
    server.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jump_login, .server = "Box"});
    const int before = jump::logins_tried();
    const auto own = refused(server);
    CHECK(own.problem.stage == ssh::Stage::this_pc);
    CHECK(own.problem.kind == ssh::Kind::agent_unreachable);
    CHECK(std::string(own.what()) == unreachable_words);
    CHECK(jump::logins_tried() == before);
    // The jump host's: said as its own, nothing connected to it, and never kept.
    jump_login.password.clear();
    jump_login.agent = true;
    server.agent = false;
    server.password = "fake-pw";
    server.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jump_login, .server = "Box"});
    for (int i = 0; i < 2; ++i) {
        // The one before is over: a request beside it would get its outcome, not a login of its own.
        const auto over = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (jump::running() > 0 && std::chrono::steady_clock::now() < over) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto its = refused(server);
        CHECK(its.problem.stage == ssh::Stage::this_pc);
        CHECK(its.problem.kind == ssh::Kind::agent_unreachable);
        CHECK(its.problem.field == "jump");
        CHECK(std::string(its.what()) == "the jump host Main: grab can't reach an SSH agent on this PC");
        CHECK_FALSE(its.remembered);
    }
    // Its key is locked and no passphrase is saved: its own Edit is named, never that of the server behind it.
    jump_login.agent = false;
    jump_login.key_file = bastion.dir / "id";
    REQUIRE(util::write_file_atomic(jump_login.key_file, test::locked_pem_key("fake-phrase")));
    server.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = jump_login, .server = "Box"});
    const auto locked = refused(server);
    CHECK(locked.problem.kind == ssh::Kind::passphrase_needed);
    CHECK(std::string(locked.what()) == "the jump host Main: this key is protected by a passphrase: enter it");
    CHECK(locked.problem.hint == "Edit Main and enter the key's passphrase.");
    CHECK(jump::logins_tried() == before + 3);
    CHECK_FALSE(jump::kept_failure(jump_login));
    CHECK_FALSE(bastion.server.accepted());
    CHECK_FALSE(behind.server.accepted());
    jump::stop_all();
}

TEST_CASE("ssh login: a jump host's wrong password is one refused login in all, its own pool's and three servers' behind it, and one more a click (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-shared", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    const Listening behind("grab-test-login-shared-behind"); // reached by none of them
    auto main = serve.target();
    main.password = "fake-wrong-pw";
    ssh::Pools pools;
    std::vector<std::shared_ptr<ssh::Pool>> all{pools.get("Main", main, 4)};
    for (const char* name : {"Box", "Lab", "Nas"}) {
        auto t = behind.target();
        t.password = "fake-pw";
        t.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = main, .server = name});
        all.push_back(pools.get(name, t, 4));
    }
    // All four at once, three callers each, as a queue, Browse and previews ask.
    const auto everyone = [&] {
        std::vector<std::string> said(all.size());
        std::vector<std::jthread> callers;
        for (std::size_t i = 0; i < all.size(); ++i) {
            for (int n = 0; n < 3; ++n) {
                callers.emplace_back([&, i, n] {
                    const auto e = thrown([&] { return all[i]->acquire(); });
                    if (n == 0) said[i] = e ? e->what() : "connected";
                });
            }
        }
        callers.clear();
        return said;
    };
    const std::string own = std::format("Main (tester@127.0.0.1:{}){}", main.port, didnt_accept);
    const std::string through = std::format("the jump host Main: 127.0.0.1{}", didnt_accept);
    const std::vector<std::string> expected{own, through, through, through};
    CHECK(everyone() == expected);
    CHECK_MESSAGE(serve.password_attempts() == 1, serve.log());
    CHECK(everyone() == expected);
    CHECK(serve.password_attempts() == 1);
    // A click on a server behind it, and one on the jump host itself: one login more each, for all.
    int logins = 1;
    for (const char* clicked : {"Box", "Main", "Nas"}) {
        CAPTURE(clicked);
        pools.try_again(clicked);
        CHECK(everyone() == expected);
        CHECK_MESSAGE(serve.password_attempts() == ++logins, serve.log());
    }
    CHECK_FALSE(behind.server.accepted());
    jump::stop_all();
}

TEST_CASE("ssh login: ssh-agent offers every key, or only the one beside key_file or of agent_key (fake agent, rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    // Seven keys, the server's the last: a server ends a login after six refused (OpenSSH's MaxAuthTries).
    const std::vector<test::Ed25519Key> made(7);
    const auto& known = made.back();
    const test::SftpServe serve("grab-test-login-offer", {.user = "tester", .password = {}, .authorized = known.authorized_line()});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    struct Off {
        log::Settings before = log::settings();
        ~Off() { log::configure(before, {}); }
    } const off;
    log::configure({.on = true, .file = serve.dir() / "grab.log", .keep = 1}, serve.dir() / "grab.conf");
    const auto noted = [&] { return test::count_lines(serve.dir() / "grab.log", "are offered"); };
    const auto held = [](std::initializer_list<const test::Ed25519Key*> keys) {
        std::vector<test::Held> out;
        for (const auto* key : keys) out.push_back({.key = key});
        return out;
    };
    auto target = serve.target();
    target.agent = true;
    const auto offered = [&](const ssh::Target& t, bool works) {
        const int before = serve.key_attempts();
        const Counted c(t);
        CHECK(thrown([&] { return c.pool->acquire(); }).has_value() != works);
        return serve.key_attempts() - before;
    };
    REQUIRE(util::write_file_atomic(serve.dir() / "id.pub", known.authorized_line()));
    auto by_file = target;
    by_file.agent_key_file = serve.dir() / "id"; // the private half isn't there, and isn't needed
    auto by_print = target;
    by_print.agent_key = ssh::fingerprint(known.blob());
    {
        const test::FakeAgent three(held({&made[0], &made[1], &known}));
        const test::AgentSock sock(three.pipe());
        const int every = offered(target, true);
        const int one = offered(by_file, true);
        CHECK_MESSAGE(every == one + 2, serve.log());
        CHECK(offered(by_print, true) == one);
        CHECK(noted() == 0);
        CHECK(three.lists() == 3);
        // A key file the agent doesn't hold: all of them, as without it, and one line says so.
        REQUIRE(util::write_file_atomic(serve.dir() / "id.pub", made[4].authorized_line()));
        CHECK(offered(by_file, true) == every);
        CHECK(noted() == 1);
        REQUIRE(util::write_file_atomic(serve.dir() / "id.pub", known.authorized_line()));
    }
    {
        std::vector<test::Held> all;
        for (const auto& key : made) all.push_back({.key = &key});
        const test::FakeAgent seven(all);
        const test::AgentSock sock(seven.pipe());
        (void)offered(target, false);
        ssh::forget_refused_login("127.0.0.1", target.port);
        (void)offered(by_file, true);
        (void)offered(by_print, true);
        CHECK(seven.signatures() == 2);
    }
    CHECK(noted() == 1);
}

TEST_CASE("ssh login: a server that uses one key of the agent's ends on this PC when the agent doesn't hold it, whatever else it has") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::Ed25519Key held;
    const test::Ed25519Key wanted;
    const Listening there("grab-test-login-agent-key");
    const Listening bastion("grab-test-login-agent-key-bastion");
    auto target = there.target();
    target.agent = true;
    target.agent_key = ssh::fingerprint(wanted.blob());
    target.password = "fake-pw"; // no fallback
    const std::string missing = std::format("ssh-agent doesn't hold the key this server uses ({})", target.agent_key);
    const auto refused = [&](const ssh::Target& t) { return refusal_of([&] { return Counted(t).pool->acquire(); }); };
    const test::FakeAgent agent(&held);
    const test::AgentSock sock(agent.pipe());
    const auto e = refused(target);
    CHECK(e.problem.stage == ssh::Stage::this_pc);
    CHECK(e.problem.kind == ssh::Kind::agent_key_missing);
    CHECK(std::string(e.what()) == missing);
    CHECK_FALSE(e.remembered);
    // A jump host's own login is held to its key the same way.
    auto behind = there.target();
    behind.password = "fake-pw";
    auto main = target;
    main.port = bastion.server.port;
    main.known_hosts = bastion.dir / "known_hosts";
    behind.jump = ssh::JumpRef(ssh::Jump{.name = "Main", .target = main, .server = "Box"});
    const auto its = refused(behind);
    CHECK(its.problem.kind == ssh::Kind::agent_key_missing);
    CHECK(std::string(its.what()) == "the jump host Main: " + missing);
    jump::stop_all();
    CHECK(agent.asked() == 0);
    CHECK_FALSE(there.server.accepted());
    CHECK_FALSE(bastion.server.accepted());
    // Another key makes another login: a pool isn't shared, nor a jump host's login.
    auto other = target;
    other.agent_key.clear();
    CHECK_FALSE(other == target);
    other = target;
    other.agent_key_file = "C:/keys/id";
    CHECK_FALSE(other == target);
}

TEST_CASE("ssh login: an empty agent's hint names a key of the person's to add, found in their .ssh by its first line") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const Listening there("grab-test-login-empty-hint");
    fs::create_directories(there.dir / ".ssh");
    const test::ScopedEnv home("USERPROFILE", util::path_to_utf8(there.dir).c_str());
    const test::FakeAgent empty(nullptr);
    const test::AgentSock sock(empty.pipe());
    auto target = there.target();
    target.agent = true;
    const auto hint = [&] { return refusal_of([&] { return Counted(target).pool->acquire(); }).problem.hint; };
    CHECK(hint() == R"(Add yours with: `ssh-add C:\Users\you\.ssh\id_ed25519`)");
    REQUIRE(util::write_file_atomic(there.dir / ".ssh" / "work", "-----BEGIN OPENSSH PRIVATE KEY-----\nmade up\n"));
    CHECK(hint() == std::format("Add yours with: `{}`", ssh::add_command(there.dir / ".ssh" / "work")));
    CHECK(hint().contains(R"(\.ssh\work)")); // in quotes where the temp folder's own name needs them (RUNNER~1)
    CHECK_FALSE(there.server.accepted());
}

TEST_CASE("ssh login: an agent that keeps the login waiting for its signature lets go when it is cancelled, and when the program closes (fake agent, rclone serve sftp)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::Ed25519Key known;
    const test::SftpServe serve("grab-test-login-hangs", {.user = "tester", .password = {}, .authorized = known.authorized_line()});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto target = serve.target();
    target.agent = true;
    using How = test::FakeAgent::How;
    for (const How how : {How::never_signs, How::never_answers}) {
        for (const bool closing : {false, true}) {
            CAPTURE(static_cast<int>(how));
            CAPTURE(closing);
            // The unused second key is never offered once the login is given up.
            const test::Ed25519Key second;
            const test::FakeAgent agent({{.key = &known}, {.key = &second}}, how);
            const test::AgentSock sock(agent.pipe());
            std::stop_source stop;
            const std::jthread ender([&] {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                const auto waits = [&] { return how == How::never_signs ? agent.asked() > 0 : agent.lists() > 0; };
                while (!waits() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (closing) ssh::close_all_connections();
                else stop.request_stop();
            });
            std::optional<ssh::Error> ended;
            try {
                const auto session = ssh::open_session(target, "Box", ssh::Watch{.stop = stop.get_token(), .trying = {}});
            } catch (const ssh::Error& e) { // else this never ends
                ended = e;
            }
            if (closing) ssh::allow_connections();
            REQUIRE(ended.has_value());
            if (!ended) return;
            if (closing) CHECK(std::string(ended->what()) == ssh::closing_text);
            else CHECK_MESSAGE(ended->cancelled, ended->what());
            CHECK(agent.asked() == (how == How::never_signs ? 1 : 0));
        }
    }
}

TEST_CASE("ssh login: a password changed on the server after a login that worked and a quiet minute is one failed login, a connection still open or not (rclone serve sftp)") {
    const test::SftpServe serve("grab-test-login-changed", {.user = "tester", .password = "fake-right-pw", .authorized = {}});
    if (!serve.here()) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    auto right = serve.target();
    right.password = "fake-right-pw";
    auto wrong = right;
    wrong.password = "fake-wrong-pw"; // as a server whose password changed takes the one grab has
    for (const bool still_open : {true, false}) {
        CAPTURE(still_open);
        const int before = serve.password_attempts();
        std::atomic<bool> changed{false};
        std::atomic<std::int64_t> seconds{0};
        auto o = ssh::Pools::download_options(8);
        o.idle_timer = false;
        o.clock = [&seconds] { return ssh::Pool::Clock::time_point{} + std::chrono::hours(1) + std::chrono::seconds(seconds.load()); };
        ssh::Pool pool([&] { return ssh::open_session(changed ? wrong : right); }, o);
        auto running = pool.acquire(); // a transfer
        REQUIRE(running);
        if (!still_open) {
            running.reset();
            pool.trim_idle(0);
        }
        changed = true;
        seconds = 70;
        std::atomic<int> refused{0};
        {
            std::vector<std::jthread> burst;
            for (int i = 0; i < 4; ++i) {
                burst.emplace_back([&] {
                    if (thrown([&] { return pool.acquire(); })) ++refused;
                });
            }
        }
        CHECK(refused == 4);
        CHECK_MESSAGE(serve.password_attempts() == before + 2, serve.log()); // one worked, one failed
    }
}
#endif
