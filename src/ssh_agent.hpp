#pragma once

// The SSH agent on this PC (ADD-SERVER.md 5.2): Pageant, else the pipe SSH_AUTH_SOCK names, else OpenSSH's
// own, as libssh2 looks for it. A login lists its keys once, through here, and so does whoever only wants to
// know what it holds. The OpenSSH Authentication Agent service is never asked about: a key manager can serve
// that pipe with the service off. What an agent says of itself (its keys' comments) is outside text.

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

struct _LIBSSH2_AGENT;
struct _LIBSSH2_SESSION;
struct libssh2_agent_publickey;

namespace grab::ssh {

struct AgentKey {
    std::string type;        // "ssh-ed25519"
    std::string fingerprint; // "SHA256:...", as `ssh-add -l` shows it (a certificate's is its key's)
    std::string comment;     // printable, at most 120 characters; "" for none
    bool operator==(const AgentKey&) const = default;
};
struct AgentStatus {
    enum class State {
        unreachable, // none answers
        empty,       // it holds no keys
        keys,
    };
    State state = State::unreachable;
    std::vector<AgentKey> keys; // in the agent's order, which a login offers them in
    // unreachable, empty: which agent was asked, as libssh2 picks it, and its words (Problem::detail).
    std::string detail{};
    bool operator==(const AgentStatus&) const = default;
};

// What the agent holds, asked with one listing: a key manager may raise its unlock prompt for it, so only
// for a server that logs in with ssh-agent, or a form where it is chosen. No connection is made. `stop`
// ends the wait for an agent that doesn't answer (unreachable then).
[[nodiscard]] AgentStatus agent_status(const std::stop_token& stop = {});

// Which of the agent's keys a login offers, by their place in AgentStatus::keys.
struct Offer {
    std::vector<std::size_t> keys;
    // key_file names a key that can't be told among the agent's, so all are offered: why, for grab.log.
    std::string note;
};
// `only`: agent_key, the one key a server uses, by its fingerprint (none when the agent doesn't hold it:
// the login then ends on this PC). Else `key_file`'s, told by its public half (key_file::public_blob);
// without a match, or a public half, every key, as without a key_file.
[[nodiscard]] Offer agent_offer(const std::vector<AgentKey>& keys, std::string_view only, const std::filesystem::path& key_file);

// "SHA256:..." of a public key's blob, a certificate's as its own key's, as ssh-keygen and ssh-add show it.
[[nodiscard]] std::string key_fingerprint(std::string_view blob);
// Whether `text` is a key's fingerprint as they write it: "SHA256:" and 43 characters of base64.
[[nodiscard]] bool is_fingerprint(std::string_view text);

// The agent's keys for one connection, listed once (5.9): asked before the connection when nothing else can
// log in, else at the login; the list is kept from one to the other, the agent let go of meanwhile (a connect
// can take 30 s) and opened again to sign. An agent that keeps grab waiting (locked, an approval nobody
// gives) is given up with whoever waits for the connection, and when the program closes; not Pageant,
// which is asked through a window message.
class AgentKeys {
public:
    AgentKeys(_LIBSSH2_SESSION* session, std::stop_token stop);
    ~AgentKeys(); // it lets go of the agent first
    AgentKeys(const AgentKeys&) = delete;
    AgentKeys& operator=(const AgentKeys&) = delete;
    AgentKeys(AgentKeys&&) = delete;
    AgentKeys& operator=(AgentKeys&&) = delete;

    // What it holds: asked on the first call, the same answer after.
    [[nodiscard]] const AgentStatus& look();
    // Opens it for its signatures; false when it can't be reached any more (look()'s detail says why).
    [[nodiscard]] bool open();
    void close();
    // Offers key `i` of look()'s to the server, signed by the agent when the server takes it: libssh2's code.
    // `ours`: whether the login waits for this PC now rather than for the server, whose answer is waited for.
    [[nodiscard]] int log_in(const std::string& user, std::size_t i, const std::atomic<bool>& ours);

private:
    void failed();
    _LIBSSH2_SESSION* session_;
    std::stop_token stop_;
    _LIBSSH2_AGENT* agent_ = nullptr;
    bool asked_ = false;
    AgentStatus status_;
    std::vector<libssh2_agent_publickey*> identities_; // libssh2's, for status_.keys
};

} // namespace grab::ssh
