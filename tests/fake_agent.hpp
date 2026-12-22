#pragma once

// An SSH agent on a named pipe of its own for the tests (ADD-SERVER.md 9): a test points
// SSH_AUTH_SOCK at it (AgentSock: libssh2 reads it through the C runtime) and grab's login talks to it as
// to the OpenSSH agent: it lists the keys it holds and signs with them, or not. Its keys are throwaway
// ed25519 keys made by OpenSSL for the run; nothing here touches this PC's own agent, its keys or
// ~/.ssh. libssh2 asks Pageant first, so a case using it skips while a Pageant window is open
// (pageant_open).

#ifdef _WIN32
#include <doctest/doctest.h>

#include <openssl/evp.h>

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace grab::test {

// Whether Pageant (or a key manager standing in for it) has its window open: libssh2 would ask it
// before any pipe.
inline bool pageant_open() { return FindWindowW(L"Pageant", L"Pageant") != nullptr; }

// SSH_AUTH_SOCK, in the C runtime's environment (which libssh2 reads with getenv_s), naming `pipe`
// for one scope, then put back as it was.
class AgentSock {
public:
    explicit AgentSock(const std::string& pipe) {
        std::size_t size = 0;
        if (getenv_s(&size, nullptr, 0, name) == 0 && size > 0) {
            std::string was(size, '\0');
            if (getenv_s(&size, was.data(), was.size(), name) == 0) {
                was.resize(size > 0 ? size - 1 : 0);
                was_ = std::move(was);
            }
        }
        _putenv_s(name, pipe.c_str());
    }
    ~AgentSock() { _putenv_s(name, was_ ? was_->c_str() : ""); } // "" removes it
    AgentSock(const AgentSock&) = delete;
    AgentSock& operator=(const AgentSock&) = delete;
    AgentSock(AgentSock&&) = delete;
    AgentSock& operator=(AgentSock&&) = delete;

private:
    static constexpr const char* name = "SSH_AUTH_SOCK";
    std::optional<std::string> was_;
};

// SSH's wire forms (RFC 4251): a big-endian u32, and a string with its length first.
inline void put_u32(std::string& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((v >> shift) & 0xFF));
}
inline void put_string(std::string& out, std::string_view s) {
    put_u32(out, static_cast<std::uint32_t>(s.size()));
    out.append(s);
}
// Reads a string at `at` (moved past it); nullopt when `in` ends first.
inline std::optional<std::string_view> take_string(std::string_view in, std::size_t& at) {
    if (in.size() - at < 4) return std::nullopt;
    std::uint32_t n = 0;
    for (int i = 0; i < 4; ++i) n = (n << 8) | static_cast<unsigned char>(in[at + static_cast<std::size_t>(i)]);
    at += 4;
    if (in.size() - at < n) return std::nullopt;
    const std::string_view s = in.substr(at, n);
    at += n;
    return s;
}

// A throwaway ed25519 key: its public blob, its authorized_keys line, and signatures as an agent
// gives them ("ssh-ed25519" and the 64 bytes).
class Ed25519Key {
public:
    Ed25519Key() : key_(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), &EVP_PKEY_free) {
        REQUIRE(key_ != nullptr);
        std::array<unsigned char, 32> pub{};
        std::size_t len = pub.size();
        REQUIRE(EVP_PKEY_get_raw_public_key(key_.get(), pub.data(), &len) == 1);
        put_string(blob_, "ssh-ed25519");
        put_string(blob_, std::string_view(reinterpret_cast<const char*>(pub.data()), len));
    }
    [[nodiscard]] const std::string& blob() const { return blob_; }
    [[nodiscard]] std::string authorized_line() const {
        std::string b64(4 * ((blob_.size() + 2) / 3) + 1, '\0');
        const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(b64.data()),
                                      reinterpret_cast<const unsigned char*>(blob_.data()), static_cast<int>(blob_.size()));
        b64.resize(static_cast<std::size_t>(n));
        return std::format("ssh-ed25519 {} grab-test-agent\n", b64);
    }
    [[nodiscard]] std::optional<std::string> sign(std::string_view data) const {
        const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
        if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key_.get()) != 1) return std::nullopt;
        std::array<unsigned char, 64> sig{};
        std::size_t len = sig.size();
        if (EVP_DigestSign(ctx.get(), sig.data(), &len, reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 1) {
            return std::nullopt;
        }
        std::string out;
        put_string(out, "ssh-ed25519");
        put_string(out, std::string_view(reinterpret_cast<const char*>(sig.data()), len));
        return out;
    }

private:
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key_;
    std::string blob_;
};

// One key the agent holds, and what it calls it.
struct Held {
    const Ed25519Key* key = nullptr;
    std::string comment = "grab-test-agent";
};

// The agent: one client at a time on \\.\pipe\grab-test-agent-<pid>-<n>, each served until it hangs
// up. It holds `keys` in that order and signs with them, or as `how` says. Ends with the object.
class FakeAgent {
public:
    enum class How {
        signs,
        declines,      // a signature request gets a failure, as from a locked agent or a denied approval
        never_signs,   // and no answer at all: an approval nobody gives
        never_answers, // nor does the list
    };
    // Holding `key` alone (nullptr: none).
    explicit FakeAgent(const Ed25519Key* key, bool signs = true)
        : FakeAgent(key != nullptr ? std::vector<Held>{{.key = key}} : std::vector<Held>{}, signs ? How::signs : How::declines) {}
    explicit FakeAgent(std::vector<Held> keys, How how = How::signs) : keys_(std::move(keys)), how_(how) {
        static std::atomic<int> made{0};
        pipe_ = std::format(R"(\\.\pipe\grab-test-agent-{}-{})", GetCurrentProcessId(), ++made);
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        REQUIRE(stop_ != nullptr);
        listening_ = make_instance();
        REQUIRE(listening_ != INVALID_HANDLE_VALUE); // the pipe is there once the constructor returns
        thread_ = std::thread([this] { serve(); });
    }
    ~FakeAgent() {
        SetEvent(stop_);
        if (thread_.joinable()) thread_.join();
        CloseHandle(stop_);
    }
    FakeAgent(const FakeAgent&) = delete;
    FakeAgent& operator=(const FakeAgent&) = delete;
    FakeAgent(FakeAgent&&) = delete;
    FakeAgent& operator=(FakeAgent&&) = delete;

    [[nodiscard]] const std::string& pipe() const { return pipe_; }
    [[nodiscard]] int lists() const { return lists_.load(); }
    [[nodiscard]] int signatures() const { return signatures_.load(); }
    // Signatures asked for, given or not.
    [[nodiscard]] int asked() const { return asked_.load(); }
    // How often it was connected to.
    [[nodiscard]] int clients() const { return clients_.load(); }

private:
    [[nodiscard]] HANDLE make_instance() const {
        const std::wstring name(pipe_.begin(), pipe_.end());
        return CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0, nullptr);
    }
    // One overlapped call on `pipe` to its end, or false once the agent stops or the client hangs up.
    template <class Call>
    bool finish(HANDLE pipe, Call call, DWORD* moved = nullptr) {
        OVERLAPPED o{};
        o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (o.hEvent == nullptr) return false;
        DWORD n = 0;
        bool ok = call(&o) != FALSE;
        if (!ok && (GetLastError() == ERROR_IO_PENDING || GetLastError() == ERROR_PIPE_CONNECTED)) {
            if (GetLastError() == ERROR_PIPE_CONNECTED) {
                ok = true;
            } else {
                const std::array<HANDLE, 2> events{o.hEvent, stop_};
                if (WaitForMultipleObjects(2, events.data(), FALSE, INFINITE) == WAIT_OBJECT_0) {
                    ok = GetOverlappedResult(pipe, &o, &n, FALSE) != FALSE;
                } else {
                    CancelIoEx(pipe, &o);
                    GetOverlappedResult(pipe, &o, &n, TRUE);
                    ok = false;
                }
            }
        } else if (ok) {
            GetOverlappedResult(pipe, &o, &n, FALSE);
        }
        CloseHandle(o.hEvent);
        if (moved != nullptr) *moved = n;
        return ok;
    }
    bool read_all(HANDLE pipe, char* into, std::size_t size) {
        for (std::size_t got = 0; got < size;) {
            DWORD n = 0;
            if (!finish(pipe, [&](OVERLAPPED* o) { return ReadFile(pipe, into + got, static_cast<DWORD>(size - got), nullptr, o); }, &n) ||
                n == 0) {
                return false;
            }
            got += n;
        }
        return true;
    }
    bool write_all(HANDLE pipe, std::string_view bytes) {
        for (std::size_t sent = 0; sent < bytes.size();) {
            DWORD n = 0;
            if (!finish(pipe, [&](OVERLAPPED* o) {
                    return WriteFile(pipe, bytes.data() + sent, static_cast<DWORD>(bytes.size() - sent), nullptr, o);
                }, &n) || n == 0) {
                return false;
            }
            sent += n;
        }
        return true;
    }
    // The answer to one request (SSH agent protocol: 11 list, 13 sign; anything else 5, failure).
    [[nodiscard]] std::string answer(std::string_view request) {
        std::string body;
        if (!request.empty() && request[0] == 11) {
            ++lists_;
            if (how_ == How::never_answers) WaitForSingleObject(stop_, INFINITE);
            body.push_back(12);
            put_u32(body, static_cast<std::uint32_t>(keys_.size()));
            for (const auto& held : keys_) {
                put_string(body, held.key->blob());
                put_string(body, held.comment);
            }
        } else if (!request.empty() && request[0] == 13) {
            std::size_t at = 1;
            const auto blob = take_string(request, at);
            const auto data = take_string(request, at);
            ++asked_;
            if (how_ == How::never_signs) WaitForSingleObject(stop_, INFINITE);
            std::optional<std::string> sig;
            for (const auto& held : keys_) {
                if (how_ == How::signs && blob && data && *blob == held.key->blob()) sig = held.key->sign(*data);
            }
            if (sig) {
                ++signatures_;
                body.push_back(14);
                put_string(body, *sig);
            } else {
                body.push_back(5);
            }
        } else {
            body.push_back(5);
        }
        std::string out;
        put_u32(out, static_cast<std::uint32_t>(body.size()));
        return out + body;
    }
    void serve() {
        while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
            HANDLE pipe = std::exchange(listening_, INVALID_HANDLE_VALUE);
            if (pipe == INVALID_HANDLE_VALUE) return;
            if (!finish(pipe, [&](OVERLAPPED* o) { return ConnectNamedPipe(pipe, o); })) {
                CloseHandle(pipe);
                return; // stopped
            }
            ++clients_;
            // The next one listens before this one closes: the name never goes away between two
            // clients (a client finding none would take the agent for not running).
            listening_ = make_instance();
            for (;;) {
                std::array<char, 4> head{};
                if (!read_all(pipe, head.data(), head.size())) break;
                std::uint32_t n = 0;
                for (const char c : head) n = (n << 8) | static_cast<unsigned char>(c);
                if (n > 256 * 1024) break;
                std::string request(n, '\0');
                if (!read_all(pipe, request.data(), request.size())) break;
                if (!write_all(pipe, answer(request))) break;
            }
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
        if (listening_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(listening_, INVALID_HANDLE_VALUE));
    }

    std::vector<Held> keys_;
    How how_;
    std::string pipe_;
    HANDLE stop_ = nullptr;
    HANDLE listening_ = INVALID_HANDLE_VALUE;
    std::atomic<int> lists_{0};
    std::atomic<int> signatures_{0};
    std::atomic<int> asked_{0};
    std::atomic<int> clients_{0};
    std::thread thread_;
};

} // namespace grab::test
#endif
