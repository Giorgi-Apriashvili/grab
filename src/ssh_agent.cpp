#include "ssh_agent.hpp"

#include "key_file.hpp"
#include "local_name.hpp"
#include "ssh.hpp"
#include "util.hpp"

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep (before windows.h)

#include <windows.h> // IWYU pragma: keep (CancelSynchronousIo, FindWindowW, OpenThread)
#endif

#include <libssh2.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace grab::ssh {

namespace {

constexpr std::size_t comment_most = 120;
constexpr std::string_view certificate = "-cert-v01@openssh.com";

// While it lives, this thread's wait for the agent ends once nobody waits for the connection any more
// (`stop`), or the program closes: libssh2 reads and writes the agent's pipe without a limit of time, and
// a locked agent or an approval nobody gives can keep it there for good. Only while `ours` is set, when
// given: the same call waits for the server too, whose answer to a login under way is waited for.
class AgentWait {
public:
    explicit AgentWait(const std::stop_token& stop, const std::atomic<bool>* ours = nullptr) {
#ifdef _WIN32
        waiting_ = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId()); // what CancelSynchronousIo asks for
        if (waiting_ == nullptr) return;
        watch_ = std::jthread([waiting = waiting_, stop, ours](const std::stop_token& done) {
            std::mutex mutex;
            std::condition_variable_any over;
            std::unique_lock lock(mutex);
            while (!done.stop_requested()) {
                over.wait_for(lock, done, std::chrono::milliseconds(250), [] { return false; });
                // Asked again until the wait is over: one asked just before the read begins ends nothing.
                if (!done.stop_requested() && (stop.stop_requested() || connections_closing()) && (ours == nullptr || *ours)) {
                    CancelSynchronousIo(waiting);
                }
            }
        });
#else
        (void)stop, (void)ours;
#endif
    }
    ~AgentWait() {
#ifdef _WIN32
        if (watch_.joinable()) {
            watch_.request_stop();
            watch_.join();
        }
        if (waiting_ != nullptr) CloseHandle(waiting_);
#endif
    }
    AgentWait(const AgentWait&) = delete;
    AgentWait& operator=(const AgentWait&) = delete;
    AgentWait(AgentWait&&) = delete;
    AgentWait& operator=(AgentWait&&) = delete;

private:
#ifdef _WIN32
    HANDLE waiting_ = nullptr;
    std::jthread watch_;
#endif
};

// The agent libssh2 asks: Pageant while its window is open, else only the pipe (a socket elsewhere)
// SSH_AUTH_SOCK names, else OpenSSH's own. SSH_AUTH_SOCK can be another program's (Git Bash's, WSL's), and
// ssh-add then talks to another agent than grab does.
std::string agent_asked() {
    constexpr std::size_t most = 300;
#ifdef _WIN32
    if (FindWindowW(L"Pageant", L"Pageant") != nullptr) return "Pageant";
    const auto named = util::getenv_utf8("SSH_AUTH_SOCK");
    if (!named || named->empty()) return R"(\\.\pipe\openssh-ssh-agent)";
#else
    const auto named = util::getenv_utf8("SSH_AUTH_SOCK");
    if (!named || named->empty()) return "no agent (SSH_AUTH_SOCK isn't set)";
#endif
    return std::format("{} (SSH_AUTH_SOCK)", local::outside_text(*named, most));
}

std::string wire_string(std::string_view text) {
    std::string out;
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((text.size() >> shift) & 0xFF));
    return out.append(text);
}

// The blob of the key a certificate certifies: its type without the ending, and the key's own fields, which
// follow the certificate's nonce (PROTOCOL.certkeys). `blob` itself when it isn't one.
std::string plain_key(std::string_view blob) {
    std::string_view in = blob;
    const auto type = take_string(in);
    if (!type || !type->ends_with(certificate) || !take_string(in)) return std::string(blob);
    const std::string_view of = type->substr(0, type->size() - certificate.size());
    const bool sk = of.starts_with("sk-");
    std::string out = wire_string(sk ? std::format("{}@openssh.com", of) : std::string(of));
    // rsa: e, n; ecdsa: the curve, the point; ed25519: the point. An sk key's application after them.
    const int fields = (of.contains("ed25519") ? 1 : 2) + (sk ? 1 : 0);
    for (int i = 0; i < fields; ++i) {
        const auto field = take_string(in);
        if (!field) return std::string(blob);
        out += wire_string(*field);
    }
    return out;
}

} // namespace

std::string key_fingerprint(std::string_view blob) { return fingerprint(plain_key(blob)); }

bool is_fingerprint(std::string_view text) {
    constexpr std::string_view algorithm = "SHA256:";
    if (!text.starts_with(algorithm)) return false;
    text.remove_prefix(algorithm.size());
    return text.size() == 43 && !text.contains('=') && util::base64_decode(text).has_value();
}

AgentKeys::AgentKeys(_LIBSSH2_SESSION* session, std::stop_token stop) : session_(session), stop_(std::move(stop)) {}

AgentKeys::~AgentKeys() {
    if (agent_ != nullptr) libssh2_agent_free(agent_);
}

const AgentStatus& AgentKeys::look() {
    if (asked_) return status_;
    asked_ = true;
    agent_ = libssh2_agent_init(session_);
    if (!open()) return status_;
    {
        const AgentWait wait(stop_);
        if (libssh2_agent_list_identities(agent_) != 0) {
            failed();
            close();
            return status_;
        }
    }
    libssh2_agent_publickey* identity = nullptr;
    while (libssh2_agent_get_identity(agent_, &identity, identity) == 0) {
        const std::string_view blob(reinterpret_cast<const char*>(identity->blob), identity->blob_len);
        identities_.push_back(identity);
        status_.keys.push_back(
            AgentKey{.type = key_type(blob),
                     .fingerprint = key_fingerprint(blob),
                     .comment = local::outside_text(identity->comment != nullptr ? identity->comment : "", comment_most)});
    }
    status_.state = identities_.empty() ? AgentStatus::State::empty : AgentStatus::State::keys;
    if (identities_.empty()) status_.detail = std::format("asked {}", agent_asked());
    close();
    return status_;
}

void AgentKeys::failed() {
    char* words = nullptr;
    const int code = libssh2_session_last_error(session_, &words, nullptr, 0);
    status_.detail = std::format("asked {}; libssh2 {}: {}", agent_asked(), code, words != nullptr ? words : "no text");
}

bool AgentKeys::open() {
    if (agent_ != nullptr && libssh2_agent_connect(agent_) == 0) return true;
    failed();
    return false;
}

void AgentKeys::close() {
    if (agent_ != nullptr) libssh2_agent_disconnect(agent_);
}

int AgentKeys::log_in(const std::string& user, std::size_t i, const std::atomic<bool>& ours) {
    const AgentWait wait(stop_, &ours);
    return libssh2_agent_userauth(agent_, user.c_str(), identities_[i]);
}

AgentStatus agent_status(const std::stop_token& stop) {
    start_library();
    const std::unique_ptr<LIBSSH2_SESSION, decltype(&libssh2_session_free)> session(
        libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr), &libssh2_session_free);
    if (!session) return {};
    AgentKeys agent(session.get(), stop);
    return agent.look();
}

Offer agent_offer(const std::vector<AgentKey>& keys, std::string_view only, const std::filesystem::path& key_file) {
    Offer out;
    const auto those = [&](std::string_view fingerprint) {
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (keys[i].fingerprint == fingerprint) out.keys.push_back(i);
        }
    };
    if (!only.empty()) {
        those(only);
        return out;
    }
    const auto blob = key_file.empty() ? std::nullopt : key_file::public_blob(key_file);
    if (blob) those(key_fingerprint(*blob));
    if (!out.keys.empty()) return out;
    for (std::size_t i = 0; i < keys.size(); ++i) out.keys.push_back(i);
    if (!key_file.empty()) {
        const std::string all = keys.size() == 1 ? "its only key is offered" : std::format("all {} of its keys are offered", keys.size());
        const std::string file = util::path_to_utf8(key_file);
        out.note = blob ? std::format("ssh-agent doesn't hold the key of key_file {}: {}", file, all)
                        : std::format("there is no public key beside key_file {} to pick ssh-agent's by: {}", file, all);
    }
    return out;
}

} // namespace grab::ssh
