#include <doctest/doctest.h>

#include "conn_budget.hpp"
#include "fake_pool.hpp"
#include "fake_sftp.hpp"
#include "fetch.hpp"
#include "log.hpp"
#include "play_stream.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"

#include <winsock2.h> // IWYU pragma: keep (the socket API)

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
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

using namespace grab;
using namespace std::chrono_literals;
using play::mib;

namespace {

using Piece = play::Plan::Piece;
using Kind = play::Plan::Kind;

play::Plan::Lanes lanes(bool busy, int idle_others, int reading) {
    return play::Plan::Lanes{.busy = busy, .idle_others = idle_others, .reading = reading};
}

// "http://127.0.0.1:PORT/TOKEN/ID/name", taken apart.
struct Url {
    int port = 0;
    std::string token;
    std::string path; // "/TOKEN/ID/name"
};
std::optional<Url> url_of(std::string_view url) {
    constexpr std::string_view at = "http://127.0.0.1:";
    if (!url.starts_with(at)) return std::nullopt;
    url.remove_prefix(at.size());
    Url u;
    const auto [end, ec] = std::from_chars(url.data(), url.data() + url.size(), u.port);
    if (ec != std::errc{} || end == url.data() + url.size() || *end != '/') return std::nullopt;
    u.path = std::string(end, url.data() + url.size());
    const auto slash = u.path.find('/', 1);
    if (slash == std::string::npos) return std::nullopt;
    u.token = u.path.substr(1, slash - 1);
    return u;
}

// One connection to the server on this PC.
class Socket {
public:
    // `receive_buffer` > 0: a small one, so a client that stops reading holds the server's sends.
    explicit Socket(int port, int receive_buffer = 0) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        s_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port = htons(static_cast<u_short>(port));
        const DWORD limit = 20000; // a hang fails the test instead of stopping it
        setsockopt(s_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&limit), sizeof(limit));
        if (receive_buffer > 0) {
            setsockopt(s_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receive_buffer), sizeof(receive_buffer));
        }
        ok_ = ::connect(s_, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0;
    }
    ~Socket() {
        closesocket(s_);
        WSACleanup();
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] SOCKET sock() const { return s_; }
    void close_now() { shutdown(s_, SD_BOTH); } // the server's sends and waits on it end
    bool send(std::string_view data) {
        while (!data.empty()) {
            const int n = ::send(s_, data.data(), static_cast<int>(data.size()), 0);
            if (n <= 0) return false;
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        return true;
    }
    // Everything until the server closes (or the 20 s limit).
    std::string rest() {
        std::string out;
        std::array<char, 65536> buf{};
        for (;;) {
            const int n = ::recv(s_, buf.data(), static_cast<int>(buf.size()), 0);
            if (n <= 0) break;
            out.append(buf.data(), static_cast<std::size_t>(n));
        }
        return out;
    }

private:
    SOCKET s_ = INVALID_SOCKET;
    bool ok_ = false;
};

struct Response {
    int status = 0;
    std::map<std::string, std::string> headers; // names in lower case
    std::string body;
};
Response response_of(const std::string& raw) {
    Response r;
    const auto end = raw.find("\r\n\r\n");
    if (end == std::string::npos || !raw.starts_with("HTTP/1.1 ")) return r;
    std::from_chars(raw.data() + 9, raw.data() + 12, r.status);
    for (std::size_t at = raw.find("\r\n") + 2; at < end;) {
        const auto next = raw.find("\r\n", at);
        const std::string line = raw.substr(at, next - at);
        const auto colon = line.find(':');
        std::string name = line.substr(0, colon);
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        r.headers[name] = line.substr(line.find_first_not_of(' ', colon + 1));
        at = next + 2;
    }
    r.body = raw.substr(end + 4);
    return r;
}

// One request to the stream at `u`; `head`: extra header lines, each ending in CRLF.
Response ask(const Url& u, const std::string& head = {}, std::string_view method = "GET", const std::string& path = {}) {
    Socket s(u.port);
    REQUIRE(s.ok());
    s.send(std::format("{} {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n{}\r\n", method, path.empty() ? u.path : path, u.port, head));
    return response_of(s.rest());
}

struct Played {
    test::FakePool fake;
    std::string content;
    fetch::Connections connections;
    std::shared_ptr<ssh::Pool> pool;
    std::optional<play::Server> server;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> progress;

    explicit Played(std::uint64_t size, play::Server::Options o = {}, int budget = 8) : content(test::pattern(size)) {
        fake.files["/v/a.mp4"] = content;
        pool = fake.pool(budget);
        connections.configure("Main", budget);
        server.emplace(connections, o);
    }
    // The server, there until a test resets it.
    play::Server& srv() {
        if (!server) throw std::logic_error("the server is gone");
        return *server;
    }
    play::Server::File file(int connections_count = 2, std::string path = "/v/a.mp4", std::string name = "a.mp4") {
        return play::Server::File{.server = "Main", .pool = pool, .path = std::move(path), .name = std::move(name),
                                  .connections = connections_count, .logins_at_once = 0, .ahead = 16 * mib};
    }
    std::expected<std::string, std::string> start(play::Server::File f, std::stop_token stop = {}) {
        return server->play(std::move(f), [this](std::uint64_t done, std::uint64_t total) { progress.emplace_back(done, total); },
                            std::move(stop));
    }
};

// Waits up to `limit` for `done`; whether it came.
template <class F>
bool within(std::chrono::milliseconds limit, F done) {
    const auto until = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(20ms);
    }
    return true;
}

struct Bare : ssh::Session {
    sftp::Client& sftp() override { throw sftp::Broken("no SFTP here"); }
};

// A player's seek: a request from `at` to the end, `n` bytes read, then the connection closed (as
// ffmpeg ends after its first frame). The time it took and whether the bytes were right.
struct Seek {
    std::chrono::duration<double> took{};
    bool right = false;
};
Seek seek(const Url& u, const std::string& content, std::uint64_t at, std::uint64_t n) {
    const auto t0 = std::chrono::steady_clock::now();
    Socket s(u.port);
    if (!s.ok()) return {};
    s.send(std::format("GET {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nRange: bytes={}-\r\n\r\n", u.path, u.port, at));
    std::string in;
    std::array<char, 65536> buf{};
    std::size_t body = std::string::npos;
    while (body == std::string::npos || in.size() - body < n) {
        const int got = ::recv(s.sock(), buf.data(), static_cast<int>(buf.size()), 0);
        if (got <= 0) break;
        in.append(buf.data(), static_cast<std::size_t>(got));
        if (body == std::string::npos && in.find("\r\n\r\n") != std::string::npos) body = in.find("\r\n\r\n") + 4;
    }
    Seek out{.took = std::chrono::steady_clock::now() - t0};
    out.right = body != std::string::npos && in.size() - body >= n && in.substr(body, n) == content.substr(at, n);
    return out;
}

// A folder of the test's own in the runner's scratch TEMP (test_main.cpp, run_shards.ps1), removed
// afterwards.
struct Scratch {
    std::filesystem::path path;
    explicit Scratch(std::string_view name) : path(std::filesystem::temp_directory_path() / "grab-tests-play" / name) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path);
    }
    ~Scratch() {
        try {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// grab's log on while it lives (log.hpp), into a file in `dir`.
struct LogOn {
    std::filesystem::path file;
    std::filesystem::path conf;
    explicit LogOn(const std::filesystem::path& dir) : file(dir / "grab.log"), conf(dir / "grab.conf") {
        log::configure(log::Settings{.on = true, .file = file, .keep = 1}, conf);
    }
    ~LogOn() { log::configure(log::Settings{}, conf); }
    LogOn(const LogOn&) = delete;
    LogOn& operator=(const LogOn&) = delete;
    // Its Play lines ("<time>\tgui 4812\tplay\t...").
    [[nodiscard]] std::vector<std::string> play_lines() const {
        std::vector<std::string> out;
        const std::string all = util::read_file(file).value_or("");
        for (std::size_t at = 0; at < all.size();) {
            const auto nl = all.find('\n', at);
            std::string line = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
            if (line.contains("\tplay\t")) out.push_back(std::move(line));
            at = nl == std::string::npos ? all.size() : nl + 1;
        }
        return out;
    }
};

// A download from the same server ("Main", the stream's seats), from a fake of its own at about
// 4 MiB/s, so it holds its seat for seconds; into `target`.
struct Downloading {
    test::FakePool fake;
    std::string content;
    std::atomic<std::uint64_t> received{0};
    std::atomic<bool> done{false};
    fetch::Result result;
    std::jthread thread; // last: stopped and joined first

    Downloading(fetch::Connections& connections, const std::filesystem::path& target, std::uint64_t size)
        : content(test::pattern(size)) {
        fake.files["/d/big.bin"] = content;
        fake.shared = true;
        fake.slice = std::size_t{16} << 10;
        fake.slow_all = 4ms;
        fetch::Download d;
        d.source = fetch::Source{.rclone_remote = "Main", .path = "/d/big.bin"};
        d.server = "Main";
        d.id = 1;
        d.target = target;
        d.pool = fake.pool(1);
        d.on_received = [this](std::uint64_t n) { received += n; };
        thread = std::jthread([this, &connections, job = std::move(d)](const std::stop_token& stop) {
            result = fetch::run(job, connections, {}, stop);
            done = true;
        });
    }
    Downloading(const Downloading&) = delete;
    Downloading& operator=(const Downloading&) = delete;
    // At full speed from its next connection on (the one it takes after stepping aside).
    void hurry() { fake.slow_from_now = 0; }
};

} // namespace

TEST_CASE("play: byte ranges kept merged, and the first gap two sets leave") {
    play::Ranges r;
    r.add(10, 20);
    r.add(30, 40);
    r.add(20, 25); // touching: one range
    CHECK(r.until(10) == 25);
    CHECK(r.until(24) == 25);
    CHECK(r.until(25) == 25);
    CHECK(r.until(5) == 5);
    CHECK(r.next_after(25, 100) == 30);
    CHECK(r.next_after(35, 100) == 100);
    CHECK(r.bytes_in(0, 100) == 25);
    CHECK(r.bytes_in(15, 35) == 15);
    CHECK(r.covers(30, 40));
    CHECK_FALSE(r.covers(24, 31));
    r.remove(12, 14);
    CHECK(r.bytes_in(0, 100) == 23);
    CHECK(r.until(10) == 12);
    CHECK(r.until(14) == 25);
    r.remove(0, 1000);
    CHECK(r.empty());

    play::Ranges a;
    play::Ranges b;
    a.add(0, 10);
    b.add(10, 15);
    a.add(20, 30);
    CHECK(play::gap(a, b, 0, 100) == std::pair<std::uint64_t, std::uint64_t>{15, 20});
    CHECK(play::gap(a, b, 21, 100) == std::pair<std::uint64_t, std::uint64_t>{30, 100});
    CHECK_FALSE(play::gap(a, b, 0, 15).has_value());
    CHECK_FALSE(play::gap(a, b, 5, 5).has_value());
}

TEST_CASE("play: a request's head as the server reads it") {
    auto r = play::parse_request("GET /t/1/a.mkv HTTP/1.1\r\nHost: 127.0.0.1:5000\r\nRange:  bytes=0-\r\nUser-Agent: x\r\n\r\n");
    REQUIRE(r);
    CHECK(r->method == "GET");
    CHECK(r->target == "/t/1/a.mkv");
    CHECK(r->host == "127.0.0.1:5000");
    CHECK(r->range == "bytes=0-");
    r = play::parse_request("HEAD /x HTTP/1.0\r\n\r\n");
    REQUIRE(r);
    CHECK_FALSE(r->host.has_value());
    CHECK_FALSE(r->range.has_value());
    CHECK_FALSE(play::parse_request("GET /x\r\n\r\n"));                                    // no version
    CHECK_FALSE(play::parse_request("GET x HTTP/1.1\r\n\r\n"));                            // not a path
    CHECK_FALSE(play::parse_request("G(T /x HTTP/1.1\r\n\r\n"));                           // not a method
    CHECK_FALSE(play::parse_request("GET /x HTTP/1.1\r\nHost 1\r\n\r\n"));                 // no colon
    CHECK_FALSE(play::parse_request("GET /x HTTP/1.1\r\nA: b\r\n  folded\r\n\r\n"));       // a folded line
    CHECK_FALSE(play::parse_request("GET /x HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n"));    // two hosts
    CHECK_FALSE(play::parse_request("GET /x HTTP/1.1\r\nHo st: a\r\n\r\n"));               // a space in a name
    CHECK_FALSE(play::parse_request("GET  /x HTTP/1.1\r\n\r\n"));                          // two spaces
}

TEST_CASE("play: answers to whole files, one range, a suffix, past the end, several ranges and HEAD") {
    play::Request get{.method = "GET", .target = "/t/1/a", .host = {}, .range = {}};
    auto a = play::answer(get, 1000, "video/mp4");
    CHECK(a.status == 200);
    CHECK(a.first == 0);
    CHECK(a.length == 1000);
    CHECK(a.head.starts_with("HTTP/1.1 200 OK\r\n"));
    CHECK(a.head.find("Content-Length: 1000\r\n") != std::string::npos);
    CHECK(a.head.find("Accept-Ranges: bytes\r\n") != std::string::npos);
    CHECK(a.head.ends_with("\r\n\r\n"));

    get.range = "bytes=100-199";
    a = play::answer(get, 1000, "video/mp4");
    CHECK(a.status == 206);
    CHECK(a.first == 100);
    CHECK(a.length == 100);
    CHECK(a.head.find("Content-Range: bytes 100-199/1000\r\n") != std::string::npos);
    get.range = "bytes=-300"; // the last 300
    a = play::answer(get, 1000, "video/mp4");
    CHECK(a.first == 700);
    CHECK(a.length == 300);
    get.range = "bytes=1000-";
    a = play::answer(get, 1000, "video/mp4");
    CHECK(a.status == 416);
    CHECK(a.length == 0);
    CHECK(a.head.find("Content-Range: bytes */1000\r\n") != std::string::npos);
    get.range = "bytes=0-1,5-9"; // several: the whole file
    CHECK(play::answer(get, 1000, "video/mp4").status == 200);
    // Numbers too big for 64 bits aren't a range this understands: the whole file, nothing wraps round.
    get.range = "bytes=99999999999999999999999-";
    a = play::answer(get, 1000, "video/mp4");
    CHECK(a.status == 200);
    CHECK(a.length == 1000);
    get.range = "bytes=0-99999999999999999999999"; // to the end
    a = play::answer(get, 1000, "video/mp4");
    CHECK(a.status == 206);
    CHECK(a.length == 1000);
    get.range = "bytes=18446744073709551614-18446744073709551615";
    CHECK(play::answer(get, std::uint64_t{1} << 63, "video/mp4").status == 416);
    get.range = "bytes=10-18446744073709551615";
    a = play::answer(get, 18446744073709551615ULL, "video/mp4");
    CHECK(a.status == 206);
    CHECK(a.length == 18446744073709551615ULL - 10);
    // An empty file: the whole of it, nothing in a range.
    get.range.reset();
    CHECK(play::answer(get, 0, "video/mp4").length == 0);

    CHECK(play::media_type("A.MKV") == "video/x-matroska");
    CHECK(play::media_type("x.flac") == "audio/flac");
    CHECK(play::media_type("x") == "application/octet-stream");
    CHECK(play::same_token("abc", "abc"));
    CHECK_FALSE(play::same_token("abc", "abd"));
    CHECK_FALSE(play::same_token("abc", "abcd"));
    CHECK_FALSE(play::same_token("", "a"));
}

TEST_CASE("play: a seek's first bytes in small pieces over the idle connections; read-ahead grows with the request, spares stay idle") {
    play::Plan p({.size = 100 * mib, .ahead = 16 * mib, .spares = 2});
    const int r = p.add_reader(50 * mib, 100 * mib - 1);
    CHECK(p.waiting());
    // A busy connection leaves the request's first bytes to the idle ones (its READs would wait
    // behind its others), and takes no read-ahead while fewer than 2 others are idle.
    CHECK_FALSE(p.next(lanes(true, 1, 8)).has_value());
    // Each idle connection: a small piece of the first 4 MiB; a busy one only when none is idle.
    for (std::uint64_t i = 0; i < 6; ++i) {
        CHECK(p.next(lanes(false, 7 - static_cast<int>(i), 8)) ==
              Piece{.start = 50 * mib + i * mib / 2, .end = 50 * mib + (i + 1) * mib / 2, .kind = Kind::waiting});
    }
    CHECK(p.next(lanes(true, 0, 8)) == Piece{.start = 53 * mib, .end = 53 * mib + mib / 2, .kind = Kind::waiting});
    CHECK(p.next(lanes(false, 0, 8)) == Piece{.start = 53 * mib + mib / 2, .end = 54 * mib, .kind = Kind::waiting});
    // Until it reads them, they are all its read-ahead: a seek that ends soon (ffmpeg's first frame,
    // a player scrubbing) leaves the other connections idle.
    CHECK_FALSE(p.next(lanes(false, 7, 8)).has_value());
    // It read them: read-ahead grows by twice that (12 MiB in front), nearest first, while 2 others stay idle.
    p.have.add(50 * mib, 54 * mib);
    p.taken.remove(50 * mib, 54 * mib);
    p.move_reader(r, 54 * mib);
    CHECK(p.waiting()); // for its next byte, past its first ones: read-ahead brings it
    CHECK(p.next(lanes(false, 2, 8)) == Piece{.start = 54 * mib, .end = 56 * mib, .kind = Kind::ahead});
    CHECK_FALSE(p.next(lanes(false, 1, 8)).has_value()); // a spare
    CHECK_FALSE(p.next(lanes(true, 1, 8)).has_value());  // goes idle: a spare again
    CHECK(p.next(lanes(true, 2, 8)) == Piece{.start = 56 * mib, .end = 58 * mib, .kind = Kind::ahead});
    CHECK_FALSE(p.next(lanes(false, 0, 2)).has_value());                                                // two: one spare
    CHECK(p.next(lanes(false, 0, 1)) == Piece{.start = 58 * mib, .end = 60 * mib, .kind = Kind::ahead}); // alone: none
    // Three to five: one spare (two read ahead); six to eight: two.
    CHECK_FALSE(p.next(lanes(false, 0, 3)).has_value());
    CHECK_FALSE(p.next(lanes(false, 1, 6)).has_value());
    CHECK(p.next(lanes(false, 1, 3)) == Piece{.start = 60 * mib, .end = 62 * mib, .kind = Kind::ahead});
    CHECK(p.next(lanes(false, 1, 5)) == Piece{.start = 62 * mib, .end = 64 * mib, .kind = Kind::ahead});
    p.taken.remove(60 * mib, 64 * mib);
    CHECK_FALSE(p.next(lanes(false, 2, 8), false).has_value()); // the cache is full
    while (p.next(lanes(false, 2, 8))) {
    }
    CHECK(p.taken.until(54 * mib) == 66 * mib);
    CHECK(p.wanted(60 * mib));
    CHECK_FALSE(p.wanted(40 * mib)); // behind it
    CHECK_FALSE(p.wanted(90 * mib)); // far ahead
    // 20 MiB read: 16 MiB in front at most.
    p.move_reader(r, 70 * mib);
    CHECK(p.wanted(87 * mib)); // up to a piece past it, for a piece taken at its edge
    CHECK_FALSE(p.wanted(88 * mib));
    // Past its first bytes, a request still waiting gets read-ahead, the spares staying idle.
    CHECK(p.waiting());
    CHECK_FALSE(p.next(lanes(false, 1, 8)).has_value());
    CHECK(p.next(lanes(false, 2, 8)) == Piece{.start = 70 * mib, .end = 72 * mib, .kind = Kind::ahead});
    // A seek: the request goes, another begins elsewhere; what the first wanted isn't wanted any more.
    p.remove_reader(r);
    CHECK_FALSE(p.wanted(70 * mib));
    p.add_reader(10 * mib, 100 * mib - 1);
    CHECK(p.next(lanes(false, 7, 8)) == Piece{.start = 10 * mib, .end = 10 * mib + mib / 2, .kind = Kind::waiting});
    p.remove_reader(r + 1);
    CHECK_FALSE(p.any_work());
    CHECK_FALSE(p.wanted(10 * mib));
}

TEST_CASE("play: the warm part dealt out, its start first, then the end, pieces shrinking near its end (review G37)") {
    const std::uint64_t size = 1000 * mib;
    play::Plan p({.size = size});
    // An MKV: its start taken as 32 MiB before its first bytes say how far it goes.
    p.warm(32 * mib, size - 4 * mib);
    CHECK(p.next(lanes(false, 7, 8)) == Piece{.start = 0, .end = 2 * mib, .kind = Kind::warm});
    CHECK(p.next(lanes(false, 6, 8)) == Piece{.start = size - 4 * mib, .end = size - 2 * mib, .kind = Kind::warm});
    std::vector<Piece> pieces;
    while (auto piece = p.next(lanes(false, 5, 8))) pieces.push_back(*piece);
    // All of it handed out at once, the MKV's 16-32 MiB too, none of it twice.
    CHECK(p.taken.covers(0, 32 * mib));
    CHECK(p.taken.covers(size - 4 * mib, size));
    CHECK(p.taken.bytes_in(0, size) == 36 * mib);
    CHECK(pieces.back().end - pieces.back().start < 2 * mib);
    CHECK(std::ranges::all_of(pieces, [](const Piece& x) { return x.end - x.start <= 2 * mib; }));
    // The first bytes say the start goes to 9 MiB: the rest of the 32 isn't wanted any more.
    p.warm(9 * mib, size - 4 * mib);
    CHECK(p.wanted(5 * mib));
    CHECK_FALSE(p.wanted(20 * mib));
    CHECK(p.wanted(size - mib));
    CHECK(p.warm_progress() == std::pair<std::uint64_t, std::uint64_t>{0, 13 * mib});
    p.have.add(0, 9 * mib);
    CHECK_FALSE(p.warm_in());
    p.have.add(size - 4 * mib, size);
    CHECK(p.warm_in());
    // A file shorter than STAT said: the end's part ends where the file does.
    play::Plan cut({.size = 100 * mib});
    cut.warm(8 * mib, 96 * mib);
    cut.ended_at(97 * mib);
    cut.have.add(0, 8 * mib);
    cut.have.add(96 * mib, 97 * mib);
    CHECK(cut.warm_in());
    // A small file is all start.
    play::Plan small_file({.size = 3 * mib});
    small_file.warm(8 * mib, 3 * mib);
    CHECK(small_file.warm_progress().second == 3 * mib);
}

TEST_CASE("play: what the cache lets go when full: behind the requests first, never the warm part or bytes on their way") {
    play::Plan p({.size = 100 * mib, .ahead = 4 * mib});
    p.warm(8 * mib, 96 * mib);
    p.warm_done();
    p.add_reader(50 * mib, 100 * mib - 1);
    p.taken.add(60 * mib, 61 * mib);
    const std::vector<std::uint64_t> blocks{0, 10 * mib, 20 * mib, 49 * mib, 51 * mib, 60 * mib, 90 * mib, 97 * mib};
    CHECK(p.evictable(blocks, mib) == std::vector<std::uint64_t>{10 * mib, 20 * mib, 49 * mib, 90 * mib});
}

TEST_CASE("play: over the local server, the warm part before the address, then any range from the file's bytes") {
    const std::uint64_t size = 40 * mib + 12345;
    Played t(size);
    const auto address = t.start(t.file());
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(address->ends_with("/a.mp4"));
    CHECK(u->token.size() == 32);
    // The warm part (8 MiB of the start, the last 4 MiB) came in before the address.
    REQUIRE_FALSE(t.progress.empty());
    CHECK(t.progress.back().first == t.progress.back().second);
    CHECK(t.progress.back().second == 12 * mib);
    CHECK(t.server->stats().cached >= 12 * mib);

    auto r = ask(*u, "Range: bytes=0-99\r\n");
    CHECK(r.status == 206);
    CHECK(r.headers["content-range"] == std::format("bytes 0-99/{}", size));
    CHECK(r.body == t.content.substr(0, 100));
    r = ask(*u, "Range: bytes=-1000\r\n");
    CHECK(r.status == 206);
    CHECK(r.body == t.content.substr(size - 1000));
    // Outside the warm part: fetched as asked for.
    r = ask(*u, "Range: bytes=20000000-25999999\r\n");
    CHECK(r.status == 206);
    CHECK(r.body == t.content.substr(20000000, 6000000));
    r = ask(*u, std::format("Range: bytes={}-\r\n", size));
    CHECK(r.status == 416);
    CHECK(r.headers["content-range"] == std::format("bytes */{}", size));
    r = ask(*u, "", "HEAD");
    CHECK(r.status == 200);
    CHECK(r.headers["content-length"] == std::to_string(size));
    CHECK(r.headers["content-type"] == "video/mp4");
    CHECK(r.body.empty());
    r = ask(*u, "Range: bytes=0-1,5-9\r\n"); // several ranges: the whole file
    CHECK(r.status == 200);
    CHECK(r.body.size() == size);
    CHECK(r.body == t.content);
}

TEST_CASE("play: the local server refuses a wrong token, a wrong Host, other methods, a huge or slow head and too many requests") {
    play::Server::Options o;
    o.head_within = 400ms;
    o.max_clients = 3;
    o.capped_lines_every = 1s;
    const Scratch dir("refuses");
    Played t(3 * mib, o);
    const auto address = t.start(t.file());
    REQUIRE(address);
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "", "GET", "/" + std::string(32, '0') + u->path.substr(33)).status == 404); // another token
    CHECK(ask(*u, "", "GET", u->path.substr(0, 34) + "999/a.mp4").status == 404);                // another stream
    CHECK(ask(*u, "", "POST").status == 405);
    {
        Socket s(u->port);
        s.send(std::format("GET {} HTTP/1.1\r\nHost: evil.example:{}\r\n\r\n", u->path, u->port)); // DNS rebinding
        CHECK(response_of(s.rest()).status == 403);
    }
    {
        Socket s(u->port);
        s.send(std::format("GET {} HTTP/1.1\r\n\r\n", u->path)); // no Host
        CHECK(response_of(s.rest()).status == 403);
    }
    {
        Socket s(u->port);
        s.send(std::format("GET {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nX: {}\r\n\r\n", u->path, u->port, std::string(17000, 'x')));
        CHECK(response_of(s.rest()).status == 431);
    }
    {
        // A head that never ends is closed after head_within, unanswered.
        Socket s(u->port);
        s.send(std::format("GET {} HTTP/1.1\r\n", u->path));
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(s.rest().empty());
        CHECK(std::chrono::steady_clock::now() - t0 < 5s);
    }
    {
        // Three requests taking their time hold every place: a fourth is closed at once, which
        // grab.log says; a fifth right after it too, in a line of its own once capped_lines_every
        // has passed, though no later request is closed.
        const LogOn log(dir.path);
        Socket a(u->port);
        Socket b(u->port);
        Socket c(u->port);
        std::this_thread::sleep_for(100ms);
        Socket d(u->port);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(d.rest().empty());
        CHECK(std::chrono::steady_clock::now() - t0 < 300ms);
        CHECK(within(2s, [&] { return !log.play_lines().empty(); }));
        Socket e(u ? u->port : 0);
        CHECK(e.rest().empty());
        CHECK(within(4s, [&] { return log.play_lines().size() >= 2; }));
        const auto lines = log.play_lines();
        REQUIRE(lines.size() == 2);
        CHECK(lines[0].ends_with("\tplay\t\t\t\tturned away 1 request: 3 open already, the most at once"));
        CHECK(lines[1].ends_with("\tplay\t\t\t\tturned away 1 request: 3 open already, the most at once"));
    }
    std::this_thread::sleep_for(300ms); // their requests end as they close
    CHECK(ask(*u, "Range: bytes=0-9\r\n").body == t.content.substr(0, 10)); // the places came back
}

TEST_CASE("play: two requests on one stream at once, one far from the other, each gets its own bytes") {
    const std::uint64_t size = 64 * mib;
    Played t(size);
    t.fake.slice = std::size_t{64} << 10; // the bytes come in small parts, as from a network
    const auto address = t.start(t.file(3));
    REQUIRE(address);
    const auto u = url_of(*address);
    REQUIRE(u);
    Response early;
    Response later;
    std::thread a([&] { early = ask(*u, "Range: bytes=0-33554431\r\n"); });
    std::thread b([&] { later = ask(*u, "Range: bytes=50000000-55999999\r\n"); });
    a.join();
    b.join();
    CHECK(early.status == 206);
    CHECK(early.body == t.content.substr(0, 32 * mib));
    CHECK(later.status == 206);
    CHECK(later.body == t.content.substr(50000000, 6000000));
}

TEST_CASE("play: a seek is served from the idle connection at once, not behind the reads ahead of another request") {
    const std::uint64_t size = 96 * mib;
    Played t(size);
    const auto address = t.start(t.file(3)); // two read ahead, one stays idle for a seek
    REQUIRE(address);
    const auto u = url_of(*address);
    REQUIRE(u);
    // From now on each connection is slow (4 KiB per pause): one with 8 READs of 255 KiB on their
    // way needs hundreds of pauses before a new READ of it is answered.
    t.fake.slice_from_now = std::size_t{4} << 10;
    t.fake.slow_from_now = 2;
    std::atomic<bool> done{false};
    Response early;
    std::thread reader([&] { // from the start, which is in: its read-ahead takes two connections
        early = ask(*u, "Range: bytes=0-62914559\r\n");
        done = true;
    });
    std::this_thread::sleep_for(500ms); // the reads ahead of it are on their way
    const auto t0 = std::chrono::steady_clock::now();
    const auto seek = ask(*u, "Range: bytes=80000000-80099999\r\n");
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(seek.status == 206);
    CHECK(seek.body == t.content.substr(80000000, 100000));
    CHECK(took < 3s);
    t.fake.slow_from_now = 0; // the other request may finish quickly now
    reader.join();
    CHECK(done);
    CHECK(early.body == t.content.substr(0, 62914560));
}

TEST_CASE("play: an idle stream nobody waits behind keeps its connections until its data goes; its id stays for a later request") {
    play::Server::Options o;
    o.release_after = 200ms;
    o.free_after = 1500ms;
    o.housekeeping = 50ms;
    const std::uint64_t size = 30 * mib;
    Played t(size, o);
    // The stream's 2 connections both log in during its warm part: no READ is answered before
    // (on a busy machine one connection read it all before the others' threads ran, so they never
    // logged in).
    t.fake.reads_wait_for_logins = 2;
    const auto address = t.start(t.file());
    REQUIRE(address);
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    auto stats = t.server->stats();
    CHECK(stats.connected > 0);
    // Its file is in use (Browse leaves it be: SERVER-OPS.md) while its reads are kept going.
    const auto in_use = t.server.value().playing();
    REQUIRE(in_use.size() == 1);
    CHECK(in_use[0].server == t.file().server);
    CHECK(in_use[0].path == t.file().path);
    // Nobody waits for a seat: past release_after they stay (a seek after a pause needs no login).
    std::this_thread::sleep_for(400ms);
    stats = t.server.value().stats();
    CHECK(stats.connected == 2);
    CHECK(stats.seats == 2);
    CHECK(t.server.value().playing().size() == 1);
    // The data free_after after the last request (review G141, G145), and with it the connections
    // and seats; the id stays.
    for (int i = 0; i < 100 && (stats.with_data > 0 || stats.connected > 0 || stats.seats > 0); ++i) {
        std::this_thread::sleep_for(50ms);
        stats = t.server->stats();
    }
    CHECK(stats.connected == 0);
    CHECK(stats.seats == 0);
    CHECK(t.pool->idle() > 0); // back in the pool, open for the next user
    CHECK(stats.with_data == 0);
    CHECK(stats.cached == 0);
    CHECK(stats.streams == 1);
    CHECK(t.server.value().playing().empty()); // its data gone: no longer in use, though its id stays
    const auto again = ask(*u, "Range: bytes=20000000-20999999\r\n");
    CHECK(again.status == 206);
    CHECK(again.body == t.content.substr(20000000, 1000000));
}

TEST_CASE("play: data kept for two streams not in use; a third Play lets the oldest go") {
    play::Server::Options o;
    o.housekeeping = 50ms;
    Played t(20 * mib, o);
    t.fake.files["/v/b.mp4"] = t.content;
    t.fake.files["/v/c.mp4"] = t.content;
    REQUIRE(t.start(t.file(2, "/v/a.mp4", "a.mp4")));
    std::this_thread::sleep_for(20ms); // `used` apart
    REQUIRE(t.start(t.file(2, "/v/b.mp4", "b.mp4")));
    std::this_thread::sleep_for(20ms);
    const auto third = t.start(t.file(2, "/v/c.mp4", "c.mp4"));
    REQUIRE(third);
    auto stats = t.server->stats();
    for (int i = 0; i < 100 && stats.with_data > 2; ++i) {
        std::this_thread::sleep_for(50ms);
        stats = t.server->stats();
    }
    CHECK(stats.with_data == 2);
    CHECK(stats.streams == 3);
}

TEST_CASE("play: a failed login is tried once for several Plays, and a stopped Play ends at once (review G42)") {
    {
        Played t(10 * mib);
        t.fake.login_fails = budget::Failure::fatal;
        const auto first = t.start(t.file(2));
        REQUIRE_FALSE(first);
        CHECK(first.error().starts_with("can't log in to Main: Fake refused the login"));
        CHECK(first.error().ends_with("Test the server in Settings to try again"));
        const auto second = t.start(t.file(2));
        REQUIRE_FALSE(second);
        CHECK(t.fake.logins.load() == 1);
        CHECK(t.server->stats().seats == 0);
    }
    {
        // A refused password is Edit's to put right: Test would be one more failed login.
        Played t(10 * mib);
        t.fake.login_fails = budget::Failure::fatal;
        t.fake.login_problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
        const auto refused = t.start(t.file(2));
        REQUIRE_FALSE(refused);
        CHECK(refused.error() ==
              "can't log in to Main: Fake refused the login: the key was refused. Edit the server in Settings to try again");
        // Its jump host's: that one is edited.
        Played behind(10 * mib);
        behind.fake.login_fails = budget::Failure::fatal;
        behind.fake.login_problem = t.fake.login_problem;
        behind.fake.login_from = budget::From::jump_host;
        const auto jump = behind.start(behind.file(2));
        REQUIRE_FALSE(jump);
        CHECK(jump.error().ends_with(". Edit the jump host in Settings to try again"));
    }
    {
        Played t(10 * mib);
        t.fake.no_sftp = ssh::Problem{.what = "u can log in to Main (u@h:22), but the server has no SFTP for that account"};
        const auto none = t.start(t.file(2));
        REQUIRE_FALSE(none);
        CHECK(none.error() == t.fake.no_sftp->what);
    }
    {
        Played t(10 * mib);
        const auto missing = t.start(t.file(2, "/v/none.mp4", "none.mp4"));
        REQUIRE_FALSE(missing);
        CHECK(missing.error() == "not found on Main");
    }
    {
        Played t(64 * mib);
        t.fake.slice = std::size_t{16} << 10;
        t.fake.slow_all = 5ms; // ~3 MiB/s: the warm part takes seconds
        std::stop_source stop;
        std::thread stopper([&] {
            std::this_thread::sleep_for(300ms);
            stop.request_stop();
        });
        const auto t0 = std::chrono::steady_clock::now();
        const auto stopped = t.start(t.file(2), stop.get_token());
        stopper.join();
        REQUIRE_FALSE(stopped);
        CHECK(stopped.error() == "stopped");
        CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    }
}

TEST_CASE("play: an MKV's start decided by its first bytes; the bytes past it aren't fetched for the warm part") {
    // An MKV whose first cluster is at 1 MiB: the warm part is 9 MiB of its start and its end.
    std::string mkv = test::pattern(50 * mib);
    const std::string ebml("\x1A\x45\xDF\xA3\x84" "abcd", 9);
    const std::string segment("\x18\x53\x80\x67\x01\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 12);
    std::string head = ebml + segment;
    const std::uint64_t void_size = mib - head.size() - 9;
    head += std::string("\xEC\x01", 2);
    for (int shift = 48; shift >= 0; shift -= 8) head += static_cast<char>((void_size >> shift) & 0xFF);
    mkv.replace(0, head.size(), head);
    mkv.replace(mib, 4, std::string("\x1F\x43\xB6\x75", 4)); // the first cluster
    Played t(1);
    t.fake.files["/v/a.mkv"] = mkv;
    const auto address = t.start(t.file(2, "/v/a.mkv", "a.mkv"));
    REQUIRE(address);
    CHECK(t.progress.back() == std::pair<std::uint64_t, std::uint64_t>{13 * mib, 13 * mib});
    const auto u = url_of(*address);
    REQUIRE(u);
    const auto r = ask(*u, "Range: bytes=0-1048579\r\n");
    CHECK(r.body == mkv.substr(0, mib + 4));
}

TEST_CASE("pool: a caller's own cap on logins at once (Play's burst on a Storage Box), the pool's for the others") {
    auto most_at_once = [](int logins_at_once) {
        std::atomic<int> now{0};
        std::atomic<int> most{0};
        auto o = ssh::Pools::download_options(16);
        o.idle_timer = false;
        ssh::Pool pool(
            [&]() -> std::unique_ptr<ssh::Session> {
                const int n = ++now;
                for (int m = most.load(); n > m && !most.compare_exchange_weak(m, n);) {
                }
                std::this_thread::sleep_for(150ms);
                --now;
                return std::make_unique<Bare>();
            },
            o);
        std::vector<std::optional<ssh::Pool::Lease>> leases(8);
        {
            std::vector<std::jthread> threads;
            for (auto& lease : leases) {
                threads.emplace_back([&pool, &lease, logins_at_once] { lease = pool.acquire({}, std::nullopt, logins_at_once); });
            }
        }
        CHECK(std::ranges::all_of(leases, [](const auto& l) { return l.has_value(); }));
        leases.clear();
        return most.load();
    };
    CHECK(most_at_once(0) <= 4); // Options::logins_at_once
    CHECK(most_at_once(8) > 4);
}

TEST_CASE("play: short DATA replies are asked for again, exactly; a file shorter than STAT says ends where it does") {
    {
        Played t(20 * mib + 777);
        t.fake.max_data = 100 << 10;
        const auto address = t.start(t.file(3));
        REQUIRE_MESSAGE(address, address.error());
        const auto u = url_of(*address);
        REQUIRE(u);
        const auto r = ask(*u, "Range: bytes=9000000-15999999\r\n");
        CHECK(r.body == t.content.substr(9000000, 7000000));
        CHECK(ask(*u).body == t.content);
    }
    {
        play::Server::Options o;
        o.stalled_after = 10s;
        Played t(20 * mib, o);
        t.fake.claimed["/v/a.mp4"] = 25 * mib; // STAT says 5 MiB more than there is
        const auto address = t.start(t.file(2));
        REQUIRE_MESSAGE(address, address.error());
        const auto u = url_of(*address);
        REQUIRE(u);
        const auto t0 = std::chrono::steady_clock::now();
        auto r = ask(*u);
        CHECK(r.headers["content-length"] == std::to_string(25 * mib));
        CHECK(r.body == t.content); // the real bytes, then the request ends without waiting
        CHECK(std::chrono::steady_clock::now() - t0 < 5s);
    }
}

TEST_CASE("play: connections breaking without bytes end the reads after 3; the next request tries again") {
    Played t(40 * mib);
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    t.fake.closed = 1000; // every connection, open or new, breaks at its next read
    const auto t0 = std::chrono::steady_clock::now();
    const auto failed = ask(*u, "Range: bytes=20000000-20999999\r\n");
    CHECK(failed.status == 206);
    CHECK(failed.body.empty());
    CHECK(std::chrono::steady_clock::now() - t0 < 10s); // ended, not stalled for stalled_after
    t.fake.closed = 0;
    const auto again = ask(*u, "Range: bytes=20000000-20999999\r\n");
    CHECK(again.body == t.content.substr(20000000, 1000000));
}

TEST_CASE("play: a stream still warming gives its connections and seats back once its reads failed") {
    play::Server::Options o;
    o.start_within = 300ms;
    o.release_after = 300ms;
    o.housekeeping = 50ms;
    Played t(64 * mib, o);
    t.fake.slice = std::size_t{16} << 10;
    t.fake.slow_all = 5ms; // the warm part takes seconds: the address comes while it is still warming
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    CHECK(t.progress.back().first < t.progress.back().second);
    t.fake.closed = 1000; // no player comes, and every read breaks from now on
    CHECK(within(5s, [&] {
        const auto s = t.server->stats();
        return s.seats == 0 && s.connected == 0;
    }));
}

TEST_CASE("play: streaming while a player's request is open; a stream kept after its player closed isn't, though playing() lists it") {
    play::Server::Options o;
    o.gone_after = 0ms; // only an open request counts here, not the gap after one
    o.housekeeping = 50ms;
    Played t(30 * mib, o);
    const auto address = t.start(t.file());
    REQUIRE_MESSAGE(address, address.error());
    const Url u = url_of(*address).value_or(Url{});
    REQUIRE(u.port != 0);
    // Its warm part in, no player asking: kept for one (Browse leaves its file be), not streaming.
    CHECK_FALSE(t.srv().streaming());
    CHECK(t.srv().playing().size() == 1);
    {
        // A paused player: its request stays open, the server's sends held by its full buffer.
        Socket paused(u.port, 4096);
        REQUIRE(paused.ok());
        REQUIRE(paused.send(std::format("GET {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", u.path, u.port)));
        CHECK(within(5s, [&] { return t.srv().streaming(); }));
        paused.close_now(); // the player closed
        CHECK(within(5s, [&] { return !t.srv().streaming(); }));
    }
    CHECK(t.srv().playing().size() == 1); // kept until free_after (the player may ask again by path)
}

TEST_CASE("play: streaming for gone_after after the address went to the player or a request ended (a start's, a seek's gap), then not") {
    play::Server::Options o;
    o.gone_after = 2s;
    o.housekeeping = 50ms;
    Played t(30 * mib, o);
    const auto address = t.start(t.file());
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(t.srv().streaming()); // the player is starting
    CHECK(within(10s, [&] { return !t.srv().streaming(); })); // none came
    CHECK(t.srv().playing().size() == 1);
    // A request ended (the server closes the connection after it counted the end): its player may
    // seek or reconnect at once.
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    CHECK(t.srv().streaming());
    CHECK(within(10s, [&] { return !t.srv().streaming(); })); // no request since: closed
    CHECK(t.srv().playing().size() == 1); // its data kept (free_after: 5 min)
}

TEST_CASE("play: streaming while a Play's warm part comes, before its address and after; not once its reads failed, nor for a stopped Play") {
    play::Server::Options o;
    o.start_within = 300ms;
    o.gone_after = 0ms; // only the warm part coming counts here
    o.housekeeping = 50ms;
    {
        Played t(64 * mib, o);
        t.fake.slice = std::size_t{16} << 10;
        t.fake.slow_all = 5ms; // the warm part takes seconds: the address comes while it is still warming
        std::expected<std::string, std::string> address;
        std::thread play([&] { address = t.start(t.file(2)); });
        CHECK(within(2s, [&] { return t.srv().streaming(); }));
        play.join();
        REQUIRE_MESSAGE(address, address.error());
        REQUIRE(t.progress.back().first < t.progress.back().second);
        CHECK(t.srv().streaming()); // still warming: the player is opening it
        t.fake.closed = 1000;         // every read breaks from now on
        CHECK(within(5s, [&] { return !t.srv().streaming(); }));
        CHECK(t.srv().playing().size() == 1); // its lanes still up (until free_after)
    }
    {
        o.start_within = 60s; // stopped while it warms, before its address
        Played t(64 * mib, o);
        t.fake.slice = std::size_t{16} << 10;
        t.fake.slow_all = 5ms;
        std::stop_source stop;
        std::expected<std::string, std::string> stopped;
        std::thread play([&] { stopped = t.start(t.file(2), stop.get_token()); });
        CHECK(within(2s, [&] { return t.srv().streaming() && t.srv().stats().with_data > 0; }));
        stop.request_stop(); // another Play, or the window closing
        play.join();
        REQUIRE_FALSE(stopped);
        // Its data freed by the keeper (its lanes stopped), its warm part never in: still not
        // streaming, nor in use (Browse may change its file).
        CHECK(within(5s, [&] {
            const auto s = t.srv().stats();
            return s.with_data == 0 && s.connected == 0;
        }));
        CHECK_FALSE(t.srv().streaming());
        CHECK(t.srv().playing().empty());
    }
}

TEST_CASE("play: a Play stopped while it warms for another Play isn't in use once its data goes; the other, kept for its player, is") {
    play::Server::Options o;
    o.housekeeping = 50ms;
    Played t(64 * mib, o);
    t.fake.files["/v/b.mp4"] = test::pattern(2 * mib); // all of it the warm part
    t.fake.slice = std::size_t{16} << 10;
    t.fake.slow_all = 5ms; // ~3 MiB/s a connection: the first one's warm part takes seconds
    std::stop_source stop;
    std::expected<std::string, std::string> first;
    std::thread play([&] { first = t.start(t.file(2), stop.get_token()); });
    CHECK(within(2s, [&] { return t.srv().stats().with_data > 0; }));
    CHECK(t.srv().playing().size() == 1); // warming: in use (no REQUIRE: `play` still runs)
    // Browse's second Play: the first gives way (App::play), then the second starts.
    stop.request_stop();
    play.join();
    REQUIRE_FALSE(first);
    const auto second = t.start(t.file(2, "/v/b.mp4", "b.mp4"));
    REQUIRE_MESSAGE(second, second.error());
    // The first one's data freed by the keeper; the second keeps its own (free_after: 5 min).
    CHECK(within(5s, [&] { return t.srv().stats().with_data == 1; }));
    const auto in_use = t.srv().playing();
    REQUIRE(in_use.size() == 1);
    CHECK(in_use[0].path == "/v/b.mp4");
}

TEST_CASE("play: a Play whose warm part stalled isn't in use once its data goes") {
    play::Server::Options o;
    o.stalled_after = 1s;
    o.drop_over = 0; // the keeper's stop drops what is on its way: no wait for slow replies
    o.housekeeping = 50ms;
    Played t(64 * mib, o);
    t.fake.slice = std::size_t{16} << 10;
    t.fake.slow_all = 5ms;           // the warm part takes seconds
    t.fake.reads_wait_for_logins = 1; // READs answered (a login happened): raised below, they stall
    std::expected<std::string, std::string> stalled;
    std::thread play([&] { stalled = t.start(t.file(2)); });
    CHECK(within(2s, [&] { return t.srv().stats().with_data > 0; }));
    t.fake.reads_wait_for_logins = 1000; // no READ answered from now on: no bytes come
    play.join();
    t.fake.reads_wait_for_logins = 0; // the lanes held in a READ go on, for the keeper to stop them
    REQUIRE_FALSE(stalled);
    CHECK(stalled.error() == "no data from Main for 1 s");
    CHECK(within(5s, [&] {
        const auto s = t.srv().stats();
        return s.with_data == 0 && s.connected == 0;
    }));
    CHECK(t.srv().playing().empty());
    CHECK_FALSE(t.srv().streaming());
}

TEST_CASE("play: a stream kept for its player is in use until free_after, even while its warm part comes; once let go, not") {
    play::Server::Options o;
    o.start_within = 300ms; // the address while the warm part still comes
    o.free_after = 2s;
    o.drop_over = 0; // a stream let go drops what is on its way: its data goes at once
    o.housekeeping = 50ms;
    Played t(64 * mib, o);
    t.fake.files["/v/b.mp4"] = test::pattern(mib);
    t.fake.files["/v/c.mp4"] = test::pattern(mib);
    t.fake.slice = std::size_t{16} << 10;
    t.fake.slow_all = 5ms; // ~3 MiB/s a connection: the first one's 12 MiB warm part on one takes seconds
    const auto address = t.start(t.file(1));
    REQUIRE_MESSAGE(address, address.error());
    REQUIRE(t.progress.back().first < t.progress.back().second);
    CHECK(t.srv().playing().size() == 1); // no request yet: kept for the player, which is opening it
    // Two newer Plays: only `kept` (2) streams keep their data, so the first is let go, still
    // warming; the newer two are kept for their players.
    std::this_thread::sleep_for(20ms); // `used` apart
    REQUIRE(t.start(t.file(2, "/v/b.mp4", "b.mp4")));
    std::this_thread::sleep_for(20ms);
    REQUIRE(t.start(t.file(2, "/v/c.mp4", "c.mp4")));
    CHECK(within(5s, [&] { return t.srv().stats().with_data == 2; }));
    auto in_use = t.srv().playing();
    std::ranges::sort(in_use, {}, &play::Server::Playing::path);
    REQUIRE(in_use.size() == 2);
    CHECK(in_use[0].path == "/v/b.mp4");
    CHECK(in_use[1].path == "/v/c.mp4");
    // Theirs freed free_after after their addresses went out: no longer in use.
    CHECK(within(10s, [&] { return t.srv().playing().empty(); }));
    CHECK(t.srv().stats().with_data == 0);
}

TEST_CASE("play: read-ahead goes on past the cache's cap; the blocks behind the request go") {
    play::Server::Options o;
    o.stream_cap = 40 * mib; // more than the 12 MiB warm part and the 16 MiB read-ahead
    const std::uint64_t size = 160 * mib;
    Played t(size, o);
    t.fake.slice = std::size_t{64} << 10;
    t.fake.slow_all = 1ms;
    const auto address = t.start(t.file(4));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    const auto before = t.server->stats().ahead;
    const auto r = ask(*u);
    CHECK(r.body == t.content);
    const auto stats = t.server->stats();
    CHECK(stats.cached <= o.stream_cap);
    // Most of the 148 MiB outside the warm part came as read-ahead, not 1 MiB at a time once full.
    CHECK(stats.ahead - before >= 100 * mib);
}

TEST_CASE("play: a Play over its share hands a seat to a waiting download between read-ahead pieces") {
    const std::uint64_t size = 200 * mib;
    Played t(size, {}, 4);
    t.fake.slice = std::size_t{16} << 10;
    const auto address = t.start(t.file(4));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    t.fake.slow_from_now = 2; // a long film, read slowly from now on
    Response r;
    std::thread player([&] { r = ask(*u, std::format("Range: bytes=20000000-{}\r\n", 20000000 + 40 * mib - 1)); });
    std::this_thread::sleep_for(500ms);
    CHECK(t.server->stats().seats == 4);
    // A Normal download joins: Play's High share of 4 is less than 4, so a seat comes back to it.
    const int download = t.connections.new_id();
    t.connections.join("Main", download, 2);
    std::stop_source give_up;
    std::jthread limit([&](const std::stop_token& stop) {
        for (int i = 0; i < 200 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(50ms);
        give_up.request_stop();
    });
    const auto t0 = std::chrono::steady_clock::now();
    const bool seated = t.connections.acquire("Main", download, give_up.get_token(), false);
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(seated);
    CHECK(took < 5s);
    limit.request_stop();
    limit.join();
    if (seated) t.connections.release("Main", download);
    t.connections.leave("Main", download);
    t.fake.slow_from_now = 0;
    player.join();
    CHECK(r.body == t.content.substr(20000000, 40 * mib));
}

TEST_CASE("play: a seek while every connection is busy reading for other requests is still served") {
    const std::uint64_t size = 128 * mib;
    Played t(size);
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    t.fake.slice_from_now = std::size_t{16} << 10;
    t.fake.slow_from_now = 1;
    Response a;
    Response b;
    std::thread first([&] { a = ask(*u, "Range: bytes=20000000-45000000\r\n"); });
    std::thread second([&] { b = ask(*u, "Range: bytes=60000000-85000000\r\n"); });
    std::this_thread::sleep_for(500ms); // both connections busy
    const auto t0 = std::chrono::steady_clock::now();
    const auto seek = ask(*u, "Range: bytes=110000000-110099999\r\n");
    CHECK(seek.body == t.content.substr(110000000, 100000));
    CHECK(std::chrono::steady_clock::now() - t0 < 10s);
    t.fake.slow_from_now = 0;
    first.join();
    second.join();
    CHECK(a.body == t.content.substr(20000000, 25000001));
    CHECK(b.body == t.content.substr(60000000, 25000001));
}

TEST_CASE("play: the server stops at once with a player that stopped reading and one that sent no head") {
    Played t(100 * mib);
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    Socket paused(u->port, 4096);
    REQUIRE(paused.ok());
    paused.send(std::format("GET {} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\n\r\n", u->path, u->port)); // never read
    Socket silent(u->port);
    REQUIRE(silent.ok());
    std::this_thread::sleep_for(1s); // the server's sends to the paused one are blocked by now
    CHECK(t.server->stats().clients == 2);
    // A server that waits for them fails the test instead of hanging it.
    std::jthread watchdog([&](const std::stop_token& stop) {
        for (int i = 0; i < 100 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(50ms);
        paused.close_now();
        silent.close_now();
    });
    const auto t0 = std::chrono::steady_clock::now();
    t.server.reset();
    CHECK(std::chrono::steady_clock::now() - t0 < 1500ms);
}

namespace {

// The logins whose READs asked for some of [from, to): after the server and the pool are gone.
int asked_by(test::FakePool& fake, std::uint64_t from, std::uint64_t to) {
    std::scoped_lock lock(fake.mutex);
    int n = 0;
    for (const auto& [login, reads] : fake.reads_by) {
        n += std::ranges::any_of(reads, [&](const auto& r) { return r.first < to && r.first + r.second > from; }) ? 1 : 0;
    }
    return n;
}

} // namespace

TEST_CASE("play: on slow connections a seek's first bytes come over several at once; one right after another and one after a pause need no login") {
    play::Server::Options o;
    o.release_after = 300ms;
    o.housekeeping = 50ms;
    const std::uint64_t size = 256 * mib; // its 97 % is 3.7 MiB short of the warm part's last 4 MiB
    Played t(size, o, 14);
    t.fake.shared = true;
    // About 1.6 MiB/s per connection, as a Storage Box's, in 128 KiB 80 ms apart: a seek's 512 KiB
    // piece is 4 of them. The seek waits for its slowest connection, whose thread on a busy machine
    // waits for the CPU each time its bytes come: in 16 KiB 10 ms apart (32 of them) a seek took
    // 3 s, not 0.5, and in 64 KiB (8) up to 1.6 s.
    t.fake.slice = std::size_t{128} << 10;
    t.fake.slow_all = 80ms;
    auto f = t.file(8);     // a Storage Box's counts (src/gui/app.cpp)
    f.ahead = 32 * mib;
    f.depth = 4;
    f.spares = 2;
    const auto address = t.start(std::move(f));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    const int logins = t.fake.logins.load();
    // As ffmpeg's first frame: 3 MiB from the seek, then the connection closed (chunk D's box runs:
    // 1.7-1.9 s, and 3.2-3.6 s for the one right after; here 2.0 and 3.0 s before chunk E).
    const std::uint64_t half = size / 2;
    const std::uint64_t near_end = size / 100 * 97;
    const auto first = seek(*u, t.content, half, 3 * mib);
    CHECK(first.right);
    CHECK(first.took < 1500ms);
    const auto next = seek(*u, t.content, near_end, 3 * mib); // its connections still busy with the first one's
    CHECK(next.right);
    CHECK(next.took < 3s);
    // A pause past release_after with nobody waiting for a seat: the connections stay.
    std::this_thread::sleep_for(1s);
    CHECK(t.server.value().stats().connected == 8);
    const auto after = seek(*u, t.content, size / 4, 3 * mib);
    CHECK(after.right);
    CHECK(after.took < 1500ms);
    CHECK(t.fake.logins.load() == logins);
    t.server.reset();
    t.pool.reset(); // the sessions close and say what they were asked for
    CHECK(asked_by(t.fake, half, half + 4 * mib) >= 6);
    CHECK(asked_by(t.fake, near_end, near_end + 4 * mib) >= 3);
}

TEST_CASE("play: an idle stream gives its connections back at once when a download waits for a seat; the download takes them without a login") {
    play::Server::Options o;
    o.release_after = 200ms;
    o.free_after = 30s;
    o.housekeeping = 50ms;
    Played t(30 * mib, o, 2);
    // The stream's 2 connections both log in during its warm part: no READ is answered before
    // (on a busy machine one connection read it all before the others' threads ran, so they never
    // logged in).
    t.fake.reads_wait_for_logins = 2;
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    std::this_thread::sleep_for(500ms);
    CHECK(t.server.value().stats().seats == 2); // nobody waits: kept
    const int logins = t.fake.logins.load();
    const int download = t.connections.new_id();
    t.connections.join("Main", download, 2);
    std::stop_source give_up;
    std::jthread limit([&](const std::stop_token& stop) {
        for (int i = 0; i < 100 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(50ms);
        give_up.request_stop();
    });
    const auto t0 = std::chrono::steady_clock::now();
    const bool seated = t.connections.acquire("Main", download, give_up.get_token(), false);
    CHECK(seated);
    CHECK(std::chrono::steady_clock::now() - t0 < 1500ms);
    limit.request_stop();
    {
        const auto lease = t.pool->acquire();
        CHECK(lease.has_value());
        CHECK(t.fake.logins.load() == logins); // Play's connection, back in the pool
    }
    if (seated) t.connections.release("Main", download);
    t.connections.leave("Main", download);
    // The stream plays on, its connections taken again.
    CHECK(ask(*u, "Range: bytes=20000000-20999999\r\n").body == t.content.substr(20000000, 1000000));
}

TEST_CASE("play: an idle stream gives its connections back to a download that holds some below its share and never waits") {
    play::Server::Options o;
    o.release_after = 200ms;
    o.free_after = 30s;
    o.housekeeping = 50ms;
    Played t(30 * mib, o, 8);
    // The stream's 2 connections both log in during its warm part: no READ is answered before
    // (on a busy machine one connection read it all before the others' threads ran, so they never
    // logged in).
    t.fake.reads_wait_for_logins = 2;
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    std::this_thread::sleep_for(500ms);
    CHECK(t.server.value().stats().seats == 2); // nobody else on the server: kept
    // A folder's big file held to its share by Play's weight (8 × 2/6): it takes one at once and
    // never waits, so only holding one tells Play it's there.
    const int download = t.connections.new_id();
    t.connections.join("Main", download, 2);
    CHECK(t.connections.share("Main", download) < 8);
    const bool seated = t.connections.acquire("Main", download, {}, false);
    CHECK(seated);
    CHECK(within(o.release_after + 1s, [&] { return t.server.value().stats().seats == 0; }));
    CHECK(within(1s, [&] { return t.connections.share("Main", download) == 8; })); // Play left
    if (seated) t.connections.release("Main", download);
    t.connections.leave("Main", download);
}

TEST_CASE("play: kept idle connections get keepalives; one whose link failed is dropped, and the next request logs in again") {
    play::Server::Options o;
    o.keepalive = 200ms;
    const Scratch dir("keepalive");
    const LogOn log(dir.path);
    Played t(40 * mib, o, 4);
    // The stream's 2 connections both log in during its warm part: no READ is answered before
    // (on a busy machine one connection read it all before the others' threads ran, so they never
    // logged in).
    t.fake.reads_wait_for_logins = 2;
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    CHECK(within(2s, [&] { return t.fake.pings.load() >= 2; }));
    CHECK(t.server.value().stats().connected == 2);
    const int logins = t.fake.logins.load();
    t.fake.closed = logins; // the links died meanwhile
    CHECK(within(2s, [&] { return t.server.value().stats().connected == 0; }));
    CHECK(t.server.value().stats().seats == 2); // the seats stay
    CHECK(ask(*u, "Range: bytes=30000000-30999999\r\n").body == t.content.substr(30000000, 1000000));
    CHECK(t.fake.logins.load() > logins);
    // One line in grab.log for the pause, not one for each connection.
    const auto lines = log.play_lines();
    INFO(util::join(lines, "\n"));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].contains("\tplay\tMain\ta.mp4\t\ta connection kept through a pause was gone (its keepalive failed)\t"));
}

TEST_CASE("play: a stream whose jump host's login is refused once it runs says which server to edit, in grab.log") {
    play::Server::Options o;
    o.keepalive = 100ms;
    const Scratch dir("refused-later");
    const LogOn log(dir.path);
    Played t(40 * mib, o, 4);
    const auto address = t.start(t.file(1));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    t.fake.closed = t.fake.logins.load(); // the link died
    CHECK(within(20s, [&] { return t.srv().stats().connected == 0; }));
    t.fake.login_fails = budget::Failure::fatal; // nothing logs in meanwhile: no request is open
    t.fake.login_problem = {.stage = ssh::Stage::login, .kind = ssh::Kind::password_refused};
    t.fake.login_from = budget::From::jump_host;
    CHECK(ask(*u, "Range: bytes=30000000-30999999\r\n").body.empty());
    CHECK(within(20s, [&] {
        return std::ranges::any_of(log.play_lines(), [](const std::string& line) {
            return line.contains("reads stopped: can't log in to Main: ") && line.contains("Edit the jump host in Settings to try again");
        });
    }));
}

TEST_CASE("play: kept connections the server closed during a pause are replaced, and the request after it is served") {
    play::Server::Options o;
    o.rested_after = 300ms;
    const Scratch dir("rested");
    const LogOn log(dir.path);
    Played t(40 * mib, o, 4);
    // The stream's 4 connections all 4 log in during its warm part: no READ is answered before
    // (on a busy machine one connection read it all before the others' threads ran, so they never
    // logged in).
    t.fake.reads_wait_for_logins = 4;
    const auto address = t.start(t.file(4));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    CHECK(ask(*u, "Range: bytes=10000000-10999999\r\n").body == t.content.substr(10000000, 1000000));
    std::this_thread::sleep_for(600ms);
    CHECK(t.server.value().stats().connected == 4);
    const int logins = t.fake.logins.load();
    t.fake.closed = logins; // every connection kept: closed by the server meanwhile
    // Four breaks in a row, none of them counting: each connection is replaced.
    CHECK(ask(*u, "Range: bytes=30000000-30999999\r\n").body == t.content.substr(30000000, 1000000));
    CHECK(t.fake.logins.load() > logins);
    // One line in grab.log for the pause, not one for each connection (a lane may be writing it).
    // A connection that never had a reply before the pause isn't counted as kept through it: its
    // break is a line of its own ("lost a connection").
    auto pause_lines = [&] {
        std::vector<std::string> out;
        for (auto& line : log.play_lines()) {
            if (line.contains(" MiB\ta connection kept through a pause was gone: ")) out.push_back(std::move(line));
        }
        return out;
    };
    CHECK(within(2s, [&] { return !pause_lines().empty(); }));
    const auto lines = pause_lines();
    INFO(util::join(log.play_lines(), "\n"));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].contains("\tplay\tMain\ta.mp4\tat "));
}

TEST_CASE("play: while a stream warms up or a request waits for bytes, the server's downloads keep Play's depth; then their own again") {
    Played t(64 * mib);
    t.fake.slice = std::size_t{16} << 10;
    t.fake.slow_all = 5ms; // the warm part takes a while
    auto f = t.file(2);
    f.depth = 4;
    CHECK(t.connections.read_depth("Main", fetch::grab_depth) == fetch::grab_depth);
    std::expected<std::string, std::string> address;
    std::thread play([&] { address = t.start(f); });
    CHECK(within(2s, [&] { return t.connections.read_depth("Main", fetch::grab_depth) == 4; }));
    play.join();
    REQUIRE_MESSAGE(address, address.error());
    // In, and no request: back to their own depth urgent_hold later.
    CHECK(within(fetch::urgent_hold + 2s, [&] { return t.connections.read_depth("Main", fetch::grab_depth) == fetch::grab_depth; }));
    const auto u = url_of(*address);
    REQUIRE(u);
    // A request for bytes not in the cache waits for them.
    Response r;
    std::thread player([&] { r = ask(*u, "Range: bytes=40000000-49999999\r\n"); });
    CHECK(within(2s, [&] { return t.connections.read_depth("Main", fetch::grab_depth) == 4; }));
    player.join();
    CHECK(r.body == t.content.substr(40000000, 10000000));
    CHECK(within(fetch::urgent_hold + 2s, [&] { return t.connections.read_depth("Main", fetch::grab_depth) == fetch::grab_depth; }));
}

TEST_CASE("play: a far seek after the stream's connections went back gets its bytes at once, though a download at its share holds every seat; the download goes on") {
    play::Server::Options o;
    o.release_after = 200ms;
    o.free_after = 60s;
    o.housekeeping = 50ms;
    // Without the seat rule (budget::ServerPool::should_yield) the seek waited here for a seat that
    // never came, then ended without a byte (the live runs: 8 far seeks of 9 closed after 30 s).
    o.stalled_after = 10s;
    const Scratch dir("seek-seat");
    Played t(64 * mib, o, 1); // the server's only seat: the download's at its share of 1
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const auto u = url_of(*address);
    REQUIRE(u);
    const auto target = dir.path / "big.bin";
    Downloading download(t.connections, target, 48 * mib);
    // No request for release_after with the download waiting: the stream's connections go back
    // (it takes them) and the download reads.
    REQUIRE(within(10s, [&] {
        return download.received > 0 && t.server.value().stats().seats == 0 && t.connections.active("Main", 1) == 1;
    }));
    const auto sought = seek(*u, t.content, 40 * mib, mib); // outside the warm part: a seat and a login
    CHECK(sought.right);
    CHECK(sought.took < 5s);
    // The download stepped aside at its next reply and goes on once the stream's seat is back.
    download.hurry();
    CHECK(within(60s, [&] { return download.done.load(); }));
    CHECK(download.result.outcome == fetch::Outcome::done);
    CHECK(util::read_file(target).value_or("") == download.content);
}

TEST_CASE("play: a Play starts at once while a download at its share holds every seat; the download takes its seat back") {
    play::Server::Options o;
    o.release_after = 200ms;
    o.housekeeping = 50ms;
    const Scratch dir("start-seat");
    Played t(64 * mib, o, 1);
    const auto target = dir.path / "big.bin";
    Downloading download(t.connections, target, 48 * mib);
    REQUIRE(within(10s, [&] { return download.received > 0 && t.connections.active("Main", 1) == 1; }));
    // Live run 4: Play's start waited 70.5 s for a download's range to end. Without the seat rule
    // it waited here until the download was done (12 s at its pace).
    std::stop_source give_up;
    std::jthread watchdog([&](const std::stop_token& stop) {
        for (int i = 0; i < 400 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(50ms);
        give_up.request_stop();
    });
    const auto t0 = std::chrono::steady_clock::now();
    const auto address = t.start(t.file(2), give_up.get_token());
    const auto took = std::chrono::steady_clock::now() - t0;
    watchdog.request_stop();
    REQUIRE_MESSAGE(address, address.error());
    CHECK(took < 5s);
    CHECK(download.received < download.content.size());
    download.hurry();
    CHECK(within(60s, [&] { return download.done.load(); }));
    CHECK(download.result.outcome == fetch::Outcome::done);
    CHECK(util::read_file(target).value_or("") == download.content);
}

TEST_CASE("play: grab.log says why a request ended early and how its connections stood, and when a first byte came late; nothing for requests that went well") {
    const Scratch dir("log");
    const LogOn log(dir.path);
    play::Server::Options o;
    o.release_after = 200ms;
    o.free_after = 60s;
    o.housekeeping = 50ms;
    o.stalled_after = 3s; // as the 30 s
    o.slow_first_byte = 300ms;
    Played t(40 * mib, o, 1);
    const auto address = t.start(t.file(2));
    REQUIRE_MESSAGE(address, address.error());
    const Url u = url_of(*address).value_or(Url{});
    REQUIRE(u.port != 0);
    CHECK(ask(u, "Range: bytes=0-99\r\n").body == t.content.substr(0, 100)); // from the cache, at once
    CHECK(log.play_lines().empty());
    // Another user of the server that never steps aside (a walk's seat) takes the only seat once
    // the stream's connections went back.
    const int walk = t.connections.new_id();
    t.connections.join("Main", walk, 4);
    std::atomic<bool> held{false};
    std::jthread holding([&](const std::stop_token& stop) { held = t.connections.acquire("Main", walk, stop, false); });
    REQUIRE(within(10s, [&] { return held.load() && t.server.value().stats().seats == 0; }));
    // A far request: the stream's connections wait for a seat, no byte comes, and the request ends
    // after stalled_after with a line saying so.
    const auto stalled = ask(u, std::format("Range: bytes={}-{}\r\n", 20 * mib, 21 * mib - 1));
    CHECK(stalled.status == 206);
    CHECK(stalled.body.empty());
    CHECK(within(2s, [&] { return !log.play_lines().empty(); })); // a lane may be writing it still
    auto lines = log.play_lines();
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].contains("\tplay\tMain\ta.mp4\t20.0-21.0 MiB\tended early at 20.0 MiB before its first byte: no bytes for 3 s\t"));
    CHECK(lines[0].contains("waiting their turn"));
    CHECK(lines[0].contains(" · Main: 1 of 1 in use, none Play's"));
    // Its first byte late: it can't come before the walk gives its seat back, which it does once the
    // request has waited well past slow_first_byte.
    Response late;
    std::jthread player([&] { late = ask(u, std::format("Range: bytes={}-{}\r\n", 30 * mib, 31 * mib - 1)); });
    CHECK(within(5s, [&] { return t.server.value().stats().clients == 1; }));
    const auto asked = std::chrono::steady_clock::now();
    CHECK(within(5s, [&] { return std::chrono::steady_clock::now() - asked > o.slow_first_byte + 1500ms && t.connections.full("Main"); }));
    t.connections.release("Main", walk);
    t.connections.leave("Main", walk);
    player.join();
    CHECK(late.body == t.content.substr(30 * mib, mib));
    // The lines with `text` (a lane may be writing one as the request ends: waited for, not read
    // at once). Another may come between them on a busy runner (a later wait past 300 ms).
    auto with = [&](std::string_view text) {
        return std::ranges::count_if(log.play_lines(), [&](const std::string& line) { return line.contains(text); });
    };
    CHECK(within(2s, [&] { return with("\tfirst byte after ") == 1; }));
    // Past the end, as a player asks of a file that grew on the server since Play began.
    CHECK(ask(u, std::format("Range: bytes={}-\r\n", 40 * mib + 1)).status == 416);
    CHECK(within(2s, [&] { return with("\tasked past the end\t") == 1; }));
    lines = log.play_lines();
    INFO(util::join(lines, "\n"));
    REQUIRE(lines.size() >= 3);
    CHECK(lines[1].contains("\tplay\tMain\ta.mp4\t30.0-31.0 MiB\tfirst byte after "));
    CHECK(lines[1].contains("waiting their turn"));
    CHECK(lines.back().ends_with(
        std::format("\tplay\tMain\ta.mp4\tbytes={}-\tasked past the end\tthe file had 40.0 MiB when Play began", 40 * mib + 1)));
    for (const auto& line : lines) CHECK_FALSE(line.contains(u.token)); // never the address's token
}

TEST_CASE("play: grab.log says when a request waited long for its bytes after its first, once a request") {
    const Scratch dir("log-wait");
    const LogOn log(dir.path);
    play::Server::Options o;
    o.housekeeping = 50ms;
    o.slow_first_byte = 300ms;
    Played t(40 * mib, o, 1);
    auto f = t.file(1);
    f.ahead = mib;
    const auto address = t.start(f);
    REQUIRE_MESSAGE(address, address.error());
    const Url u = url_of(*address).value_or(Url{});
    REQUIRE(u.port != 0);
    // The warm part in, nothing on its way: the start and the last 4 MiB in memory.
    CHECK(within(5s, [&] {
        const auto st = t.srv().stats();
        return st.connected == 1 && st.idle == 1;
    }));
    const std::uint64_t head_end = t.srv().stats().cached - 4 * mib;
    REQUIRE(head_end > mib);
    // From then on each read waits 1 s: a request starting in memory gets its first byte at once,
    // then waits for the rest.
    t.fake.slow_from_now = 1000;
    const auto r = ask(u, std::format("Range: bytes={}-{}\r\n", head_end - mib, head_end + (16 << 10) - 1));
    CHECK(r.body == t.content.substr(head_end - mib, mib + (16 << 10)));
    CHECK(within(2s, [&] { return !log.play_lines().empty(); }));
    const auto lines = log.play_lines();
    INFO(util::join(lines, "\n"));
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].contains("\tplay\tMain\ta.mp4\t"));
    CHECK(lines[0].contains("\twaited "));
    CHECK(lines[0].contains(" s for bytes at "));
    CHECK(lines[0].contains(" s: Play's connections: "));
}
