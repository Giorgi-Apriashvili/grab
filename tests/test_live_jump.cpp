#include <doctest/doctest.h>

// grab's own client through a jump host on a live server (JUMPHOSTS.md chunk 0, section 3.2's
// points; the live checker runs them one at a time, point 1 first). Main is both the jump host
// and, through it, the server (Main reaching itself at 127.0.0.1). Lines start with "hook: "; no
// password is printed.
//
//   GRAB_TEST_JUMP           user@host:port of the jump host (ssh-agent login)
//   GRAB_TEST_JUMP_TARGET    [user@]host:port of the server as the jump host reaches it
//                            (127.0.0.1:39909; the jump host's user unless given). A "connect failed"
//                            there falls back to the jump host's own host:port.
//   GRAB_TEST_KNOWN_HOSTS    a known_hosts pinning the jump host under its host:port and the
//                            server under the target's ([127.0.0.1]:39909)
//   GRAB_TEST_JUMP_MIB       the reads' size in MiB (8 for point 1, 32 for 2, 64 for 3, 9, 11)
//
// Point 1 runs with those alone; each other point needs its own variable as well (its case says
// which, and the logins on the server at most at once, the jump host's counted). Writes only
// /tmp/grab-jump-<random> (and /tmp/grab-jump-big for point 12) on the server, removed at the end.
// Every case ends with jump::stop_all, so no jump-host login lingers into the next.

#include "conn_budget.hpp"
#include "jump.hpp"
#include "live_tools.hpp"
#include "sftp.hpp"
#include "ssh.hpp"
#include "util.hpp"

#include <openssl/evp.h>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <psapi.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace grab;
using namespace grab::test::live;
using namespace std::chrono_literals;

namespace {

// [user@]host:port into a Target logging in through ssh-agent with GRAB_TEST_KNOWN_HOSTS.
std::optional<ssh::Target> target_at(const std::string& where, const std::string& default_user = "") {
    const auto known = util::getenv_utf8("GRAB_TEST_KNOWN_HOSTS");
    const auto at = where.find('@');
    const auto colon = where.rfind(':');
    if (!known || colon == std::string::npos || (at != std::string::npos && colon < at)) return std::nullopt;
    ssh::Target t;
    t.user = at == std::string::npos ? default_user : where.substr(0, at);
    const auto host_from = at == std::string::npos ? 0 : at + 1;
    t.host = where.substr(host_from, colon - host_from);
    t.port = std::stoi(where.substr(colon + 1));
    t.known_hosts = util::path_from_utf8(*known);
    t.agent = true;
    return t;
}

// The jump host and the server through it, from the environment, when `also` (a point's own
// variable, or none) is set too.
struct Route {
    ssh::Jump jump;
    ssh::Target server;
    // The server's Target through `jump` as it is now (after a change to jump.target).
    void rejoin() { server.jump = ssh::JumpRef(jump); }
};
std::optional<Route> route_from_env(const char* also = nullptr) {
    const auto jump_at = util::getenv_utf8("GRAB_TEST_JUMP");
    const auto target_where = util::getenv_utf8("GRAB_TEST_JUMP_TARGET");
    if (!jump_at || !target_where || (also && !util::getenv_utf8(also))) return std::nullopt;
    auto j = target_at(*jump_at);
    if (!j) return std::nullopt;
    auto s = target_at(*target_where, j->user);
    if (!s) return std::nullopt;
    Route r{.jump = ssh::Jump{.name = "Main", .target = *j, .server = {}}, .server = *s};
    r.rejoin();
    return r;
}
constexpr std::string_view skipped = "skipped: GRAB_TEST_JUMP / GRAB_TEST_JUMP_TARGET / GRAB_TEST_KNOWN_HOSTS";

// The server at the jump host's own address, directly (pinned under its own name already).
ssh::Target direct(const Route& r) {
    ssh::Target t = r.server;
    t.host = r.jump.target.host;
    t.port = r.jump.target.port;
    t.jump = {};
    return t;
}

// Every jump-host login ended when a case ends, whatever happened.
struct StopAll {
    StopAll() = default;
    ~StopAll() {
        jump::stop_all();
        ssh::allow_connections();
    }
    StopAll(const StopAll&) = delete;
    StopAll& operator=(const StopAll&) = delete;
};

// Removes `dir` on the server through a login of `t` (as it is then: log_in may move the route's
// target) when it goes, whatever happened. A new login: declared before the case's connections, so
// that they are gone by then (the logins at once stay within the case's count).
struct RemoveAfter {
    const ssh::Target& t;
    std::string dir;
    RemoveAfter(const ssh::Target& t, std::string dir) : t(t), dir(std::move(dir)) {}
    RemoveAfter(const RemoveAfter&) = delete;
    RemoveAfter& operator=(const RemoveAfter&) = delete;
    ~RemoveAfter() {
        try {
            ssh::allow_connections();
            ssh::Connection c(t);
            const auto gone = c.run(std::format("rm -rf {}", dir));
            say(std::format("removed {}: {}", dir, yes(gone.status == 0)));
        } catch (const std::exception& e) {
            std::fputs("hook: removing the folder failed: ", stdout);
            std::fputs(e.what(), stdout);
            std::fputs("\n", stdout);
        } catch (...) {
            std::fputs("hook: removing the folder failed\n", stdout);
        }
    }
};

// A login to the server through the jump host, falling back to the jump host's own address when
// it can't reach the target (Main's sshd not listening on 127.0.0.1).
std::unique_ptr<ssh::Connection> log_in(Route& r) {
    try {
        return std::make_unique<ssh::Connection>(r.server);
    } catch (const ssh::Error& e) {
        if (std::string_view(e.what()).find("couldn't reach") == std::string_view::npos) throw;
        say(std::format("{}: trying {}:{} instead", e.what(), r.jump.target.host, r.jump.target.port));
        r.server.host = r.jump.target.host;
        r.server.port = r.jump.target.port;
        return std::make_unique<ssh::Connection>(r.server);
    }
}

// `size` random bytes in dir/name on the server, made by `c`: their MD5.
std::string make_file(ssh::Connection& c, const std::string& dir, const std::string& name, std::uint64_t size) {
    const auto made = c.run(std::format("umask 077 && mkdir -p {0} && head -c {1} /dev/urandom > {0}/{2} && md5sum "
                                        "{0}/{2}",
                                        dir, size, name));
    REQUIRE_MESSAGE(made.status == 0, made.err);
    REQUIRE(made.out.size() >= 32);
    return made.out.substr(0, 32);
}

// MD5 of bytes that come out of order (sftp::read_range's pieces).
class Md5 {
public:
    Md5() : ctx_(EVP_MD_CTX_new()) { EVP_DigestInit_ex(ctx_, EVP_md5(), nullptr); }
    ~Md5() { EVP_MD_CTX_free(ctx_); }
    Md5(const Md5&) = delete;
    Md5& operator=(const Md5&) = delete;
    void add(std::uint64_t at, std::string_view bytes) {
        waiting_.emplace(at, std::string(bytes));
        for (auto it = waiting_.find(next_); it != waiting_.end(); it = waiting_.find(next_)) {
            EVP_DigestUpdate(ctx_, it->second.data(), it->second.size());
            next_ += it->second.size();
            waiting_.erase(it);
        }
    }
    std::string hex() {
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
        unsigned int len = 0;
        EVP_DigestFinal_ex(ctx_, digest.data(), &len);
        std::string out;
        for (unsigned int i = 0; i < len; ++i) out += std::format("{:02x}", digest[i]);
        return out;
    }

private:
    EVP_MD_CTX* ctx_;
    std::map<std::uint64_t, std::string> waiting_;
    std::uint64_t next_ = 0;
};

#ifdef _WIN32
double cpu_seconds() {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const auto value = [](FILETIME f) { return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    return static_cast<double>(value(kernel) + value(user)) / 1e7;
}
std::uint64_t working_set() {
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
    return counters.WorkingSetSize;
}
#else
double cpu_seconds() { return 0; }
std::uint64_t working_set() { return 0; }
#endif

// A whole file read over SFTP on `c`: its MD5, the time, the longest wait between two pieces, the
// bytes read so far kept in `progress` (another thread watches it). `stall` stops the reader (it
// takes nothing off its socket) for that long after the first piece: a stopped reader.
struct Read {
    std::string md5;
    double took = 0;
    double longest_gap = 0;
};
Read read_file(ssh::Connection& c, const std::string& file, std::uint64_t size, std::atomic<std::uint64_t>* progress = nullptr,
               std::chrono::seconds stall = 0s) {
    auto channel = c.open_sftp();
    sftp::Client s(*channel);
    s.start();
    const auto h = sftp::open_file(s, file);
    REQUIRE_MESSAGE(h, code_of(h));
    Md5 md5;
    Read out;
    const auto started = Clock::now();
    auto last = started;
    bool stalled = stall.count() == 0;
    const auto r = sftp::read_range(s, *h, 0, size, [&](std::uint64_t at, std::string_view bytes) {
        const auto now = Clock::now();
        out.longest_gap = std::max(out.longest_gap, seconds(now - last));
        last = now;
        md5.add(at, bytes);
        if (progress) *progress += bytes.size();
        if (!stalled) {
            stalled = true;
            say(std::format("the reader stops for {} s", stall.count()));
            std::this_thread::sleep_for(stall);
            last = Clock::now();
        }
    });
    out.took = seconds(Clock::now() - started);
    if (auto closed = sftp::close_file(s, *h); !closed) {
        // A handle that fails to close doesn't spoil what was read.
    }
    REQUIRE_MESSAGE(r, code_of(r));
    out.md5 = md5.hex();
    return out;
}

double mib_per_s(std::uint64_t bytes, double took) {
    return took > 0 ? static_cast<double>(bytes) / static_cast<double>(mib) / took : 0;
}

void say_read(std::string_view how, std::uint64_t size, const Read& r, const std::string& md5) {
    const bool same = r.md5 == md5;
    CHECK(same);
    say(std::format("{}: {} MiB in {:.2f} s, {:.1f} MiB/s, the longest wait {:.2f} s, MD5 matches: {}", how,
                    size / mib, r.took, mib_per_s(size, r.took), r.longest_gap, yes(same)));
}

// A file of grab's test bytes written over SFTP on `c`: the time and the longest wait between two
// acknowledgements, the bytes acknowledged kept in `progress`.
std::pair<double, double> write_file(ssh::Connection& c, const std::string& file, std::uint64_t size, const Data& data,
                                     std::atomic<std::uint64_t>* progress = nullptr) {
    auto channel = c.open_sftp();
    sftp::Client s(*channel);
    s.start();
    const auto h = sftp::open_file(s, file, sftp::OpenFlags::write | sftp::OpenFlags::creat | sftp::OpenFlags::excl);
    REQUIRE_MESSAGE(h, code_of(h));
    std::vector<char> buffer(std::size_t{1} << 20);
    const auto started = Clock::now();
    auto last = started;
    double longest = 0;
    const auto w = sftp::write_range(
        s, *h, 0, size,
        [&](std::uint64_t at, std::uint32_t n) {
            if (buffer.size() < n) buffer.resize(n);
            data.fill(at, std::span(buffer.data(), n));
            return std::string_view(buffer.data(), n);
        },
        [&](std::uint64_t, std::uint32_t n) {
            const auto now = Clock::now();
            longest = std::max(longest, seconds(now - last));
            last = now;
            if (progress) *progress += n;
        });
    const auto closed = sftp::close_file(s, *h);
    REQUIRE_MESSAGE(w, code_of(w));
    REQUIRE_MESSAGE(closed, code_of(closed));
    return {seconds(Clock::now() - started), longest};
}

// The md5sum of `file` on the server, by `c`.
std::string server_md5_of(ssh::Connection& c, const std::string& file) {
    const auto summed = c.run("md5sum " + file);
    REQUIRE_MESSAGE(summed.status == 0, summed.err);
    return summed.out.substr(0, 32);
}

// What a login or a read ended with.
template <class F> std::string outcome(F&& f) {
    try {
        f();
        return "worked";
    } catch (const ssh::Error& e) {
        return std::format("{} ({})", e.what(), e.kind == budget::Failure::refused ? "refused"
                                                  : e.kind == budget::Failure::fatal ? "fatal"
                                                                                     : "other");
    } catch (const std::exception& e) {
        return e.what();
    }
}

// A known_hosts beside the test's: GRAB_TEST_KNOWN_HOSTS with `extra` lines (or only them).
std::filesystem::path known_hosts_with(std::string_view name, const std::string& extra, bool keep_original = true) {
    const auto path = std::filesystem::temp_directory_path() / std::format("grab-test-live-jump-{}", name);
    const std::string original = keep_original ? util::read_file(util::path_from_utf8(*util::getenv_utf8("GRAB_TEST_KNOWN_HOSTS")))
                                                     .value_or("")
                                               : std::string();
    REQUIRE(util::write_file_atomic(path, original + extra));
    return path;
}

std::string main_key(const Route& r) {
    // The pinned key of the jump host, as known_hosts holds it ("ssh-ed25519 AAAA...").
    const std::string text = util::read_file(r.jump.target.known_hosts).value_or("");
    for (const auto& line : util::split(text, '\n')) {
        const auto fields = util::split(util::trim(line), ' ');
        if (fields.size() >= 3 && fields[0] == std::format("[{}]:{}", r.jump.target.host, r.jump.target.port)) {
            return fields[1] + " " + fields[2];
        }
    }
    return {};
}

} // namespace

TEST_CASE("jump: live, point 1: a server session through the jump host: login, SFTP, a read, an upload, md5sum, find "
          "(GRAB_TEST_JUMP)") {
    // Logins on the server at most at once: 2 (the jump host's, the server's through it).
    auto r = route_from_env();
    if (!r) {
        MESSAGE(skipped, " not set");
        return;
    }
    const StopAll stop;
    const std::string dir = "/tmp/grab-jump-" + token();
    const RemoveAfter remove(r->server, dir);
    say(std::format("route: {}:{} {}", r->server.host, r->server.port, ssh::route_said(r->server)));
    const auto started = Clock::now();
    const auto c = log_in(*r);
    say(std::format("the jump host's login, the channel and the server's login: {:.0f} ms in all, {}",
                    seconds(Clock::now() - started) * 1000, c->algorithms()));
    CHECK(jump::logins() == 1);
    CHECK(jump::running() == 1);
    {
        auto channel = c->open_sftp();
        sftp::Client s(*channel);
        s.start();
        const auto listed = sftp::list(s, "/tmp");
        REQUIRE_MESSAGE(listed, code_of(listed));
        say(std::format("SFTP listing of /tmp: {} entries", listed->size()));
    }
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_MIB", 8) * mib;
    const auto md5 = make_file(*c, dir, "data", size);
    say_read("read through the jump host", size, read_file(*c, dir + "/data", size), md5);

    const std::uint64_t up_size = std::uint64_t{4} * mib;
    const Data data(0x6a756d70);
    const auto [up_took, up_gap] = write_file(*c, dir + "/up", up_size, data);
    say(std::format("upload of {} MiB through the jump host: {:.2f} s, {:.1f} MiB/s", up_size / mib, up_took,
                    mib_per_s(up_size, up_took)));
    const bool same = server_md5_of(*c, dir + "/up") == data.md5(up_size);
    CHECK(same);
    say(std::format("the server's md5sum of the upload matches: {}", yes(same)));

    // find, on a command channel that waits on the pair's end (non-blocking).
    const auto found = c->run(std::format("find {} -type f | sort", dir));
    REQUIRE_MESSAGE(found.status == 0, found.err);
    CHECK(found.out == std::format("{0}/data\n{0}/up\n", dir));
    say(std::format("find: {}", util::join(util::split(util::trim(found.out), '\n'), ", ")));
    CHECK(jump::logins() == 1);
}

TEST_CASE("jump: live, point 2: two connections on one jump-host login read at once; one stopped, the other keeps its "
          "speed (GRAB_TEST_JUMP_PARALLEL)") {
    // At most at once: 3 (the jump host's, 2 server logins through it).
    auto r = route_from_env("GRAB_TEST_JUMP_PARALLEL");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_PARALLEL not set");
        return;
    }
    const StopAll stop;
    const std::string dir = "/tmp/grab-jump-" + token();
    const RemoveAfter remove(r->server, dir);
    const int tried = jump::logins_tried();
    const auto c1 = log_in(*r);
    const auto c2 = std::make_unique<ssh::Connection>(r->server);
    CHECK(jump::logins_tried() == tried + 1);
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_MIB", 32) * mib;
    const auto md5 = make_file(*c1, dir, "data", size);
    say_read("one alone", size, read_file(*c1, dir + "/data", size), md5);
    {
        Read a;
        Read b;
        const auto started = Clock::now();
        {
            std::jthread first([&] { a = read_file(*c1, dir + "/data", size); });
            std::jthread second([&] { b = read_file(*c2, dir + "/data", size); });
        }
        const double took = seconds(Clock::now() - started);
        say_read("two at once, the first", size, a, md5);
        say_read("two at once, the second", size, b, md5);
        say(std::format("two at once: {:.1f} MiB/s in all", mib_per_s(2 * size, took)));
    }
    {
        // The second stops for 10 s mid-read (backpressure): the first goes on at its speed.
        std::atomic<std::uint64_t> second_bytes{0};
        Read a;
        Read b;
        std::jthread second([&] { b = read_file(*c2, dir + "/data", size, &second_bytes, 10s); });
        std::this_thread::sleep_for(1s);
        a = read_file(*c1, dir + "/data", size);
        say_read("beside a stopped reader", size, a, md5);
        second.join();
        say_read("the stopped reader, in the end", size, b, md5);
    }
}

TEST_CASE("jump: live, point 3: the window: one download and two, through the jump host and directly; a reader stopped "
          "for a minute holds at most the window (GRAB_TEST_JUMP_WINDOW)") {
    // At most at once: 3 through the jump host, then 2 directly (after the jump host's login ended).
    auto r = route_from_env("GRAB_TEST_JUMP_WINDOW");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_WINDOW not set");
        return;
    }
    const StopAll stop;
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_MIB", 64) * mib;
    const auto stall = std::chrono::seconds(number_from_env("GRAB_TEST_JUMP_STALL", 60));
    const std::string dir = "/tmp/grab-jump-" + token();
    const ssh::Target cleanup = direct(*r);
    const RemoveAfter remove(cleanup, dir);
    std::string md5;
    {
        const auto c1 = log_in(*r);
        const auto c2 = std::make_unique<ssh::Connection>(r->server);
        md5 = make_file(*c1, dir, "data", size);
        say_read("through the jump host, one", size, read_file(*c1, dir + "/data", size), md5);
        const auto started = Clock::now();
        {
            std::jthread first([&] { (void)read_file(*c1, dir + "/data", size); });
            std::jthread second([&] { (void)read_file(*c2, dir + "/data", size); });
        }
        say(std::format("through the jump host, two at once: {:.1f} MiB/s in all",
                        mib_per_s(2 * size, seconds(Clock::now() - started))));
        // A reader stopped for a while: what grab holds meanwhile.
        const auto before = working_set();
        std::uint64_t most = before;
        // Stopped by its stop token: also when a REQUIRE inside read_file ends the case.
        std::jthread watch([&](const std::stop_token& stop) {
            while (!stop.stop_requested()) {
                most = std::max(most, working_set());
                std::this_thread::sleep_for(250ms);
            }
        });
        say_read("a reader stopped mid-read", size, read_file(*c1, dir + "/data", size, nullptr, stall), md5);
        watch.request_stop();
        watch.join();
        say(std::format("working set: {} MiB before, at most {} MiB while the reader was stopped (+{} MiB; the "
                        "window is {} MiB), {} MiB after",
                        before / mib, most / mib, (most - std::min(most, before)) / mib, jump::window / mib,
                        working_set() / mib));
        CHECK(most - std::min(most, before) < std::uint64_t{64} * mib);
    }
    jump::stop_all();
    std::this_thread::sleep_for(2s); // the jump host's TCP connection gone before the direct logins
    {
        const auto d1 = std::make_unique<ssh::Connection>(direct(*r));
        const auto d2 = std::make_unique<ssh::Connection>(direct(*r));
        say_read("directly, one", size, read_file(*d1, dir + "/data", size), md5);
        const auto started = Clock::now();
        {
            std::jthread first([&] { (void)read_file(*d1, dir + "/data", size); });
            std::jthread second([&] { (void)read_file(*d2, dir + "/data", size); });
        }
        say(std::format("directly, two at once: {:.1f} MiB/s in all", mib_per_s(2 * size, seconds(Clock::now() - started))));
        const Data data(0x77696e64);
        const auto [took, gap] = write_file(*d1, dir + "/up-direct", 4 * mib, data);
        say(std::format("directly, an upload of 4 MiB: {:.1f} MiB/s", mib_per_s(4 * mib, took)));
    }
}

TEST_CASE("jump: live, point 4: failures and their texts: a closed port, an unknown name, an untrusted jump host, a "
          "changed server key (GRAB_TEST_JUMP_FAILURES)") {
    // At most at once: 1 (the jump host's) and one handshake through it (the changed key).
    auto r = route_from_env("GRAB_TEST_JUMP_FAILURES");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_FAILURES not set");
        return;
    }
    const StopAll stop;
    const std::string key = main_key(*r);
    REQUIRE_FALSE(key.empty());
    const auto pinned = known_hosts_with("failures", std::format("[127.0.0.1]:1 {0}\n[nonexistent.invalid]:39909 {0}\n", key));
    auto t = r->server;
    t.known_hosts = pinned;
    t.port = 1;
    const auto closed_port = outcome([&] { ssh::Connection c(t); });
    say("a closed port through the jump host: " + closed_port);
    CHECK(closed_port.starts_with("Main couldn't reach 127.0.0.1:1 (is the server up"));
    t.host = "nonexistent.invalid";
    t.port = 39909;
    const auto unknown = outcome([&] { ssh::Connection c(t); });
    say("an unknown name through the jump host: " + unknown);
    CHECK(unknown.starts_with("Main couldn't reach nonexistent.invalid:39909"));
    std::filesystem::remove(pinned);

    // An untrusted jump host: refused before anything is dialled.
    jump::stop_all();
    auto untrusted = *r;
    untrusted.jump.target.known_hosts = known_hosts_with("untrusted", std::format("[127.0.0.1]:39909 {}\n", key), false);
    untrusted.rejoin();
    const auto asked = Clock::now();
    const auto not_trusted = outcome([&] { ssh::Connection c(untrusted.server); });
    say(std::format("an untrusted jump host: {} ({:.0f} ms)", not_trusted, seconds(Clock::now() - asked) * 1000));
    CHECK(not_trusted.starts_with("the jump host Main's host key isn't trusted yet: trust Main first"));
    CHECK(Clock::now() - asked < 500ms);
    std::filesystem::remove(untrusted.jump.target.known_hosts);
    jump::forget_failures();

    // A changed server key, read through the jump host (one handshake, no login).
    auto changed = r->server;
    changed.known_hosts = known_hosts_with("changed", std::format("[{}]:{} {}\n[{}]:{} ssh-ed25519 "
                                                                  "AAAAC3NzaC1lZDI1NTE5AAAAIICf9svRenC/PLKIL9nk6K/pxQgoiFC41wTNvoIncOxs\n",
                                                                  r->jump.target.host, r->jump.target.port, key,
                                                                  changed.host, changed.port),
                                       false);
    const auto changed_key = outcome([&] { ssh::Connection c(changed); });
    say("a changed server key: " + changed_key);
    CHECK(changed_key.find("host key has changed") != std::string::npos);
    std::filesystem::remove(changed.known_hosts);
}

TEST_CASE("jump: live, point 5: closing grab during the jump host's login, a channel open and a transfer ends each in "
          "under a second (GRAB_TEST_JUMP_QUIT)") {
    // At most at once: 2. The cut during the jump host's login is one handshake cut short on the server.
    auto r = route_from_env("GRAB_TEST_JUMP_QUIT");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_QUIT not set");
        return;
    }
    const StopAll stop;
    const std::string dir = "/tmp/grab-jump-" + token();
    const RemoveAfter remove(r->server, dir);
    const std::string key = main_key(*r);
    for (const std::string_view stage : {"login", "open", "transfer"}) {
        CAPTURE(stage);
        ssh::allow_connections();
        jump::stop_all();
        std::unique_ptr<ssh::Connection> held;
        ssh::Target t = r->server;
        if (stage == "open") {
            // A filtered address: the jump host's connect waits.
            t.host = "192.0.2.1";
            t.port = 22;
            t.connect_timeout = 60s;
            t.known_hosts = known_hosts_with("quit", std::format("192.0.2.1 {}\n", key));
        }
        std::atomic<std::uint64_t> progress{0};
        if (stage == "transfer") {
            held = log_in(*r);
            (void)make_file(*held, dir, "data", 64 * mib);
        }
        std::atomic<bool> ended{false};
        std::string said;
        std::jthread worker([&] {
            said = outcome([&] {
                if (stage == "transfer") (void)read_file(*held, dir + "/data", 64 * mib, &progress);
                else ssh::Connection c(t);
            });
            ended = true;
        });
        std::this_thread::sleep_for(stage == "login" ? 300ms : stage == "open" ? 2500ms : 1500ms);
        REQUIRE_FALSE(ended.load());
        const auto cut = Clock::now();
        ssh::close_all_connections();
        while (!ended && Clock::now() - cut < 5s) std::this_thread::sleep_for(5ms);
        const double took = seconds(Clock::now() - cut);
        while (jump::running() > 0 && Clock::now() - cut < 5s) std::this_thread::sleep_for(5ms);
        const double all = seconds(Clock::now() - cut);
        say(std::format("{}: ended {:.0f} ms after the cut ({}), every jump thread {:.0f} ms ({} MiB read)", stage,
                        took * 1000, said, all * 1000, progress.load() / mib));
        CHECK(took < 1.0);
        CHECK(all < 1.0);
        worker = {};
        held.reset();
        if (stage == "open") std::filesystem::remove(t.known_hosts);
    }
    ssh::allow_connections();
}

TEST_CASE("jump: live, point 6: the jump host's login cut mid-transfer: both connections see it, the next requests make "
          "one new login (GRAB_TEST_JUMP_CUT)") {
    // At most at once: 3, then 3 again once the cut login's TCP connection is gone.
    auto r = route_from_env("GRAB_TEST_JUMP_CUT");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_CUT not set");
        return;
    }
    const StopAll stop;
    const std::string dir = "/tmp/grab-jump-" + token();
    const RemoveAfter remove(r->server, dir);
    const std::uint64_t size = 64 * mib;
    {
        auto c1 = log_in(*r);
        auto c2 = std::make_unique<ssh::Connection>(r->server);
        (void)make_file(*c1, dir, "data", size);
        std::string a;
        std::string b;
        {
            std::jthread first([&] { a = outcome([&] { (void)read_file(*c1, dir + "/data", size); }); });
            std::jthread second([&] { b = outcome([&] { (void)read_file(*c2, dir + "/data", size); }); });
            std::this_thread::sleep_for(1500ms);
            jump::cut_logins();
        }
        say("the first connection after the cut: " + a);
        say("the second connection after the cut: " + b);
        CHECK(a != "worked");
        CHECK(b != "worked");
    }
    const auto gone = Clock::now();
    while (jump::running() > 0 && Clock::now() - gone < 10s) std::this_thread::sleep_for(20ms);
    CHECK(jump::running() == 0);
    say("the old login's thread ended; waiting 3 s for its TCP connection to go (netstat)");
    std::this_thread::sleep_for(3s);
    const int tried = jump::logins_tried();
    std::vector<std::unique_ptr<ssh::Connection>> again(2);
    {
        std::vector<std::jthread> threads;
        for (auto& c : again) threads.emplace_back([&] { c = std::make_unique<ssh::Connection>(r->server); });
    }
    CHECK(jump::logins_tried() == tried + 1);
    say(std::format("two connections after the cut: {} new jump-host login(s)", jump::logins_tried() - tried));
}

TEST_CASE("jump: live, point 8: Trust's scan through the jump host: 2 handshakes on 2 channels of one login "
          "(GRAB_TEST_JUMP_SCAN)") {
    // At most at once: 1 and a handshake through it (the second can't agree: cut short).
    auto r = route_from_env("GRAB_TEST_JUMP_SCAN");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_SCAN not set");
        return;
    }
    const StopAll stop;
    const int tried = jump::logins_tried();
    const ssh::Reach reach{.bind = "", .bind_from = "--bind", .connect_timeout = std::nullopt, .proxy = {},
                           .jump = r->server.jump};
    const auto started = Clock::now();
    const auto keys = ssh::scan_host_keys(r->server.host, r->server.port, 30s, {}, reach);
    REQUIRE_MESSAGE(keys, keys.error_or(ssh::Problem{}).what);
    say(std::format("scan through the jump host: {:.2f} s, {} key(s), {} jump-host login(s)", seconds(Clock::now() - started),
                    keys->size(), jump::logins_tried() - tried));
    CHECK(jump::logins_tried() == tried + 1);
    const std::string pinned = util::read_file(r->server.known_hosts).value_or("");
    for (const auto& k : *keys) {
        const bool known = ssh::check_known_host(pinned, r->server.host, r->server.port,
                                                 util::base64_decode(k.key).value_or("")) == ssh::KnownHost::match;
        CHECK(known);
        say(std::format("{} {} pinned: {}", k.type, k.fingerprint, yes(known)));
    }
}

TEST_CASE("jump: live, point 9: the time to connect and the CPU at full speed, through the jump host and directly "
          "(GRAB_TEST_JUMP_TIMES)") {
    // At most at once: 2 (a bare tunnel holds no login), then 1 directly.
    auto r = route_from_env("GRAB_TEST_JUMP_TIMES");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_TIMES not set");
        return;
    }
    const StopAll stop;
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_MIB", 64) * mib;
    const std::string dir = "/tmp/grab-jump-" + token();
    const ssh::Target cleanup = direct(*r);
    const RemoveAfter remove(cleanup, dir);
    std::string md5;
    {
        auto started = Clock::now();
        const auto c = log_in(*r);
        say(std::format("the first connection (the jump host's login, a channel, the server's login): {:.0f} ms",
                        seconds(Clock::now() - started) * 1000));
        for (int i = 0; i < 3; ++i) {
            started = Clock::now();
            const auto bare = jump::tunnel(*r->server.jump, r->server.host, r->server.port, 30s);
            say(std::format("a channel open on the login: {:.0f} ms", seconds(Clock::now() - started) * 1000));
            jump::forget(bare);
            ssh::close_tracked_socket(bare);
        }
        started = Clock::now();
        { const ssh::Connection again(r->server); }
        say(std::format("a further connection (a channel, the server's login): {:.0f} ms", seconds(Clock::now() - started) * 1000));
        md5 = make_file(*c, dir, "data", size);
        const double cpu = cpu_seconds();
        const auto read = read_file(*c, dir + "/data", size);
        say_read("through the jump host", size, read, md5);
        say(std::format("CPU through the jump host: {:.2f} s for {} MiB ({:.0f} % of a core)", cpu_seconds() - cpu,
                        size / mib, (cpu_seconds() - cpu) / read.took * 100));
    }
    jump::stop_all();
    std::this_thread::sleep_for(2s);
    const auto started = Clock::now();
    const auto d = std::make_unique<ssh::Connection>(direct(*r));
    say(std::format("a direct connection: {:.0f} ms", seconds(Clock::now() - started) * 1000));
    const double cpu = cpu_seconds();
    const auto read = read_file(*d, dir + "/data", size);
    say_read("directly", size, read, md5);
    say(std::format("CPU directly: {:.2f} s for {} MiB ({:.0f} % of a core)", cpu_seconds() - cpu, size / mib,
                    (cpu_seconds() - cpu) / read.took * 100));
}

TEST_CASE("jump: live, point 10: channel opens go one at a time on a login: two at once; one to a filtered address goes "
          "through a login of its own and holds up no other server's (GRAB_TEST_JUMP_OPENS)") {
    // At most at once: 2 (two jump-host logins: the server's and the filtered address's, decision 7;
    // bare tunnels hold no login on the server).
    auto r = route_from_env("GRAB_TEST_JUMP_OPENS");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_OPENS not set");
        return;
    }
    const StopAll stop;
    const auto& j = *r->server.jump;
    const auto close_bare = [](std::uintptr_t s) {
        jump::forget(s);
        ssh::close_tracked_socket(s);
    };
    close_bare(jump::tunnel(j, r->server.host, r->server.port, 30s)); // the login
    auto started = Clock::now();
    std::uintptr_t a = jump::no_socket;
    std::uintptr_t b = jump::no_socket;
    {
        std::jthread first([&] { a = jump::tunnel(j, r->server.host, r->server.port, 30s); });
        std::jthread second([&] { b = jump::tunnel(j, r->server.host, r->server.port, 30s); });
    }
    say(std::format("two channel opens at once: {:.0f} ms for both", seconds(Clock::now() - started) * 1000));
    close_bare(a);
    close_bare(b);
    // The open to a filtered address waits for the jump host's own answer (its TCP connect gives
    // up after about 2 minutes on Linux) on a login of its own (decision 7): it gives up after its
    // 20 s, and the server's opens never wait for it.
    const int tried = jump::logins_tried();
    std::string filtered;
    std::jthread stuck([&] {
        const auto asked = Clock::now();
        filtered = outcome([&] { close_bare(jump::tunnel(j, "192.0.2.1", 22, 20s)); });
        filtered += std::format(" after {:.1f} s", seconds(Clock::now() - asked));
    });
    std::this_thread::sleep_for(2s);
    started = Clock::now();
    const auto next = outcome([&] { close_bare(jump::tunnel(j, r->server.host, r->server.port, 150s)); });
    const double waited = seconds(Clock::now() - started);
    say(std::format("an open to the server while one to 192.0.2.1:22 hangs: {} after {:.1f} s", next, waited));
    stuck.join();
    say("the open to 192.0.2.1:22: " + filtered);
    say(std::format("jump-host logins meanwhile: {}", jump::logins_tried() - tried));
    CHECK(next == "worked");
    CHECK(waited < 5.0);
    CHECK(filtered.find("192.0.2.1:22") != std::string::npos);
    CHECK(filtered.find("was lost") == std::string::npos);
    CHECK(jump::logins_tried() == tried + 1); // the filtered address's own, nothing more
}

TEST_CASE("jump: live, point 13: a server's login and a command through the jump host while another server's open hangs "
          "(GRAB_TEST_JUMP_ISOLATED)") {
    // At most at once: 3 (two jump-host logins, decision 7, and the server's own login).
    auto r = route_from_env("GRAB_TEST_JUMP_ISOLATED");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_ISOLATED not set");
        return;
    }
    const StopAll stop;
    r->jump.server = "MainVia";
    r->rejoin();
    const auto& j = *r->server.jump;
    std::string filtered;
    std::jthread stuck([&] {
        filtered = outcome([&] {
            const auto s = jump::tunnel(ssh::Jump{.name = j.name, .target = j.target, .server = "Dead"}, "192.0.2.1", 22, 30s);
            jump::forget(s);
            ssh::close_tracked_socket(s);
        });
    });
    std::this_thread::sleep_for(2s);
    const auto started = Clock::now();
    std::string ran = "not run";
    const auto logged_in = outcome([&] {
        ssh::Connection c(r->server);
        say(std::format("logged in through the jump host in {:.1f} s while the other open hangs",
                        seconds(Clock::now() - started)));
        ran = c.run("echo through").out;
    });
    const double took = seconds(Clock::now() - started);
    say(std::format("the server's login and command: {} ({}) in {:.1f} s", logged_in, util::trim(ran), took));
    stuck.join();
    say("the open to 192.0.2.1:22: " + filtered);
    CHECK(logged_in == "worked");
    CHECK(util::trim(ran) == "through");
    CHECK(took < 10.0);
    CHECK(filtered.find("192.0.2.1:22") != std::string::npos);
}

TEST_CASE("jump: live, point 11: a small send buffer on the jump host's socket: an upload beside a download, no stall "
          "over a second, the CPU low (GRAB_TEST_JUMP_SNDBUF)") {
    // At most at once: 3.
    auto r = route_from_env("GRAB_TEST_JUMP_SNDBUF");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_SNDBUF not set");
        return;
    }
    const StopAll stop;
    r->jump.target.send_buffer = static_cast<int>(number_from_env("GRAB_TEST_JUMP_SNDBUF", 8192));
    r->rejoin();
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_MIB", 64) * mib;
    const std::uint64_t up_size = size / 2;
    const std::string dir = "/tmp/grab-jump-" + token();
    const RemoveAfter remove(r->server, dir);
    const auto up = log_in(*r);
    const auto down = std::make_unique<ssh::Connection>(r->server);
    const auto md5 = make_file(*down, dir, "data", size);
    std::atomic<std::uint64_t> up_bytes{0};
    std::atomic<std::uint64_t> down_bytes{0};
    double up_gap = 0;
    double down_gap = 0;
    // Each transfer's longest time without progress, counted from its first bytes moved: the
    // SFTP start and the file's open before it are round trips through the jump host, not stalls.
    // Stopped by its stop token: also when a REQUIRE inside a transfer ends the case.
    std::jthread watch([&](const std::stop_token& stop) {
        auto up_moved = Clock::now();
        auto down_moved = up_moved;
        std::uint64_t up_seen = 0;
        std::uint64_t down_seen = 0;
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(100ms);
            const auto now = Clock::now();
            if (up_bytes != up_seen || up_bytes >= up_size) {
                up_seen = up_bytes;
                up_moved = now;
            }
            if (down_bytes != down_seen || down_bytes >= size) {
                down_seen = down_bytes;
                down_moved = now;
            }
            if (up_seen > 0) up_gap = std::max(up_gap, seconds(now - up_moved));
            if (down_seen > 0) down_gap = std::max(down_gap, seconds(now - down_moved));
        }
    });
    const Data data(0x736e6462);
    const double cpu = cpu_seconds();
    const auto started = Clock::now();
    Read read;
    std::pair<double, double> wrote;
    {
        std::jthread uploading([&] { wrote = write_file(*up, dir + "/up", up_size, data, &up_bytes); });
        std::jthread downloading([&] { read = read_file(*down, dir + "/data", size, &down_bytes); });
    }
    const double took = seconds(Clock::now() - started);
    watch.request_stop();
    watch.join();
    say_read("the download beside the upload", size, read, md5);
    say(std::format("the upload beside it: {} MiB in {:.2f} s, {:.1f} MiB/s, the longest wait between two "
                    "acknowledgements {:.2f} s",
                    up_size / mib, wrote.first, mib_per_s(up_size, wrote.first), wrote.second));
    say(std::format("the longest time without progress: upload {:.2f} s, download {:.2f} s; CPU {:.2f} s in {:.1f} s",
                    up_gap, down_gap, cpu_seconds() - cpu, took));
    CHECK(up_gap < 1.0);
    CHECK(down_gap < 1.0);
    CHECK(server_md5_of(*up, dir + "/up") == data.md5(up_size));
}

TEST_CASE("jump: live, point 12: a 2 GiB read through the jump host goes on through the jump host's rekey "
          "(GRAB_TEST_JUMP_BIG)") {
    // At most at once: 2. Makes /tmp/grab-jump-big (GRAB_TEST_JUMP_BIG_GIB, 2) and removes it.
    auto r = route_from_env("GRAB_TEST_JUMP_BIG");
    if (!r) {
        MESSAGE(skipped, " / GRAB_TEST_JUMP_BIG not set");
        return;
    }
    const StopAll stop;
    const std::uint64_t size = number_from_env("GRAB_TEST_JUMP_BIG_GIB", 2) * 1024 * mib;
    const RemoveAfter remove(r->server, "/tmp/grab-jump-big");
    const auto c = log_in(*r);
    const auto made = c->run(std::format("umask 077 && head -c {} /dev/urandom > /tmp/grab-jump-big && md5sum "
                                         "/tmp/grab-jump-big",
                                         size));
    REQUIRE_MESSAGE(made.status == 0, made.err);
    const std::string md5 = made.out.substr(0, 32);
    std::atomic<std::uint64_t> progress{0};
    // Stopped by its stop token: also when a REQUIRE inside read_file ends the case.
    std::jthread watch([&](const std::stop_token& stop) {
        std::uint64_t seen = 0;
        while (!stop.stop_requested()) {
            for (int i = 0; i < 100 && !stop.stop_requested(); ++i) std::this_thread::sleep_for(100ms);
            const std::uint64_t now = progress;
            say(std::format("{} MiB read, {:.1f} MiB/s over the last 10 s", now / mib, mib_per_s(now - seen, 10)));
            seen = now;
        }
    });
    const auto read = read_file(*c, "/tmp/grab-jump-big", size, &progress);
    watch.request_stop();
    watch.join();
    say_read("2 GiB through the jump host", size, read, md5);
    CHECK(read.longest_gap < 2.0);
}
