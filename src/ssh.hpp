#pragma once

// grab's SSH connections (libssh2 on OpenSSL), replacing rclone's and ssh.exe's for the rclone
// replacement (RCLONE-REPLACEMENT.md). A Connection logs in once and then carries SFTP channels
// (sftp.hpp) and commands (find, md5sum) for as long as it stays open.
//
// Strict host keys: the server must prove a key grab's known_hosts holds for it; an unknown key or
// a changed one ends the connection before any secret is sent. Only modern algorithms are offered
// (OpenSSH's defaults: no SHA-1 MACs, no CBC or RC4 ciphers, no ssh-rsa or DSA host keys).
//
// Blocking: one thread per Connection, which no other thread touches.

#include "conn_budget.hpp"
#include "proxy.hpp"
#include "sftp.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct _LIBSSH2_SESSION;
struct _LIBSSH2_CHANNEL;

namespace grab::ssh {

struct Jump;
struct HeadRead;
struct About;     // ssh_words.hpp
struct LoginKeys; // the login's own keys, looked at once (ssh.cpp)
class AgentKeys;  // ssh_agent.hpp

// A Target's jump host (JUMPHOSTS.md): held through a pointer, as a Target holds it and a jump host
// is a Target itself, and compared by value, so two Targets are equal only when their jump hosts
// are too (Pools::get gives a server a new pool when its jump host's settings change). Empty: none.
class JumpRef {
public:
    JumpRef() = default;
    explicit JumpRef(Jump jump);
    [[nodiscard]] explicit operator bool() const { return jump_ != nullptr; }
    [[nodiscard]] const Jump& operator*() const { return *jump_; }
    [[nodiscard]] const Jump* operator->() const { return jump_.get(); }
    [[nodiscard]] bool operator==(const JumpRef& other) const;

private:
    std::shared_ptr<const Jump> jump_;
};

struct Target {
    std::string host;
    int port = 22;
    std::string user;
    std::filesystem::path known_hosts; // grab's: the server's key must be in it
    // How to log in: the Windows OpenSSH agent, a key file (OpenSSH or PEM format) or a key
    // itself (key_pem: the same text, as an imported stored_key; a key file's passphrase goes
    // for it too), or a password (also answers keyboard-interactive prompts). Secrets stay in
    // memory.
    bool agent = false;
    // Which of the agent's keys (ADD-SERVER.md 5.2, agent_offer): the one whose public half is beside
    // this file, where the agent holds it (else all of them); or only the one of this fingerprint
    // ("SHA256:..."): without it in the agent, the login ends on this PC, whatever else is above.
    std::filesystem::path agent_key_file;
    std::string agent_key;
    std::filesystem::path key_file;
    std::string key_pem;
    std::string key_passphrase;
    std::string password;
    // The server's connection settings, as engine::ssh_target takes them (grab.conf's bind,
    // connect_timeout and io_timeout, else common_flags' --bind, --contimeout and --timeout,
    // review G189; then the command's flags after `--`): the local address to connect from
    // (empty: any) and which setting named it, for messages ("bind in [Main]"), the time to reach
    // the server and any single wait after that. A time of 0 is no limit.
    std::string bind;
    std::string bind_from = "--bind";
    std::chrono::milliseconds connect_timeout{30'000};
    std::chrono::milliseconds timeout{30'000};
    // The socket's send buffer (SO_SNDBUF) in bytes; 0: the system's, which Windows grows as the
    // link needs. Set only by the upload checks (UPLOADS.md chunk 0), which compare the two.
    int send_buffer = 0;
    // The proxy the server is reached through (PROXIES.md; none: directly). Its password stays in
    // memory as the login's does. `bind` then applies to the connection to the proxy, and
    // connect_timeout covers the proxy's handshake and its own connection to the server too. A
    // proxy that fails fails the connection: nothing is tried directly.
    proxy::Proxy proxy;
    // The jump host the server is reached through (JUMPHOSTS.md; none: directly or through
    // `proxy`, never both): its own login carries this connection in a direct-tcpip channel
    // (jump.hpp), the server's name goes to it as written and is never looked up here, and
    // connect_timeout covers the onward hop, from its login being ready until the channel is
    // open. `bind` belongs to the jump host's Target. A jump host that fails fails the connection:
    // nothing is tried directly.
    JumpRef jump;
    bool operator==(const Target&) const = default;
};

// A jump host: the saved server's name, for messages ("the jump host Main"), how grab logs in to it,
// as it does on its own (its host key, login, proxy, bind and time limits), and the server that
// goes through it, for messages that name both ("[Box] goes through Main, ..."; empty: none named).
struct Jump {
    std::string name;
    Target target;
    std::string server;
    bool operator==(const Jump&) const = default;
};

inline JumpRef::JumpRef(Jump jump) : jump_(std::make_shared<const Jump>(std::move(jump))) {}
inline bool JumpRef::operator==(const JumpRef& other) const {
    if (!jump_ || !other.jump_) return jump_ == other.jump_;
    return jump_ == other.jump_ || *jump_ == *other.jump_;
}

// Whether `t` goes through anything (a proxy or a jump host) rather than straight to the server:
// the handshake's "closed before the banner" rule and the login log's route (JUMPHOSTS.md 3.1).
[[nodiscard]] bool routed(const Target& t);
// The login for the log and the texts beside a server's name: "dragon@65.21.224.123:39909".
[[nodiscard]] std::string login_said(const Target& t);
// The route for the log and -v, never a password: "directly", "through the SOCKS5 proxy
// alice@127.0.0.1:9050", "through the jump host Main (dragon@65.21.224.123:39909)".
[[nodiscard]] std::string route_said(const Target& t);
// "the jump host Main (dragon@65.21.224.123:39909)".
[[nodiscard]] std::string jump_said(const Jump& jump);

// What a login agreed with its server (libssh2_session_methods), as Test shows it: the key exchange,
// the host key's algorithm, the cipher (the server's way to grab, which libssh2 picks from the same
// list as the other way) and its integrity, the MAC: empty where the cipher carries its own
// (chacha20-poly1305, AES-GCM: aead_cipher), as libssh2 then uses no MAC whatever it names.
struct Agreed {
    std::string kex;
    std::string host_key;
    std::string cipher;
    std::string mac;
    bool operator==(const Agreed&) const = default;
};
// Whether `cipher` authenticates its own packets, so that no MAC is used beside it.
[[nodiscard]] bool aead_cipher(std::string_view cipher);

// Which step of a login failed, where a jump host's messages need it (JUMPHOSTS.md 3.13): its host
// key (not pinned, changed, of a kind grab can't check), the login itself, or anything else.
enum class LoginStep { other, host_key, login };

// Where a failure is (ADD-SERVER.md 5.6): on this PC (nothing reached the server's login: the agent,
// a key file), reaching the server (the connection, its hello, its host key), the login itself, or what
// grab needs once it is logged in (SFTP, a folder it can list).
enum class Stage { this_pc, reach, login, after_login };

// What failed, as far as grab tells it apart (5.6's rows; ssh_words.hpp has their words). A pool
// reads it (5.9): what the server counted, and what it answers every try with, are remembered for
// every caller (held); a failure on this PC never is, so the next try works once the agent holds keys
// or the key file is there.
enum class Kind {
    other, // not told apart
    // On this PC: nothing was offered to the server's login.
    no_secret,         // no agent, key or password to log in with
    agent_unreachable, // no SSH agent answered (Pageant, the pipe SSH_AUTH_SOCK names, OpenSSH's own)
    agent_empty,       // the agent holds no keys
    agent_key_missing, // the agent doesn't hold the one key the server uses (Target::agent_key)
    agent_wont_sign,   // the server took one of the agent's keys, but the agent didn't sign (locked, denied)
    key_unreadable,    // the key file can't be read
    key_public,        // it is a public key
    key_on_device,     // it is a FIDO key's, which signs nothing without the device
    key_unusable,      // it isn't a private key libssh2 reads
    passphrase_needed, // the key is protected, and no passphrase was given
    passphrase_wrong,  // the passphrase doesn't open the key
    // The login: the server said no, and may count it toward a ban (fail2ban, MaxAuthTries).
    password_refused,
    password_expired,   // right, but it has to be changed before it logs in
    more_than_password, // keyboard-interactive asked more than one hidden prompt: those got empty answers
    key_refused,        // the key file's or the stored key's
    agent_keys_refused,
    too_many_tries, // the server ended the login itself after refusing in it (too_many)
    // The login, with nothing the server counts.
    no_password_method, // the server lists neither "password" nor keyboard-interactive: none was sent
    // After the login.
    no_sftp,         // the server refused its SFTP subsystem to the account
    home_unreadable, // a Test couldn't list the home folder
    // Reaching the server: the connection (ssh_words.hpp has the words of these).
    no_such_name,       // the server's name isn't known
    lookup_failed,      // its name couldn't be looked up: this PC's DNS didn't answer, or there is no network
    connection_refused, // nothing listens there, or this PC is held off
    no_answer,          // no address of it answered in time
    no_route,           // this PC has no way to its network
    // Reaching the server: what it said before its hello.
    not_ssh,      // it answered, but not as an SSH server
    closed_early, // it closed before a word
    silent,       // it took the connection and said nothing
    turned_away,  // it said why and closed (OpenSSH's login gate)
    not_reached_onward, // the proxy or the jump host was reached, but not the server behind it
    nothing_in_common, // no host key type, key exchange or cipher both sides know
    // Reaching the server: its host key.
    host_key_untrusted,
    host_key_changed,
    host_key_unsupported,
};

// A failure (5.6), carried in an Error and by a host-key scan: its stage and kind, and its words
// where grab has them: `what` happened in one sentence, a `hint` of what to check or do, the form's
// `field` it is about ("host", "port", "jump"; "" none), and in `detail` the library's or Windows'
// own text and codes, for grab.log and the window's Details line. `jump`: the saved jump host whose own
// login it is; "" for the server's.
struct Problem {
    Stage stage = Stage::reach;
    Kind kind = Kind::other;
    std::string what{};
    std::string hint{};
    std::string field{};
    std::string detail{};
    std::string jump{};
    bool operator==(const Problem&) const = default;
};

// Whether the server saw a failed login it may count toward a ban: a refused or expired password, a
// refused key or agent keys, too many tries, or prompts answered empty.
[[nodiscard]] bool server_counted(Kind kind);
// Whether the server's key keeps grab off it: another one than the trusted one, or a kind grab can't check.
// Host key… on its card, or `grab server trust`, puts it right.
[[nodiscard]] bool about_host_key(Kind kind);
// Whether a pool remembers it for every caller until a Test logs in, a click asks for one more login
// (Pool::try_again), Trust or a save (5.9): what the server counted, and what it answers every try
// with (no password method, a host key that changed or that grab can't check), as each try is a
// connection. Never a failure on this PC, nor a host key not trusted yet, which never connects.
[[nodiscard]] bool held(const Problem& problem);

// Whoever waits for a connection (ADD-SERVER.md 5.3): how it gives up, and what it is told meanwhile.
struct Watch {
    // Cancel: once requested, the wait under way ends within a quarter of a second (the name's lookup, the
    // connect, a proxy's handshake, a jump host's tunnel, the SSH handshake) with cancelled_error(). The
    // thread that made a socket closes it, never the one that asks. The login itself, once begun, goes on to
    // its end: what the server answers to it counts there, and is remembered here.
    std::stop_token stop;
    // Told on the connecting thread which address, as numbers, is tried now, when the name has several.
    std::function<void(const std::string& address)> trying;
    // A login of the program's own: one refused in this run, on whatever path, isn't made again until someone
    // acts, and two with the same details aren't refused beside each other (login_turn.hpp).
    bool once = false;
    // The keys trusted for the server, as known_hosts' text in place of Target::known_hosts' file: a login test
    // before a save goes by the ones just trusted, which nothing has written yet (server_ops::try_login). They
    // are checked as the file's are. An argument of the open rather than a field of Target, whose equality picks
    // a server's pool (Pools::get); a jump host's own login goes by the file, never by these.
    std::optional<std::string> known_hosts{};
};

// How the login sends a password (5.9: once): by "password" when the server lists it, else by
// keyboard-interactive when it lists that, else not at all. `methods`: the server's list, comma-separated.
enum class PasswordWay { none, password, keyboard_interactive };
[[nodiscard]] PasswordWay password_way(std::string_view methods);
// A keyboard-interactive prompt as the server sent it (echo: what is typed shows).
struct Prompt {
    std::string_view text;
    bool echo = false;
};
// Whether a keyboard-interactive round's prompts get the password: only the first round that asks
// anything (`round` counts those from 1), asking one thing that hides what is typed. Any other gets
// empty answers: a one-time code, a new password or a second step is never answered with it. A round
// with no prompts asks nothing.
[[nodiscard]] bool password_answers(int round, std::span<const Prompt> prompts);
// The kind of a failed public-key try (an agent's key, a key file, the stored key), from libssh2's
// code and words: the server's no (key_refused, or agent_keys_refused for the agent's), the agent not
// signing a key the server took (agent_wont_sign), a key file that can't be decoded or doesn't sign
// (key_unusable: key_file::look says why), else other (the link failed).
[[nodiscard]] Kind key_failure(int rc, std::string_view message, bool agent);
// The kind of a failed password try (`keyboard_interactive`: that way; `asked_more`: a prompt got an
// empty answer), from libssh2's code and words: the server's no, else other (the link failed).
[[nodiscard]] Kind password_failure(int rc, std::string_view message, bool keyboard_interactive, bool asked_more);

// How a server ended a connection by itself, with SSH's own message for it (SSH_MSG_DISCONNECT): its
// reason code and its words, as it sent them but cut at disconnect_most bytes. From outside grab: said
// through local::outside_text only (ssh_words.hpp).
struct Disconnect {
    int reason = 0;
    std::string words{};
    bool operator==(const Disconnect&) const = default;
};
inline constexpr std::size_t disconnect_most = 512;
// What libssh2's disconnect callback was given; `message` may be null.
[[nodiscard]] Disconnect disconnect_of(int reason, const char* message, int length);
// Whether it is a server's end of a login with too many tries: "Too many authentication failures"
// (OpenSSH's MaxAuthTries), whatever its case.
[[nodiscard]] bool too_many(const Disconnect& d);

// What a login that failed came to, before it is words (ssh_words.hpp).
struct LoginFacts;

// Why a connection failed, in the terms conn_budget uses: refused (the server turned it away
// before the login: MaxStartups, a full Storage Box; try again later), fatal (trying again can't
// help: unknown or changed host key, login refused), other (network, timeouts).
struct Error : std::runtime_error {
    Error(budget::Failure kind, const std::string& what, std::optional<budget::Failure> proxied = std::nullopt,
          LoginStep step = LoginStep::other)
        : std::runtime_error(what), kind(kind), proxied(proxied), step(step) {}
    // One with its words (ssh_words.hpp): `problem.what` is what it says.
    Error(budget::Failure kind, Problem problem)
        : std::runtime_error(problem.what), kind(kind), step(LoginStep::other), problem(std::move(problem)) {}
    budget::Failure kind;
    // Set on a `refused` that came through a proxy (PROXIES.md 3.4): the proxy turned grab away
    // (SOCKS 02, HTTP 403/405), or closed the connection before it answered, or the tunnel closed
    // before the server said anything. A proxy or a server behind it that caps its connections
    // looks like that, and so does a server that is down (ssh -D answers success before it
    // connects): refused while another connection to the server is open, else this kind (fatal
    // for a proxy that doesn't allow the server, other for a closed connection). The same for a
    // jump host (JUMPHOSTS.md 3.6): no room for another channel there, or the tunnel closing
    // before the server said anything while the jump host's login stays up.
    std::optional<budget::Failure> proxied;
    LoginStep step; // which step of the login failed, for the jump host's messages
    // On a `refused`, what a pool's rule needs of it (LIMITS.md 3.3): who turned grab away, whether
    // the server's hello hadn't come yet, and the server's words before it closed (plain text). Any
    // failure of a jump host's is From::jump_host (a pool doesn't remember what jump.cpp does).
    budget::From from = budget::From::server;
    bool before_hello = false;
    std::string said;
    bool ended = false; // the server ended the handshake itself, by SSH's own message: `said` are its words
    // A pool's own "not now" (Pool::acquire): no login was made, the pool holds its logins back for a
    // while (after a refusal, or over a limit it just learned). A caller treats it as a refusal; it is
    // never reported or counted as one.
    bool not_now = false;
    // A refusal through a proxy or jump host with nothing of the pool's open, while another grab
    // was connected to the server (Pool::others_connected; its words say so): it may pass once that
    // grab is done, so it isn't kept for the next callers (Pool::acquire_remembered).
    bool beside_others = false;
    // Its stage and kind (ADD-SERVER.md 5.6), where grab tells them apart: a pool remembers what
    // held() says (Pool::Remembered).
    Problem problem;
    // Thrown by a pool from its memory (Pool::Remembered), or by a jump host's kept refusal
    // (jump::tunnel): no login was made for it.
    bool remembered = false;
    // Nobody waits for it any more (Watch::stop): nothing failed, so nothing is learned from it.
    bool cancelled = false;
    // On a login the server ended: what it came to, so that another path to the same server (a jump host's
    // own login, and the server's) says the one refusal in its own words (login_error).
    std::shared_ptr<const LoginFacts> login;
    // When the login was refused, on a failure that is remembered (held): the login's own error and
    // each one thrown from memory say the same time, which tells one refusal from the next.
    std::optional<std::chrono::system_clock::time_point> refused_at;
};

// `e`'s Problem, with the Error's own words in `what` where it has none.
[[nodiscard]] Problem problem_of(const Error& e);
// `e`, about the form's `field` (Problem::field): the proxy's, whose errors have no words of their own there.
[[nodiscard]] Error about_field(Error e, std::string_view field);
// Why the login of `target` can't work on this PC, whatever the server answers: the check every connection makes
// before it connects, for whoever would ask the server something else first. nullopt: one of its ways can. `stop`:
// ends the wait for an agent that doesn't answer (it is unreachable then).
[[nodiscard]] std::optional<Problem> stuck_here(const Target& target, const About& about, const std::stop_token& stop);

// A login refused in a way that is remembered for every caller (held), as it goes from the
// connection that met it to who says it: the queue's rows and its one notification, the command,
// Browse, previews and Play.
struct Refused {
    Problem problem;
    budget::From from = budget::From::server; // jump_host: the login of the server's jump host
    std::chrono::system_clock::time_point at; // Error::refused_at
    std::string what;                         // the error's words
    bool remembered = false;                  // thrown from memory: no login was made for it
    bool operator==(const Refused&) const = default;
};
// `e` as one; nullopt for any other failure.
[[nodiscard]] std::optional<Refused> refused_login(const Error& e);

// A command's result: what it wrote to stdout and stderr (each cut at the limit given, `cut`
// then set) and its exit status (-1 when the server didn't say).
struct Output {
    std::string out, err;
    int status = -1;
    bool cut = false;
};

// How Connection::exec runs a command.
struct ExecOptions {
    // Each piece of stdout as it arrives (valid during the call); false stops the command
    // (ExecFailure::too_much). Without one, stdout is read and thrown away.
    std::function<bool(std::string_view)> out;
    std::uint64_t out_limit = 0;                    // stdout bytes it may send (0: no cap), then it's stopped
    std::size_t err_limit = std::size_t{64} * 1024; // stderr kept; the rest is read and thrown away
    std::stop_token stop;                           // looked at least once a second
    std::chrono::milliseconds deadline{0};          // for the whole command (0: none)
    // While the server sends nothing, a keepalive goes out this often (libssh2 sends at most one
    // every 2 s). Each gets an answer, so a link that has sent nothing for `dead_after` is dead:
    // a silent but live command is never taken for one.
    std::chrono::milliseconds keepalive{15'000};
    std::chrono::milliseconds dead_after{45'000};
};

// A command that ran to its end.
struct ExecResult {
    std::string err;             // the first err_limit bytes of stderr
    bool err_cut = false;        // there was more
    int status = -1;             // exit status, or -1 (a signal ended it, or the server sent none)
    std::string signal;          // the signal that ended it ("TERM"), if one did
    std::uint64_t out_bytes = 0; // stdout bytes, every one given to `out`
};

// Why a command didn't run to its end. After `refused` the connection is as it was. After the
// others the command was told to end (SIGTERM, which OpenSSH delivers since 7.9) and its channel
// dropped without waiting for it, so the connection isn't used again (Connection::dropped).
enum class ExecFailure {
    refused,  // the server refused the exec request (an SFTP-only account) or a channel for it
              // (MaxSessions 1): SFTP still works
    stopped,  // the stop token
    deadline, // ExecOptions::deadline passed
    too_much, // stdout passed out_limit, or `out` said stop
};
struct ExecError {
    ExecFailure kind = ExecFailure::refused;
    std::string message;
    std::string err; // stderr until then
};

class Connection {
public:
    // Connects, checks the host key, logs in. Throws Error. `server`: the saved server's name, for the
    // words of a server that can't be reached ("Box (u123@box.example:23) didn't answer within 30 s");
    // empty: its host alone. `watch`: whoever waits for it. `edit`: the saved server to edit when its login
    // can't work on this PC, for a jump host's own login, whose words don't say its name (About::edit).
    explicit Connection(const Target& target, std::string_view server = {}, const Watch& watch = {}, std::string_view edit = {});
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // A channel running the server's SFTP subsystem, for an sftp::Client. It must be destroyed
    // before its Connection. Throws Error.
    [[nodiscard]] std::unique_ptr<sftp::Channel> open_sftp();
    // Runs `command` through the server's shell. Its stdin ends at once (EOF right after the exec
    // request), so a command reading it ends instead of waiting forever: cat, or the sftp-server
    // an internal-sftp account runs for any command. Throws Error when the link fails or goes
    // dead; the connection is dropped then too.
    [[nodiscard]] std::expected<ExecResult, ExecError> exec(std::string_view command,
                                                            const ExecOptions& options = {});
    // exec, collected and read to the end. Throws Error, also when the server refuses it.
    [[nodiscard]] Output run(std::string_view command, std::size_t limit = 64 * 1024 * 1024);
    // A command was cut short on it or its link failed: it isn't used any more (a pooled
    // Session isn't reused).
    [[nodiscard]] bool dropped() const { return dropped_; }
    // Sends the server a keepalive that wants no answer, for a login kept idle: it refreshes a NAT's
    // or firewall's state, and on a link that died silently TCP gives up while it idles, so the
    // next request fails at once instead of after the session's timeout. false: the send failed
    // (the connection is dropped).
    bool keepalive();

    // What was agreed, for -v: "curve25519-sha256 ssh-ed25519 chacha20-poly1305@openssh.com".
    [[nodiscard]] std::string algorithms() const;
    // The same one by one, for Test (SETTINGS.md 3.3).
    [[nodiscard]] Agreed agreed() const;
    // Bytes received on the socket so far (SSH framing included).
    [[nodiscard]] std::uint64_t received() const { return wire_.received.load(std::memory_order_relaxed); }
    // How long the connect, key exchange and login took.
    [[nodiscard]] std::chrono::milliseconds login_time() const { return login_time_; }
    // The server's hello, its first line: "SSH-2.0-OpenSSH_10.6p1 Debian-5" (plain text, for the
    // log and a pool's rule, LIMITS.md 3.3).
    [[nodiscard]] const std::string& hello() const { return hello_; }
    // The server let grab in when it was only asked which ways to log in it takes (SSH's "none"): the
    // password wasn't sent.
    [[nodiscard]] bool without_password() const { return without_password_; }

    // For a jump host's pump (jump.cpp): the login's session and socket, which the caller then
    // owns, drives from the thread that logged in (it repoints the session's callbacks and their
    // abstract first), frees and closes (close_tracked_socket); the Connection is left empty.
    struct Released {
        _LIBSSH2_SESSION* session = nullptr;
        std::uintptr_t socket = ~std::uintptr_t{0};
        std::uint64_t received = 0;
    };
    [[nodiscard]] Released release();

    // The socket under a session as grab reads it, in a login and in a scan's handshake: libssh2's
    // receive and send callbacks reach it through the session's abstract.
    //
    // What comes before the server's hello is whole is taken in reads of up to head_read bytes rather
    // than libssh2's one byte at a time, each waiting as the bytes come: a server that writes its
    // words ("Not allowed at this time") and closes without reading grab's hello resets the
    // connection, and Windows drops what was received and not read yet when the reset comes
    // (LIMITS.md 3.3, 8). libssh2 gets the bytes in order from `piece`; once the hello is in (or
    // head_most bytes came without one), reads go to it straight.
    struct Wire {
        Connection* login = nullptr; // for the login's prompts; none in a scan
        std::atomic<std::uint64_t> received{0};
        // The last socket call brought something: what the login does next is this PC's (the agent's
        // signature) rather than the server's answer, whose wait first finds nothing to read.
        std::atomic<bool> heard{false};
        bool lost = false; // a socket read saw the server close, or a send or read failed
        int error = 0;     // ... with this code (0: the server's clean close)
        std::string piece;      // the last read, from `given` on not handed to libssh2 yet
        std::size_t given = 0;
        std::string kept;       // every byte up to the hello, at most head_most
        bool done = false;
        // A read before the hello waits until then at most (the session's time from the handshake on;
        // max: no limit).
        std::chrono::steady_clock::time_point until = std::chrono::steady_clock::time_point::max();
        std::stop_token stop; // Watch's: such a read gives up then too
        std::optional<Disconnect> ended; // the server's own end of the connection, once it came
        HeadRead* first = nullptr; // Windows: the first read, posted before grab's hello went out
        // The socket call that just failed: -EAGAIN when it only has to wait, else the link is lost.
        long long failed();
    };

private:
    void open(const Target& target, std::string_view server, const Watch& watch, std::string_view edit);
    void close();
    // Throws failure(kind, what).
    [[noreturn]] void fail(budget::Failure kind, std::string_view what) const;
    // Error: `what`, then libssh2's last error.
    [[nodiscard]] Error failure(budget::Failure kind, std::string_view what) const;
    void check_host_key(const Target& target, const About& about, std::string_view known_hosts_text);
    void log_in(const Target& target, const About& about, AgentKeys& agent, LoginKeys& keys, const std::stop_token& stop);

    std::uintptr_t socket_ = ~std::uintptr_t{0};
    _LIBSSH2_SESSION* session_ = nullptr;
    std::string password_; // the session's abstract points here (keyboard-interactive)
    // Keyboard-interactive's rounds that asked something, and whether one got empty answers
    // (password_answers).
    int kbdint_rounds_ = 0;
    bool kbdint_more_ = false;
    std::vector<std::string> kbdint_prompts_; // that round's, as the server sent them
    bool without_password_ = false;
    Wire wire_;
    std::chrono::milliseconds login_time_{0};
    std::string hello_;
    // The server as its messages name it after the login (About).
    std::string server_;
    std::string user_;
    std::string host_;
    int port_ = 22;
    bool dropped_ = false;
    bool jumped_ = false; // the socket is a tunnel's near end (jump::ended knows why it ended)
    // Through a jump host, what its channels and commands say when that login was lost
    // (jump::lost_text) rather than the generic failure.
    std::string jump_lost_;
    friend struct SessionAccess;
};

// The channel a command runs on, as exec drives it: an SSH channel, or a fake in tests. No call
// waits except wait(); those that fail throw Error.
class CommandChannel {
public:
    virtual ~CommandChannel() = default;
    // Opens the channel and sends the exec request: true once the command runs, false when the
    // server refused it or the channel, nullopt while that isn't known yet.
    [[nodiscard]] virtual std::optional<bool> start(std::string_view command) = 0;
    // What the server said when it refused: "Channel open failure (connect failed)" for the
    // channel; empty for the exec request, whose refusal carries no reason.
    [[nodiscard]] virtual std::string refusal() = 0;
    // Ends the command's stdin: false when it couldn't go out yet (call again).
    [[nodiscard]] virtual bool send_eof() = 0;
    // Bytes of stdout (stderr if `err`) that are there now; 0 when none are.
    [[nodiscard]] virtual std::size_t read(bool err, std::span<char> buffer) = 0;
    // The output ended (EOF) and every byte of it was read.
    [[nodiscard]] virtual bool ended() = 0;
    // Closes the channel after ended() or a refused start: true once the server closed its side
    // too. Then the exit status (-1 when there is none) and the signal that ended the command.
    [[nodiscard]] virtual bool close() = 0;
    [[nodiscard]] virtual int exit_status() = 0;
    [[nodiscard]] virtual std::string exit_signal() = 0;
    // Asks the server to end the command with SIGTERM.
    virtual void terminate() = 0;
    // Lets go of the channel without waiting for the command; the connection isn't used again.
    // `dead`: the link is gone, so nothing more is sent or awaited on it.
    virtual void drop(bool dead) = 0;
    // A keepalive, which the server answers (OpenSSH: REQUEST_FAILURE, traffic all the same).
    virtual void keepalive() = 0;
    // Bytes received on the connection so far.
    [[nodiscard]] virtual std::uint64_t received() = 0;
    // Waits at most `most` for the server to send something.
    virtual void wait(std::chrono::milliseconds most) = 0;
};

// Connection::exec's loop, over any channel (exposed for tests).
[[nodiscard]] std::expected<ExecResult, ExecError> run_command(CommandChannel& channel, std::string_view command,
                                                               const ExecOptions& options);

// Algorithms offered, best first (exposed for tests and -v).
inline constexpr std::string_view kex_algorithms =
    "mlkem768x25519-sha256,curve25519-sha256,curve25519-sha256@libssh.org,ecdh-sha2-nistp256,ecdh-sha2-nistp384,"
    "ecdh-sha2-nistp521,diffie-hellman-group-exchange-sha256,diffie-hellman-group16-sha512,"
    "diffie-hellman-group18-sha512,diffie-hellman-group14-sha256";
inline constexpr std::string_view cipher_algorithms =
    "chacha20-poly1305@openssh.com,aes128-gcm@openssh.com,aes256-gcm@openssh.com,aes128-ctr,aes192-ctr,aes256-ctr";
inline constexpr std::string_view mac_algorithms =
    "hmac-sha2-256-etm@openssh.com,hmac-sha2-512-etm@openssh.com,hmac-sha2-256,hmac-sha2-512";

// The host key algorithms to ask for, from the key types known_hosts holds for host:port
// ("[host]:port" lines, or "host" for port 22): the server then proves a key grab has.
// Empty when none is pinned.
[[nodiscard]] std::string pinned_algorithms(std::string_view known_hosts_text, std::string_view host, int port);

// ---- host keys -------------------------------------------------------------------------------

// A server's public host key, as a scan read it.
struct HostKey {
    std::string type;        // the type the key names itself: "ssh-ed25519", "ecdsa-sha2-nistp521", "ssh-rsa"
    std::string key;         // its blob in base64, as known_hosts holds it
    std::string fingerprint; // "SHA256:...", as ssh-keygen -l shows it
    bool operator==(const HostKey&) const = default;
};

// The type a public key blob names (its first field: "ssh-rsa" for an RSA key, whichever
// signature was agreed); empty when it names none.
[[nodiscard]] std::string key_type(std::string_view blob);
// Takes the first string of `in`, SSH's own form (RFC 4251, 5): its length in 4 bytes, then its bytes.
// nullopt, `in` as it was, when it doesn't begin with a whole one.
[[nodiscard]] std::optional<std::string_view> take_string(std::string_view& in);
// Starts Winsock and libssh2, once for the program: every connection does, and whoever only uses
// libssh2 for something on this PC (a key file, the agent).
void start_library();
// "SHA256:" and the blob's SHA-256 in base64 without padding, as ssh-keygen -l shows it.
[[nodiscard]] std::string fingerprint(std::string_view blob);
// The HostKey of a blob; nullopt when it names no type.
[[nodiscard]] std::optional<HostKey> host_key(std::string_view blob);
// The known_hosts line that pins `key` for host:port: "[host]:port type key", the plain host for
// port 22, never hashed, so rclone's Go knownhosts and OpenSSH read it as well as grab.
[[nodiscard]] std::string known_host_line(std::string_view host, int port, const HostKey& key);

// What known_hosts says of the key a server at host:port presented, as a login checks it
// (libssh2's matching: "[host]:port", then the plain host; hashed names too).
enum class KnownHost {
    match,    // a pin of this type holds this key
    mismatch, // a pin of this type holds another key: the key changed
    unknown,  // nothing of this type is pinned (or the type isn't one grab checks)
};
[[nodiscard]] KnownHost check_known_host(std::string_view known_hosts_text, std::string_view host, int port,
                                         std::string_view blob);

// Pauses before each new try of a login the server turned away, for a caller a person waits on (Browse,
// a search, a list, a Test: Pool::acquire's `retry_refused`), and of a host-key scan's handshakes: a busy
// server, such as a full Storage Box, doesn't fail it at once.
inline constexpr std::array<std::chrono::milliseconds, 4> interactive_retry{
    std::chrono::milliseconds{500}, std::chrono::milliseconds{1000}, std::chrono::milliseconds{2000},
    std::chrono::milliseconds{4000}};

// Of a name with several addresses, each but the last is waited for this long at most (less when
// connect_timeout is shorter), the last one all of connect_timeout: a dead first address, such as an IPv6
// one with no route, doesn't take it all. One that took a connection of the same scan has all of it
// too, wherever it comes. Through a proxy connect_timeout covers them all.
inline constexpr std::chrono::seconds address_wait{10};

// The host key algorithms a scan asks for, best first: one handshake gets the first of them the
// server has, the next one the first of those left, and so on.
inline constexpr std::array<std::string_view, 6> scan_algorithms{
    "ssh-ed25519",         "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384",
    "ecdsa-sha2-nistp521", "rsa-sha2-512",        "rsa-sha2-256"};

// One scanning handshake's outcome: the blob of the host key the server showed for `offer`, else
// why not; `no_match` when libssh2 says it ended for want of an algorithm both sides know, which it
// also says of a link that went meanwhile (`lost`). `problem`: its words where grab has them
// (ssh_words.hpp), else (Kind::other, no detail) libssh2's in `what`. `turned_away`: the server took the
// connection and closed it, which may pass. Never for the way to it: a jump host that turns grab away has
// been tried again by itself, and a proxy's refusal is its answer (as a pool takes them).
struct ShakeError {
    bool no_match = false;
    bool lost = false;
    Problem problem;
    bool turned_away = false;
};
using Shake = std::function<std::expected<std::string, ShakeError>(std::string_view offer)>;

// How a scan reaches the server: from the server's `bind` address (empty: any; `bind_from` names
// the setting in messages) within its connect_timeout, then each wait within its io_timeout (nullopt:
// a Target's own times, as a login's), through its proxy or its jump host (none: directly), as its
// connections do. Through a jump host each
// handshake is a channel of the one jump-host login (JUMPHOSTS.md 3.4).
struct Reach {
    std::string bind;
    std::string bind_from = "--bind";
    std::optional<std::chrono::milliseconds> connect_timeout;
    std::optional<std::chrono::milliseconds> io_timeout{};
    proxy::Proxy proxy;
    JumpRef jump;
    // The saved server the keys are read for and its login, for messages, as Connection says them
    // (Trust); empty: the host as typed (Add's and Edit's form).
    std::string server{};
    std::string user{};
};

// Every host key `host`:`port` has of the types grab checks (scan_algorithms), read without a
// login and without looking at any known_hosts: handshakes one after another, each offering the
// algorithms whose key wasn't found yet (an RSA key covers both rsa-sha2 ones); the first one the
// server can't agree on ends the scan (Main: 2 handshakes, a Storage Box 4, at most 6). Each waits as
// a login does (`reach`'s times); an address of the server's that took one is tried first by the next.
// One that is turned away (closed before the server showed a key, with its words or without) is tried
// again after `pauses`, all of them for the whole scan, not for each handshake. `watch`: its stop ends
// the scan ("cancelled") in every wait. Nothing is written. An error when no key could be read (the
// server has only key types or key exchanges grab doesn't support: SHA-1 ssh-rsa, DSA, old
// Diffie-Hellman) or a handshake fails for another reason: a server that can't be reached, or that
// isn't an SSH server, in a connection's own words (its Problem); anything else after "can't read the
// host keys of ...". `what` is never empty.
[[nodiscard]] std::expected<std::vector<HostKey>, Problem> scan_host_keys(const std::string& host, int port,
                                                                         const Watch& watch = {},
                                                                         const Reach& reach = {},
                                                                         std::span<const std::chrono::milliseconds> pauses =
                                                                             interactive_retry);
// The same over any handshake (exposed for tests); `where` ("host:port") is for messages, and nothing is
// tried again without `pauses`.
[[nodiscard]] std::expected<std::vector<HostKey>, Problem>
scan_host_keys(const Shake& shake, std::string_view where, const std::stop_token& stop = {},
               std::span<const std::chrono::milliseconds> pauses = {});

// How the connections find and reach a server, for the tests, which never depend on this PC's own
// network (set_network): what a name's lookup and the connect to one of its addresses end with.
// nullopt, or a function that isn't set: as the system does it. Lookups are asked on a thread of their
// own, which goes on by itself when whoever waits for it gives up.
struct Network {
    struct Looked {
        int error = 0;                      // getaddrinfo's code; 0: `addresses`
        std::vector<std::string> addresses; // as numbers, in the order they are tried
    };
    std::function<std::optional<Looked>(const std::string& name)> look_up;
    struct Dialled {
        int error = 0;                       // the system's code; 0: no answer within the time
        std::chrono::milliseconds waited{0}; // how long it took
    };
    // `limit`: the time it may take (0: as long as the system tries).
    std::function<std::optional<Dialled>(const std::string& address, int port, std::chrono::milliseconds limit)> dial;
    std::function<bool()> online; // whether this PC has a network at all, asked when a name isn't found
};
void set_network(Network network); // {}: the system's own again

// The program is closing (grab-gui leaving, for an update too): every connection's socket is cut
// now, so a connect, a login, a read or a command blocked on one fails at once, and so does every
// connection tried after this, with Error(fatal, closing_text). No thread is left holding the exit
// for a server that doesn't answer: a login stuck in the handshake waited out io_timeout, and the
// Restart Manager gave up on grab-gui meanwhile (RCLONE-REPLACEMENT.md, Phase 9 chunk E). Any
// thread; it lasts for the rest of the program (tests end it with allow_connections, once every
// socket closed so was given to close_tracked_socket by its owner, or never will be).
void close_all_connections();
void allow_connections();
inline constexpr std::string_view closing_text = "grab is closing";

// ---- sockets, for a jump host's pairs (jump.cpp) ---------------------------------------------

// `s` joins the sockets close_all_connections cuts; once the program is closing it is closed
// instead (false). Winsock is started first.
[[nodiscard]] bool track_socket(std::uintptr_t s);
// Closes a tracked socket, which leaves them first; not one close_all_connections closed already.
void close_tracked_socket(std::uintptr_t s);
// close_all_connections was called (and allow_connections not since).
[[nodiscard]] bool connections_closing();
// Error(fatal, closing_text): what a connection cut by close_all_connections ends with.
[[nodiscard]] Error closing_error();
// Error(fatal, "cancelled") with Error::cancelled: what a connection nobody waits for any more ends with
// (Watch::stop).
[[nodiscard]] Error cancelled_error();
// The connections' sockets open now, a jump host's pairs too (for tests: one given up leaves none).
[[nodiscard]] std::size_t open_sockets();

} // namespace grab::ssh
