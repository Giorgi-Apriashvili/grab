// grab's logins against a real SSH server on this PC (ADD-SERVER.md 5.9, chunk 1a): the test rclone's
// `serve sftp` with a password or user keys, its login attempts counted from its log (-vv), and a
// fake SSH agent on a pipe of its own. A wrong password costs one failed login however many callers
// ask; a failure on this PC (the agent, a key file) is never kept. Skipped without
// build\<preset>\test-tools\rclone.exe or Windows' ssh-keygen. Nothing leaves 127.0.0.1.

#include "conn_budget.hpp"
#include "fetch.hpp"
#include "jump.hpp"
#include "refusal.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_walk.hpp"
#include "test_tools.hpp"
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
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "fake_agent.hpp"
#include "one_shot_server.hpp"
#include "rclone_serve.hpp"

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
    CHECK(walked.error().find("refused the login") != std::string::npos);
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
        CHECK_MESSAGE(r.error.find("refused the login") != std::string::npos, r.error);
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
    CHECK(first.problem == ssh::Problem{.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused});
    CHECK_FALSE(first.remembered);
    CHECK(std::string(first.what()) == "127.0.0.1 refused the login: it refused the password"); // no new words yet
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
    // A Test the person asked for tries once more; refused again, it is kept with the new time.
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
    CHECK(unreadable.problem == ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::key_unreadable});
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

TEST_CASE("ssh login: a wrong passphrase for an encrypted PEM key is this PC's, never held: the next acquire logs in (rclone serve sftp)") {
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
    CHECK_MESSAGE((wrong.problem == ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::key_unusable}), wrong.what());
    CHECK_FALSE(wrong.remembered);
    CHECK_FALSE(c.pool->remembered());
    // Previews and Play don't keep it either: each logs in again.
    CHECK(thrown([&] { return c.pool->acquire_remembered(); }));
    CHECK(thrown([&] { return c.pool->acquire_remembered(); }));
    CHECK(*c.logins == 3);
    c.pool.reset();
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
        CHECK(e.problem == ssh::Problem{.stage = stage, .kind = kind});
        CHECK_FALSE(e.remembered);
    };
    {
        // No agent at all: a pipe name nobody serves (never this PC's own agent).
        const test::AgentSock none(std::format(R"(\\.\pipe\grab-test-no-agent-{})", GetCurrentProcessId()));
        failed(ssh::Kind::agent_unreachable, ssh::Stage::this_pc);
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 1);
    }
    {
        const test::FakeAgent empty(nullptr);
        const test::AgentSock sock(empty.pipe());
        failed(ssh::Kind::agent_empty, ssh::Stage::this_pc);
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 2);
        CHECK(serve.key_attempts() == 0);
    }
    {
        // The server takes the key and asks for its signature; the agent declines (locked, denied).
        const test::FakeAgent declines(&known, false);
        const test::AgentSock sock(declines.pipe());
        failed(ssh::Kind::agent_wont_sign, ssh::Stage::this_pc);
        CHECK_FALSE(c.pool->remembered());
        CHECK(*c.logins == 3);
        CHECK(declines.signatures() == 0);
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
        CHECK(e.problem == ssh::Problem{.stage = ssh::Stage::login, .kind = ssh::Kind::agent_keys_refused});
        CHECK(refused.pool->remembered());
        CHECK(refusal_of([&] { return refused.pool->acquire(); }).remembered);
        CHECK(*refused.logins == 1);
    }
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
    CHECK(e.problem == ssh::Problem{.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused});
    CHECK(std::string(e.what()) ==
          "127.0.0.1 refused the login: ssh-agent can't be reached (is the OpenSSH Authentication Agent running?); it "
          "refused the password");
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

constexpr const char* unreachable_words =
    "127.0.0.1 refused the login: ssh-agent can't be reached (is the OpenSSH Authentication Agent running?)";
constexpr const char* none_words = "127.0.0.1 refused the login: it accepted none of ssh-agent's keys";

} // namespace

TEST_CASE("ssh login: with no login way that can work on this PC nothing is connected, however often it is asked, with today's words") {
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
            CHECK(e.problem == ssh::Problem{.stage = ssh::Stage::this_pc, .kind = kind});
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
    const std::string gone = "the key file can't be read: " + util::path_to_utf8(file.key_file);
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
    twenty(file, K::key_unreadable, "127.0.0.1 refused the login: " + gone);
    twenty(there.target(), K::no_secret, "127.0.0.1 refused the login: there is no agent, key or password to log in with");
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
            REQUIRE(util::write_file_atomic(target.key_file, "not a key grab reads: looked at only at the login\n"));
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
    CHECK(own.problem == ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable});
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
        CHECK(its.problem == ssh::Problem{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable});
        CHECK(std::string(its.what()) == "the jump host Main refused the login (tester): ssh-agent can't be reached (is the "
                                         "OpenSSH Authentication Agent running?)");
        CHECK_FALSE(its.remembered);
    }
    CHECK(jump::logins_tried() == before + 2);
    CHECK_FALSE(jump::kept_failure(jump_login));
    CHECK_FALSE(bastion.server.accepted());
    CHECK_FALSE(behind.server.accepted());
    jump::stop_all();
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
