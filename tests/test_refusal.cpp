// What grab says once a server refused its login (ADD-SERVER.md 5.9, chunk 1b): the queue's rows and
// its one notification, the command's other picks, Browse's cause; and the transfers that meet a
// refusal: a queue's items end at once, one under way goes on over the connections it has.

#include "refusal.hpp"

#include "conn_budget.hpp"
#include "fake_pool.hpp"
#include "fetch.hpp"
#include "jump.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace grab;
using namespace std::chrono_literals;

namespace {

// 19:37 today, on this PC's clock.
std::chrono::system_clock::time_point at_19_37() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    REQUIRE(localtime_s(&tm, &now) == 0);
#else
    REQUIRE(localtime_r(&now, &tm) != nullptr);
#endif
    tm.tm_hour = 19;
    tm.tm_min = 37;
    tm.tm_sec = 12;
    tm.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&tm));
}

ssh::Refused refused_password(std::chrono::system_clock::time_point at) {
    return ssh::Refused{.problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused},
                        .from = budget::From::server,
                        .at = at,
                        .what = "Box (u1@box.example:22) didn't accept this user name and password",
                        .remembered = true};
}

} // namespace

TEST_CASE("refusal: Browse asks once more by itself only for the server on screen, its request over, when it was out of reach (ADD-SERVER.md 5.3)") {
    const refusal::Shown shown{.server = "Box", .asked = 7, .answered = 7, .unreached = true};
    CHECK(refusal::ask_again(shown, "Box", false));
    CHECK_FALSE(refusal::ask_again(shown, "Box", true));   // its login is still refused
    CHECK_FALSE(refusal::ask_again(shown, "Main", false)); // another server's folder is shown
    auto other = shown;
    other.answered = 6; // a request is under way
    CHECK_FALSE(refusal::ask_again(other, "Box", false));
    other = shown;
    other.unreached = false; // it was listed, or it isn't there
    CHECK_FALSE(refusal::ask_again(other, "Box", false));
}

TEST_CASE("refusal: a queue's other items say they weren't tried, when the login was refused and what to do") {
    const auto at = at_19_37();
    CHECK(refusal::clock_time(at) == "19:37");
    CHECK(refusal::not_tried("Box", refused_password(at)) ==
          "not tried: Box's login was refused at 19:37: Edit the server, then Retry");
    auto no_way = refused_password(at);
    no_way.problem.kind = ssh::Kind::no_password_method;
    CHECK(refusal::not_tried("Box", no_way) == "not tried: Box's login was refused at 19:37: Edit the server, then Retry");
    // Not the server's login: its host key, short enough for a row, and the button that puts it right.
    auto key = refused_password(at);
    key.problem = {.stage = ssh::Stage::reach, .kind = ssh::Kind::host_key_changed};
    key.what = "box.example's host key has changed: grab won't log in until you trust it again";
    CHECK(refusal::not_tried("Box", key) == "not tried: Box's host key has changed: Host key… on its card in Settings, then Retry");
    auto jump = refused_password(at);
    jump.from = budget::From::jump_host;
    jump.what = "the jump host Main: jump.invalid didn't accept this user name and password";
    CHECK(refusal::not_tried("Box", jump) ==
          "not tried: the jump host Main: jump.invalid didn't accept this user name and password: Edit the jump host, then Retry");
    auto jump_key = key;
    jump_key.from = budget::From::jump_host;
    jump_key.problem.jump = "Main";
    CHECK(refusal::not_tried("Box", jump_key) ==
          "not tried: the jump host Main's host key has changed: Host key… on its card in Settings, then Retry");
    CHECK(refusal::cause(jump_key) == "jumpKeyChanged");
    jump_key.problem.kind = ssh::Kind::host_key_unsupported;
    CHECK(refusal::not_tried("Box", jump_key) ==
          "not tried: grab can't check the jump host Main's host key: Host key… on its card in Settings, then Retry");
    CHECK(refusal::cause(jump_key) == "jumpKey");
    CHECK(refusal::cause(refused_password(at)) == "login");
    CHECK(refusal::cause(no_way) == "login");
    CHECK(refusal::cause(key) == "hostKeyChanged");
    key.problem.kind = ssh::Kind::host_key_unsupported;
    CHECK(refusal::cause(key) == "hostKey");
    CHECK(refusal::cause(jump) == "jump");
}

TEST_CASE("refusal: the row of the item that met a host key says what to do, direct and through a jump host; any other error stays as it is (ADD-SERVER.md 5.4)") {
    ssh::Refused key = refused_password(at_19_37());
    key.problem = ssh::changed_key_problem({.server = "Box", .user = "u1", .host = "box.example", .port = 22});
    key.what = key.problem.what;
    const std::string row = "Box's host key has changed: Host key… on its card in Settings, then Retry";
    CHECK(refusal::in_row(key.what, "Box", key) == row);
    CHECK(refusal::in_row("1 file failed. sub/a.bin: " + key.what, "Box", key) == "1 file failed. sub/a.bin: " + row);
    CHECK(refusal::in_row("can't list /x", "Box", key) == "can't list /x; " + row);
    CHECK(refusal::in_row("", "Box", key) == row);
    // As jump::login_failed says it: Main's card, not Box's.
    const auto main = jump::login_failed({.name = "Main", .target = {}, .server = {}},
                                         ssh::Error(budget::Failure::fatal, ssh::changed_key_problem({.server = {}, .user = "u", .host = "jump.invalid",
                                                                                                      .port = 22, .edit = "Main"})));
    ssh::Refused through = key;
    through.from = budget::From::jump_host;
    through.problem = main.problem;
    through.what = main.what();
    CHECK(refusal::in_row(through.what, "Box", through) == "the jump host Main's host key has changed: Host key… on its card in Settings, then Retry");
    // The hint alone, for what is said in one line elsewhere: also where only the kinds of key may have changed.
    CHECK(refusal::key_advice(key.problem) == ". Check it with Host key… on its card in Settings, or `grab server trust Box`");
    ssh::Problem common{.stage = ssh::Stage::reach, .kind = ssh::Kind::nothing_in_common, .what = "no", .hint = "The server may have other ones."};
    CHECK(refusal::key_advice(common) == ". The server may have other ones");
    CHECK(refusal::advice(budget::Failure::fatal, common, budget::From::server) == ". The server may have other ones");
    common.hint.clear(); // a server that isn't saved
    CHECK(refusal::advice(budget::Failure::fatal, common, budget::From::server) == ". Test the server in Settings to try again");
    const auto password = refused_password(at_19_37());
    CHECK(refusal::key_advice(password.problem).empty());
    CHECK(refusal::in_row(password.what, "Box", password) == password.what);
}

TEST_CASE("refusal: previews and Play say which server to edit: the one whose login was refused, or its jump host") {
    constexpr auto fatal = budget::Failure::fatal;
    const ssh::Problem refused{.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
    const ssh::Problem agent{.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_unreachable};
    using From = budget::From;
    CHECK(refusal::advice(fatal, refused, From::server) == ". Edit the server in Settings to try again");
    CHECK(refusal::advice(fatal, refused, From::jump_host) == ". Edit the jump host in Settings to try again");
    CHECK(refusal::advice(fatal, agent, From::server) == ". Test the server in Settings to try again");
    // The agent's state isn't in the server's details: the key added there is enough.
    CHECK(refusal::advice(fatal, {.stage = ssh::Stage::this_pc, .kind = ssh::Kind::agent_key_missing}, From::server) ==
          ". Test the server in Settings to try again");
    // What the server's own details say wrong, Edit puts right.
    for (const auto kind : {ssh::Kind::key_public, ssh::Kind::key_on_device, ssh::Kind::key_unusable, ssh::Kind::passphrase_needed,
                            ssh::Kind::passphrase_wrong, ssh::Kind::no_secret}) {
        CHECK(refusal::advice(fatal, {.stage = ssh::Stage::this_pc, .kind = kind}, From::server) ==
              ". Edit the server in Settings to try again");
        CHECK(refusal::advice(fatal, {.stage = ssh::Stage::this_pc, .kind = kind}, From::jump_host) ==
              ". Edit the jump host in Settings to try again");
    }
    CHECK(refusal::advice(budget::Failure::other, {}, From::server).empty());
    using ssh::Kind;
    const ssh::About box{.server = "Box", .user = "u1", .host = "box.example", .port = 22};
    const ssh::About gate_of{.server = {}, .user = "u", .host = "jump.invalid", .port = 22, .edit = "Main"};
    for (const auto from : {From::server, From::jump_host}) {
        // Not trusted yet: Trust… is on its card.
        CHECK(refusal::advice(fatal, {.stage = ssh::Stage::reach, .kind = Kind::host_key_untrusted}, from) ==
              ". If the key is right, use Trust… in Settings");
        // Pinned, and another now: its card has no Trust… button, so the words name what shows the key
        // (ADD-SERVER.md 5.11 item 2), for the server whose key it is.
        const auto& at = from == From::server ? box : gate_of;
        const std::string_view name = from == From::server ? "Box" : "Main";
        const std::string look = std::format(". Check it with Host key… on {} card in Settings, or `grab server trust {}`",
                                             from == From::server ? "its" : "Main's", name);
        CHECK(refusal::advice(fatal, ssh::changed_key_problem(at), from) == look);
        CHECK(refusal::advice(fatal, ssh::unsupported_key_problem(at, "ssh-dss"), from) == look);
    }
    // By the kind, never by the words: a server's own are quoted in some.
    const ssh::Problem gate{.kind = Kind::turned_away, .what = "x turned grab away: it said \"host key\""};
    CHECK(refusal::advice(budget::Failure::refused, gate, From::server).empty());
}

TEST_CASE("refusal: the command says how many of its picks were not tried") {
    CHECK(refusal::others_not_tried(7, "file") == "; the other 7 files were not tried");
    CHECK(refusal::others_not_tried(2, "folder") == "; the other 2 folders were not tried");
    CHECK(refusal::others_not_tried(1, "file") == "; the other file was not tried");
    CHECK(refusal::others_not_tried(0, "file").empty());
}

TEST_CASE("refusal: one item of each refusal keeps its own error and is notified; a new refusal, or another server's, is told again") {
    refusal::Said said;
    const auto first = refused_password(at_19_37());
    const auto keeps = said.ended("Box", first, false);
    CHECK_FALSE(keeps.words);
    CHECK(keeps.notify);
    for (int i = 0; i < 4; ++i) {
        const auto other = said.ended("Box", first, false);
        CHECK(other.words == refusal::not_tried("Box", first));
        CHECK_FALSE(other.notify);
    }
    // A transfer it cut off keeps its own words (it was tried), without a notification of its own.
    const auto cut = said.ended("Box", first, true);
    CHECK_FALSE(cut.words);
    CHECK_FALSE(cut.notify);
    // Another server refused at the very same moment is its own.
    CHECK(said.ended("Main", first, false).notify);
    // After a Retry, refused again: one more real error, one more notification.
    auto again = first;
    again.at += 5min;
    const auto retried = said.ended("Box", again, false);
    CHECK_FALSE(retried.words);
    CHECK(retried.notify);
    CHECK_FALSE(said.ended("Box", again, false).notify);
    // One that ended late, still by the first, isn't told again.
    CHECK_FALSE(said.ended("Box", first, false).notify);
}

TEST_CASE("refusal: a queue of 5 on a refused server is one login, one real error, four 'not tried', one notification; Retry on all five one login more") {
    test::FakePool fake;
    fake.files["/f.bin"] = "x";
    fake.refuse_login_from = 1;
    const auto pool = fake.pool(4);
    fetch::Connections connections;
    connections.configure("Box", 4);
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-refusal-queue";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    refusal::Said said;
    // The window's queue: as many at once as "At once" says, the next as one ends (App::worker_loop).
    const auto run_all = [&] {
        std::mutex m;
        int next = 0;
        std::vector<std::string> rows(5);
        int notified = 0;
        {
            std::vector<std::jthread> workers;
            for (int w = 0; w < 4; ++w) {
                workers.emplace_back([&] {
                    for (;;) {
                        std::size_t i = 0;
                        {
                            std::scoped_lock lock(m);
                            if (next == 5) return;
                            i = static_cast<std::size_t>(next++);
                        }
                        fetch::Download d;
                        d.source = fetch::Source{.rclone_remote = "Box", .path = "/f.bin"};
                        d.server = "Box";
                        d.id = static_cast<int>(i) + 1;
                        d.target = dir / std::format("f{}.bin", i);
                        d.pool = pool;
                        const auto r = fetch::run(d, connections, {}, {});
                        std::scoped_lock lock(m);
                        REQUIRE(r.login_refused.has_value());
                        if (!r.login_refused) return; // REQUIRE ended the case already
                        const auto end = said.ended("Box", *r.login_refused, false);
                        rows[i] = end.words.value_or(r.error);
                        if (end.notify) ++notified;
                    }
                });
            }
        }
        CHECK(notified == 1);
        return rows;
    };
    const auto check = [&](const std::vector<std::string>& rows) {
        CHECK(std::ranges::count(rows, "Fake refused the login: it refused the password") == 1);
        CHECK(std::ranges::count_if(rows, [](const std::string& r) {
                  return r.starts_with("not tried: Box's login was refused at ") && r.ends_with(": Edit the server, then Retry");
              }) == 4);
    };
    check(run_all());
    CHECK(fake.logins == 1);
    // Nothing the queue does by itself tries again...
    CHECK_THROWS_AS((void)pool->acquire(), ssh::Error);
    CHECK(fake.logins == 1);
    // ... a click does, once for the five rows it covers.
    pool->try_again();
    check(run_all());
    CHECK(fake.logins == 2);
    // The password put right on the server: a click, and all five come.
    fake.refuse_login_from = 0;
    pool->try_again();
    for (int i = 0; i < 5; ++i) {
        fetch::Download d;
        d.source = fetch::Source{.rclone_remote = "Box", .path = "/f.bin"};
        d.server = "Box";
        d.id = i + 1;
        d.target = dir / std::format("f{}.bin", i);
        d.pool = pool;
        CHECK(fetch::run(d, connections, {}, {}).outcome == fetch::Outcome::done);
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
