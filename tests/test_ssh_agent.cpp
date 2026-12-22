// The SSH agent (ADD-SERVER.md 5.2): what it holds, by one listing, and which of its keys a login offers.
// The agent is a fake one on a pipe of its own named by SSH_AUTH_SOCK (fake_agent.hpp): never this PC's.
// The logins with it are in test_ssh_login.cpp.

#include "ssh.hpp"
#include "ssh_agent.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include "fake_agent.hpp"

#include <processthreadsapi.h> // GetCurrentProcessId
#endif

using namespace grab;
namespace fs = std::filesystem;
using ssh::AgentKey;

namespace {

void put(std::string& out, std::string_view s) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((s.size() >> shift) & 0xFF));
    out.append(s);
}

// A blob: SSH's strings one after the other.
std::string blob_of(const std::vector<std::string>& fields) {
    std::string out;
    for (const auto& f : fields) put(out, f);
    return out;
}

std::string point() {
    std::string out;
    out.resize(32, 'p');
    return out;
}

} // namespace

TEST_CASE("ssh agent: a fingerprint is as ssh-keygen and ssh-add write it, a certificate's its key's (ADD-SERVER.md 5.2)") {
    const std::string plain = blob_of({"ssh-ed25519", point()});
    CHECK(ssh::key_fingerprint(plain) == ssh::fingerprint(plain));
    CHECK(ssh::is_fingerprint(ssh::key_fingerprint(plain)));
    // A certificate: its type, a nonce, the key's own fields, then what the authority says.
    const std::string rest = "serial and the rest";
    CHECK(ssh::key_fingerprint(blob_of({"ssh-ed25519-cert-v01@openssh.com", "nonce", point()}) + rest) == ssh::fingerprint(plain));
    CHECK(ssh::key_fingerprint(blob_of({"ssh-rsa-cert-v01@openssh.com", "nonce", "e", "n"}) + rest) ==
          ssh::fingerprint(blob_of({"ssh-rsa", "e", "n"})));
    CHECK(ssh::key_fingerprint(blob_of({"ecdsa-sha2-nistp256-cert-v01@openssh.com", "nonce", "nistp256", point()}) + rest) ==
          ssh::fingerprint(blob_of({"ecdsa-sha2-nistp256", "nistp256", point()})));
    CHECK(ssh::key_fingerprint(blob_of({"sk-ssh-ed25519-cert-v01@openssh.com", "nonce", point(), "ssh:"}) + rest) ==
          ssh::fingerprint(blob_of({"sk-ssh-ed25519@openssh.com", point(), "ssh:"})));
    // One that ends early is taken as it is.
    const std::string cut = blob_of({"ssh-rsa-cert-v01@openssh.com", "nonce", "e"});
    CHECK(ssh::key_fingerprint(cut) == ssh::fingerprint(cut));

    const std::string good = "SHA256:" + std::string(42, 'a') + "A";
    CHECK(ssh::is_fingerprint(good));
    for (const std::string& bad :
         {std::string(), std::string("SHA256:"), good + "a", good.substr(0, 49), "sha256:" + good.substr(7), good.substr(7),
          "MD5:" + good.substr(7), good + "=", "SHA256:" + std::string(42, 'a') + "\n", "SHA256:" + std::string(42, 'a') + "-",
          "256 " + good + " me@pc (ED25519)"}) {
        CAPTURE(bad);
        CHECK_FALSE(ssh::is_fingerprint(bad));
    }
}

TEST_CASE("ssh agent: a login offers the one key a server uses, or the key file's, else every key and why") {
    const auto dir = fs::temp_directory_path() / "grab-test-agent-offer";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const std::string mine = blob_of({"ssh-ed25519", point()});
    const std::string other = blob_of({"ssh-ed25519", std::string(32, 'q')});
    const auto line = [](const std::string& blob) { return std::format("ssh-ed25519 {} me@pc\n", util::base64_encode(blob)); };
    REQUIRE(util::write_file_atomic(dir / "mine.pub", line(mine)));
    REQUIRE(util::write_file_atomic(dir / "other.pub", line(other)));
    const auto key = [](const std::string& print) { return AgentKey{.type = "ssh-ed25519", .fingerprint = print, .comment = "x"}; };
    // The key and its certificate are both its own; the third is another's.
    const std::vector<AgentKey> held{key("SHA256:first"), key(ssh::key_fingerprint(mine)), key(ssh::key_fingerprint(mine))};
    using Keys = std::vector<std::size_t>;

    const auto all = ssh::agent_offer(held, "", {});
    CHECK(all.keys == Keys{0, 1, 2});
    CHECK(all.note.empty());
    // By the public half beside the key file, or the .pub itself: the key file needn't be there.
    for (const auto& file : {dir / "mine", dir / "mine.pub"}) {
        const auto one = ssh::agent_offer(held, "", file);
        CHECK(one.keys == Keys{1, 2});
        CHECK(one.note.empty());
    }
    // Not told apart: every key, and one line for grab.log.
    const auto not_held = ssh::agent_offer(held, "", dir / "other");
    CHECK(not_held.keys == Keys{0, 1, 2});
    CHECK(not_held.note == std::format("ssh-agent doesn't hold the key of key_file {}: all 3 of its keys are offered",
                                       util::path_to_utf8(dir / "other")));
    const auto no_pub = ssh::agent_offer({held[0]}, "", dir / "gone");
    CHECK(no_pub.keys == Keys{0});
    CHECK(no_pub.note == std::format("there is no public key beside key_file {} to pick ssh-agent's by: its only key is offered",
                                     util::path_to_utf8(dir / "gone")));
    // agent_key: that one or none, whatever the key file says.
    CHECK(ssh::agent_offer(held, "SHA256:first", dir / "mine").keys == Keys{0});
    const auto none = ssh::agent_offer(held, "SHA256:gone", dir / "mine");
    CHECK(none.keys.empty());
    CHECK(none.note.empty());
    fs::remove_all(dir, ec);
}

#ifdef _WIN32
TEST_CASE("ssh agent: what it holds comes from one listing: none answers, no keys, or each key's type, fingerprint and comment (fake agent)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    using State = ssh::AgentStatus::State;
    {
        const std::string pipe = std::format(R"(\\.\pipe\grab-test-no-agent-{})", GetCurrentProcessId());
        const test::AgentSock none(pipe);
        const auto away = ssh::agent_status();
        CHECK(away.state == State::unreachable);
        CHECK(away.keys.empty());
        // Which agent was asked: ssh-add may talk to another one.
        CHECK_MESSAGE(away.detail.starts_with("asked " + pipe + " (SSH_AUTH_SOCK); libssh2 -"), away.detail);
        const test::AgentSock odd("C:/no agent\x1b[31m\nhere");
        CHECK_MESSAGE(ssh::agent_status().detail.starts_with("asked C:/no agent [31m here (SSH_AUTH_SOCK); "), ssh::agent_status().detail);
    }
    {
        const test::FakeAgent empty(nullptr);
        const test::AgentSock sock(empty.pipe());
        CHECK(ssh::agent_status() ==
              ssh::AgentStatus{.state = State::empty, .keys = {}, .detail = std::format("asked {} (SSH_AUTH_SOCK)", empty.pipe())});
        CHECK(empty.lists() == 1);
    }
    const test::Ed25519Key a;
    const test::Ed25519Key b;
    const test::Ed25519Key c;
    // A comment is whatever the key's maker wrote: nothing of it moves the cursor or breaks a line.
    const test::FakeAgent agent({{.key = &a, .comment = "me@laptop"},
                                 {.key = &b, .comment = "red\x1b[31m\r\nforged \xE2\x80\xAE line"},
                                 {.key = &c, .comment = std::string(500, 'x')}});
    const test::AgentSock sock(agent.pipe());
    const auto held = ssh::agent_status();
    CHECK(held.state == State::keys);
    CHECK(held.detail.empty());
    REQUIRE(held.keys.size() == 3);
    CHECK(held.keys[0] == AgentKey{.type = "ssh-ed25519", .fingerprint = ssh::fingerprint(a.blob()), .comment = "me@laptop"});
    CHECK(held.keys[1].fingerprint == ssh::fingerprint(b.blob()));
    CHECK(std::ranges::none_of(held.keys[1].comment, [](char ch) { return static_cast<unsigned char>(ch) < 0x20; }));
    CHECK_FALSE(held.keys[1].comment.contains("\xE2\x80\xAE"));
    CHECK(held.keys[2].comment.size() < 130);
    CHECK(agent.lists() == 1);
    CHECK(agent.clients() == 1);
    CHECK(agent.asked() == 0);
}

TEST_CASE("ssh agent: one that never answers is given up once nobody waits for it (fake agent)") {
    if (test::pageant_open()) {
        MESSAGE("a Pageant window is open, which libssh2 asks before any agent pipe; skipped");
        return;
    }
    const test::Ed25519Key key;
    const test::FakeAgent silent({{.key = &key}}, test::FakeAgent::How::never_answers);
    const test::AgentSock sock(silent.pipe());
    std::stop_source stop;
    const std::jthread stopper([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (silent.lists() == 0 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        stop.request_stop();
    });
    const auto given_up = ssh::agent_status(stop.get_token()); // else this never ends
    CHECK(given_up.state == ssh::AgentStatus::State::unreachable);
    CHECK_MESSAGE(given_up.detail.starts_with(std::format("asked {} (SSH_AUTH_SOCK); libssh2 ", silent.pipe())), given_up.detail);
    CHECK(silent.lists() == 1);
}
#endif
