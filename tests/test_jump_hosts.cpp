// Jump hosts' settings (JUMPHOSTS.md chunk 1a): the `jump` line Add and Edit write, grab's copy of the
// jump host for older grabs in the store (written, rewritten, removed, left alone when the import's),
// jump_only, Trust and the host-key fetches through the jump host (trusted first, its note), and the
// seam: every way grab reaches a server behind a jump host asks the jump host for it and never dials
// it. Every file is made up, in a temp folder or the test runner's scratch APPDATA (test_main.cpp);
// every secret is an obviously fake one; nothing leaves 127.0.0.1.

#include "browse.hpp"
#include "config.hpp"
#include "conn_budget.hpp"
#include "engine.hpp"
#include "fetch.hpp"
#include "file_list.hpp"
#include "guard.hpp"
#include "gui_state.hpp"
#include "jump.hpp"
#include "key_check.hpp"
#include "passwords.hpp"
#include "play_stream.hpp"
#include "proxy.hpp"
#include "refusal.hpp"
#include "server_files.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_hash.hpp"
#include "ssh_pool.hpp"
#include "ssh_read.hpp"
#include "ssh_words.hpp"
#include "throwaway_key.hpp"
#include "upload.hpp"
#include "upload_check.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#ifdef _WIN32
#include "fake_jump.hpp"
#include "rclone_serve.hpp"
#include "test_tools.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace grab;
using servers::Auth;
using servers::NewServer;

namespace {

// A scratch folder with its own grab.conf, removed afterwards with what grab keeps for it and
// grab's known_hosts (the runner's scratch APPDATA).
struct Scratch {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "grab-test-jump-hosts";
    std::filesystem::path conf = dir / "grab.conf";
    Scratch() {
        REQUIRE(util::path_to_utf8(grab_known_hosts_path()).find("grab-tests-home") != std::string::npos);
        clean();
        std::filesystem::create_directories(dir);
    }
    ~Scratch() {
        try {
            clean();
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    void clean() const {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::remove_all(state_dir(conf), ec);
        std::filesystem::remove(grab_known_hosts_path(), ec);
        std::filesystem::remove_all(file_list::dir_for(conf), ec);
    }
    void write(std::string_view text) const { std::ofstream(conf, std::ios::binary | std::ios::trunc) << text; }
    [[nodiscard]] std::string text() const { return util::read_file(conf).value_or(""); }
    [[nodiscard]] server_ops::Env env() const {
        auto e = server_ops::load_env(conf);
        REQUIRE_MESSAGE(e.has_value(), e.error_or(""));
        return std::move(*e);
    }
    [[nodiscard]] std::filesystem::path store() const { return passwords::path_in(state_dir(conf)); }
    [[nodiscard]] passwords::Store secrets() const { return passwords::load(store()).value_or(passwords::Store{}); }
    // The store's copy of a jump host kept for `name`, if any.
    [[nodiscard]] std::optional<passwords::Secret> copy_of(const std::string& name) const {
        const auto store = secrets();
        const auto* found = passwords::find(store, name, guard::jump_copy_key);
        return found != nullptr ? std::optional(*found) : std::nullopt;
    }
    static void pins(const std::string& text) {
        std::filesystem::create_directories(grab_known_hosts_path().parent_path());
        std::ofstream(grab_known_hosts_path(), std::ios::binary | std::ios::trunc) << text;
    }
    // A login by a key file grab can use, as a section has it: a login way that can work on this
    // PC, without which nothing is asked of a jump host at all (ADD-SERVER.md 5.9).
    [[nodiscard]] std::string key_login() const {
        const auto file = dir / "id";
        REQUIRE(util::write_file_atomic(file, test::throwaway_key()));
        return std::format("auth = key\nkey_file = {}\n", util::path_to_utf8(file));
    }
    [[nodiscard]] std::vector<server_ops::ServerInfo> list() const { return server_ops::list_servers(env()); }
    [[nodiscard]] server_ops::ServerInfo info(const std::string& name) const {
        const auto all = list();
        const auto it = std::ranges::find(all, name, &server_ops::ServerInfo::name);
        REQUIRE(it != all.end());
        return *it;
    }
};

constexpr std::string_view key = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";

constexpr std::string_view main_conf = "[grab]\ndefault_remote = Main\n\n[Main]\nhost = jump.invalid\nuser = dragon\nauth = agent\n";

NewServer box(std::optional<std::string> jump) {
    NewServer s;
    s.name = "Box";
    s.host = "box.invalid";
    s.port = 23;
    s.user = "giorgi";
    s.auth = Auth::agent;
    s.jump = std::move(jump);
    return s;
}

server_ops::HostKeys keys_of(const std::string& host, int port) {
    return server_ops::HostKeys{.lines = {std::format("{} {}", port == 22 ? host : std::format("[{}]:{}", host, port), key)},
                                .fingerprints = {}};
}

passwords::Binding login(std::string user, std::string host, int port) {
    return passwords::Binding{.user = std::move(user), .host = std::move(host), .port = port};
}

// The section of `name` in grab.conf text `text`, up to the next one.
std::string section_of(std::string_view text, std::string_view name) {
    const auto start = text.find(std::format("[{}]\n", name));
    if (start == std::string_view::npos) return {};
    const auto end = text.find("\n[", start + 1);
    return std::string(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
}

} // namespace

TEST_CASE("jump hosts: Add writes the jump line as the jump host's section spells it, and grab's copy older grabs refuse for") {
    Scratch s;
    s.write(main_conf);
    const auto added = server_ops::add_server(s.env(), box("main"), std::nullopt, keys_of("box.invalid", 23));
    REQUIRE_MESSAGE(added.has_value(), added.error_or(""));
    CHECK(section_of(s.text(), "Box").contains("\njump = Main\n"));
    const auto box_login = login("giorgi", "box.invalid", 23);
    const auto copy = s.copy_of("Box");
    REQUIRE(copy.has_value());
    CHECK(*copy == passwords::Secret{.binding = box_login,
                                     .value = "ssh -J dragon@jump.invalid:22 -p 23 giorgi@box.invalid"});
    // What 0.21-0.28 make of it: an ssh command, refused (their guard reads every rclone.ssh).
    guard::Sources older;
    older.extras = guard::store_extras(s.secrets(), "Box", box_login);
    CHECK(guard::reasons(guard::evaluate(older)).front().key == "ssh");
    // This grab: Box goes through Main, Main has Box going through it.
    const auto b = s.info("Box");
    CHECK(b.jump == "Main");
    CHECK(b.unusable.empty());
    CHECK(b.guard.empty());
    CHECK(s.info("Main").jump_for == std::vector<std::string>{"Box"});
    CHECK(s.info("Main").jump.empty());

    // What a save refuses: no such server, itself, one that goes through another, a proxy beside it.
    auto other = box("Mian");
    other.name = "Lab";
    CHECK(server_ops::add_server(s.env(), other, std::nullopt, keys_of("box.invalid", 23)).error_or("") ==
          "jump: there's no server called Mian");
    other.jump = "Box";
    CHECK(server_ops::add_server(s.env(), other, std::nullopt, keys_of("box.invalid", 23)).error_or("") ==
          "jump: Box goes through Main itself, and grab takes one jump host: choose Main, or connect Box directly");
    other.jump = "lab";
    CHECK(server_ops::add_server(s.env(), other, std::nullopt, keys_of("box.invalid", 23)).error_or("") ==
          "jump: a server can't be its own jump host");
    other.jump = "Main";
    other.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 9050, .user = {}, .password = {}};
    CHECK(server_ops::add_server(s.env(), other, std::nullopt, keys_of("box.invalid", 23)).error_or("") ==
          "jump: choose a proxy or a jump host, not both (a jump host's own proxy carries the first step)");
    // The form's own checks, each for its field.
    other.proxy.reset();
    other.host = "fe80::1%eth0";
    CHECK(server_ops::check_server(other).value_or(server_ops::Problem{}).field == "host");
    other.host = "box.invalid";
    other.connect = NewServer::ConnectKeys{.bind = "10.0.0.2", .connect_timeout = std::nullopt, .io_timeout = std::nullopt};
    const auto bind = server_ops::check_server(other).value_or(server_ops::Problem{});
    CHECK(bind.field == "bind");
    CHECK(bind.why == "Lab's connections leave this PC through Main: set bind on Main instead");
    CHECK(s.info("Main").jump_for == std::vector<std::string>{"Box"}); // nothing of those was added
}

TEST_CASE("jump hosts: an Edit keeps, changes or removes the jump line and grab's copy follows; the jump host's save rewrites the copies") {
    Scratch s;
    s.write(main_conf);
    REQUIRE(server_ops::add_server(s.env(), box("Main"), std::nullopt, keys_of("box.invalid", 23)));
    const auto edit = [&](const std::string& name, const std::function<void(NewServer&)>& change,
                          const std::optional<server_ops::HostKeys>& keys = std::nullopt) {
        auto wanted = server_ops::edit_defaults(s.info(name));
        change(wanted);
        return server_ops::update_server(s.env(), wanted, std::nullopt, keys);
    };
    // Unset keeps the line; a new login moves the copy with it.
    REQUIRE(edit("Box", [](NewServer& w) { w.user = "other"; }));
    CHECK(section_of(s.text(), "Box").contains("\njump = Main\n"));
    CHECK(s.copy_of("Box") == passwords::Secret{.binding = login("other", "box.invalid", 23),
                                                .value = "ssh -J dragon@jump.invalid:22 -p 23 other@box.invalid"});
    // The jump host's new address: the copies of the servers through it follow.
    REQUIRE(edit("Main", [](NewServer& w) { w.port = 2222; }, keys_of("jump.invalid", 2222)));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -J dragon@jump.invalid:2222 -p 23 other@box.invalid");
    // Its proxy (which carries the first hop): the copy is one ssh.exe refuses before connecting.
    REQUIRE(edit("Main", [](NewServer& w) {
        w.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 9050, .user = {}, .password = {}};
    }));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value ==
          "ssh -o ProxyCommand=none -J dragon@jump.invalid:2222 -p 23 other@box.invalid");
    REQUIRE(edit("Main", [](NewServer& w) { w.proxy = proxy::Proxy{}; }));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -J dragon@jump.invalid:2222 -p 23 other@box.invalid");
    // A server others go through gets no jump host itself (one hop).
    s.write(s.text() + "\n[Lab]\nhost = lab.invalid\nuser = u\nauth = agent\n");
    CHECK(edit("Main", [](NewServer& w) { w.jump = "Lab"; }).error_or("") ==
          "jump: Box goes through Main, so Main connects directly or through a proxy");
    // Through Box, which goes through Main: said as above, never "choose Main" (itself).
    CHECK(edit("Main", [](NewServer& w) { w.jump = "Box"; }).error_or("") ==
          "jump: Box goes through Main, so Main connects directly or through a proxy");
    // jump_only: written, said, kept out of the default (the default server moves on), removed.
    REQUIRE(s.env().cfg.default_remote == std::optional<std::string>("Main"));
    REQUIRE(edit("Main", [](NewServer& w) { w.jump_only = true; }));
    CHECK(s.env().cfg.default_remote == std::optional<std::string>("Box"));
    CHECK(section_of(s.text(), "Main").contains("\njump_only = true\n"));
    CHECK(s.info("Main").jump_only);
    CHECK(server_ops::set_default(s.env(), "Main").error_or("").starts_with("[Main] is used only as a jump host"));
    REQUIRE(edit("Main", [](NewServer& w) { w.jump_only = false; }));
    CHECK_FALSE(section_of(s.text(), "Main").contains("jump_only"));
    // Directly: the line (blanked, as grab writes a key it clears) and the copy go.
    REQUIRE(edit("Box", [](NewServer& w) { w.jump = ""; }));
    CHECK_FALSE(section_of(s.text(), "Box").contains("jump = Main"));
    CHECK(s.info("Box").jump.empty());
    CHECK_FALSE(s.copy_of("Box").has_value());
    // An ssh command the import kept is left as it is (it goes on refusing the server).
    auto store = s.secrets();
    store["Box"]["rclone.ssh"] = passwords::Secret{.binding = login("other", "box.invalid", 23), .value = "ssh -o X=1 b"};
    REQUIRE(passwords::save(s.store(), store));
    REQUIRE(edit("Box", [](NewServer& w) { w.jump = "Main"; }));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -o X=1 b");
    CHECK_FALSE(s.info("Box").guard.empty());
    store["Box"].erase("rclone.ssh");
    if (store["Box"].empty()) store.erase("Box");
    REQUIRE(passwords::save(s.store(), store));
    // A jump line written by hand gets its copy with the next Edit save, changed or not.
    REQUIRE(edit("Box", [](NewServer&) {}));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -J dragon@jump.invalid:2222 -p 23 other@box.invalid");

    // Remove of the jump host: Box keeps its line and copy, and is refused until Edit.
    REQUIRE(server_ops::remove_server(s.env(), "Main"));
    CHECK(section_of(s.text(), "Box").contains("\njump = Main\n"));
    CHECK(s.copy_of("Box").has_value());
    CHECK(s.info("Box").unusable ==
          "[Box] jump = Main: there's no server called Main any more: Edit Box and choose another way");
    // Added again (elsewhere): Box's copy follows it.
    NewServer again;
    again.name = "Main";
    again.host = "jump2.invalid";
    again.user = "dragon";
    again.auth = Auth::agent;
    REQUIRE(server_ops::add_server(s.env(), again, std::nullopt, keys_of("jump2.invalid", 22)));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -J dragon@jump2.invalid:22 -p 23 other@box.invalid");
    CHECK(s.info("Box").unusable.empty());
    // Remove of the server: its copy goes with the rest.
    REQUIRE(server_ops::remove_server(s.env(), "Box"));
    CHECK_FALSE(s.copy_of("Box").has_value());
}

TEST_CASE("jump hosts: a jump line written by hand in another case is saved, and copied, in the jump host's spelling") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = main\n");
    const auto wanted = server_ops::edit_defaults(s.info("Box"));
    REQUIRE(server_ops::update_server(s.env(), wanted, std::nullopt, std::nullopt));
    CHECK(section_of(s.text(), "Box").contains("\njump = Main\n"));
    CHECK(s.copy_of("Box").value_or(passwords::Secret{}).value == "ssh -J dragon@jump.invalid:22 -p 23 giorgi@box.invalid");
}

TEST_CASE("jump hosts: Remove moves the default past a jump-only server, or blanks it") {
    Scratch s;
    s.write("[grab]\ndefault_remote = A\n\n[A]\nhost = a.invalid\nuser = u\nauth = agent\n\n"
            "[J]\nhost = j.invalid\nuser = u\nauth = agent\njump_only = true\n\n"
            "[C]\nhost = c.invalid\nuser = u\nauth = agent\n");
    REQUIRE(server_ops::remove_server(s.env(), "A"));
    CHECK(s.env().cfg.default_remote == std::optional<std::string>("C"));
    REQUIRE(server_ops::remove_server(s.env(), "C"));
    CHECK(s.env().cfg.default_remote.value_or("") == "");
}

TEST_CASE("jump hosts: Trust and an Edit's fetch go through the jump host, trusted first; a key read so has its note") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = Main\n");
    const std::string untrusted = "[Box] goes through Main, whose host key isn't trusted yet: trust Main first (Trust on "
                                  "Main's card, or grab server trust Main)";
    // Nothing dials for a server behind a jump host that isn't trusted (3.4).
    CHECK(server_ops::reach_for(s.env(), "Box").error_or("") == untrusted);
    const auto tested = server_ops::test_connection(s.env(), "Box");
    REQUIRE(tested.has_value());
    CHECK(tested->grab_error == untrusted);
    // Its route said with the refusal (the window's "✗ Connection through Main failed: ...").
    CHECK(tested->jump == "Main");
    Scratch::pins(std::format("jump.invalid {}\n", key));
    for (const auto purpose : {server_ops::Purpose::trust, server_ops::Purpose::edit}) {
        const auto reach = server_ops::reach_for(s.env(), "Box", purpose);
        REQUIRE_MESSAGE(reach.has_value(), reach.error_or(""));
        REQUIRE(reach->jump);
        CHECK(reach->jump->name == "Main");
        CHECK(reach->jump->server == "Box");
        CHECK(reach->jump->target.host == "jump.invalid");
        CHECK(reach->jump->target.agent);
        CHECK(reach->bind.empty());
        CHECK(reach->proxy.kind == proxy::Kind::none);
    }
    // Add's fetch of a new server given the jump host; one given none goes directly.
    auto fresh = box("Main");
    fresh.name = "Nw";
    const auto through = server_ops::reach_for_save(s.env(), fresh);
    REQUIRE_MESSAGE(through.has_value(), through.error_or(""));
    CHECK(through->jump);
    fresh.jump = "";
    CHECK_FALSE(server_ops::reach_for_save(s.env(), fresh).value().jump);
    // An Edit to Directly fetches directly; one giving a proxy beside the kept line is refused.
    auto directly = box("");
    CHECK_FALSE(server_ops::reach_for_save(s.env(), directly).value().jump);
    auto both = box(std::nullopt);
    both.proxy = proxy::Proxy{.kind = proxy::Kind::socks5, .host = "127.0.0.1", .port = 9050, .user = {}, .password = {}};
    CHECK(server_ops::reach_for_save(s.env(), both).error_or("") ==
          "[Box] has both a proxy and a jump host: choose one in Edit (a jump host's own proxy carries the first step)");
    // grab's copy kept for another login (Box's host changed by hand): an Edit rewrites it, so its
    // fetch goes on (the own copy is recognised in the guard for every reader of the store).
    const auto old = login("giorgi", "old.invalid", 23);
    REQUIRE(passwords::save(s.store(), {{"Box", {{"rclone.ssh", passwords::Secret{.binding = old,
                                                                                  .value = guard::jump_copy(
                                                                                      login("dragon", "jump.invalid", 22),
                                                                                      true, old)}}}}}));
    CHECK(server_ops::reach_for(s.env(), "Box", server_ops::Purpose::edit).has_value());

    // The note beside the fingerprints, for a key read through the jump host that isn't pinned yet.
    const auto reach = server_ops::reach_for(s.env(), "Box").value();
    const auto keys = keys_of("box.invalid", 23);
    CHECK(server_ops::fetch_note(grab_known_hosts_path(), "box.invalid", 23, keys, reach) ==
          "Read through the jump host Main. Main could connect grab to another machine and show its key here; if you can, "
          "compare these fingerprints with the server's owner.");
    Scratch::pins(std::format("jump.invalid {}\n[box.invalid]:23 {}\n", key, key));
    CHECK(server_ops::fetch_note(grab_known_hosts_path(), "box.invalid", 23, keys, reach).empty());
    CHECK(server_ops::fetch_note(grab_known_hosts_path(), "box.invalid", 23, keys_of("box.invalid", 24), ssh::Reach{}).empty());
}

// ---- grab server (chunk 1b) ----------------------------------------------------------------------

TEST_CASE("jump hosts: what Add and Edit offer for the jump host, and the jump-only question only of a server others go through") {
    Scratch s;
    s.write(std::string(main_conf) +
            "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = main\n"
            "\n[Lab]\nhost = lab.invalid\nuser = u\nauth = agent\nbind = 10.0.0.2\n"
            "\n[Pi]\nhost = pi.invalid\nuser = u\nauth = agent\njump_only = true\n");
    const auto env = s.env();
    // Box goes through Main (its line in Main's own spelling); the servers it could go through are
    // neither itself nor one that goes through another.
    const auto box = server_ops::edit_jump(env, "Box");
    CHECK(box.jump == "Main");
    CHECK(box.servers == std::vector<std::string>{"Main", "Lab", "Pi"});
    CHECK(box.why_not.empty());
    CHECK_FALSE(box.asks_jump_only);
    // Main: Box goes through it, so it takes no jump host itself, and it is asked whether it is only one.
    const auto main = server_ops::edit_jump(env, "Main");
    CHECK(main.jump.empty());
    CHECK(main.why_not == "Box goes through Main, so Main connects directly or through a proxy");
    CHECK(main.asks_jump_only);
    CHECK_FALSE(main.jump_only);
    // Pi, jump-only already with nothing through it: asked, Enter keeps it.
    const auto pi = server_ops::edit_jump(env, "Pi");
    CHECK(pi.asks_jump_only);
    CHECK(pi.jump_only);
    CHECK(pi.why_not.empty());
    // Lab's bind belongs to the jump host's first hop.
    CHECK(server_ops::edit_jump(env, "Lab").why_not ==
          "Lab has a bind line, and through a jump host its connections leave this PC through the jump host: set bind "
          "on the jump host instead (take it out of [Lab] with grab config)");
    CHECK_FALSE(server_ops::edit_jump(env, "Lab").asks_jump_only);
    // A new server is never asked, even under a name a server goes through (a jump host removed and
    // added again): a piped Add's answers stay as they were. It can't take a jump host itself then.
    const auto fresh = server_ops::edit_jump(env, "New");
    CHECK_FALSE(fresh.asks_jump_only);
    CHECK(fresh.jump.empty());
    CHECK(fresh.why_not.empty());
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nuser = giorgi\nauth = agent\njump = Gone\n");
    const auto gone = server_ops::edit_jump(s.env(), "Gone");
    CHECK_FALSE(gone.asks_jump_only);
    CHECK(gone.why_not == "Box goes through Gone, so Gone connects directly or through a proxy");
    // Nothing to go through at all: no other server, or only ones that go through another.
    s.write("[Only]\nhost = only.invalid\nuser = u\nauth = agent\njump = Gone\n");
    CHECK(server_ops::edit_jump(s.env(), "Only").why_not ==
          "there's no saved server to go through yet (one that connects directly or through a proxy): add the jump host "
          "first with grab server add");
    CHECK(server_ops::edit_jump(s.env(), "New").why_not ==
          "there's no saved server to go through yet (one that connects directly or through a proxy): add the jump host "
          "first with grab server add");
    // No jump line, but grab's copy of a jump host kept for it (grab refuses it rather than go
    // around one): said, and nothing offered; with the line back, nothing to say.
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\n");
    REQUIRE(passwords::save(s.store(), {{"Box", {{std::string(guard::jump_copy_key),
                                                   passwords::Secret{.binding = login("giorgi", "box.invalid", 23),
                                                                     .value = "ssh -J dragon@jump.invalid:22 -p 23 "
                                                                              "giorgi@box.invalid"}}}}}));
    const auto lost = server_ops::edit_jump(s.env(), "Box");
    CHECK(lost.jump.empty());
    CHECK(lost.lost == "[Box] has a jump host kept in grab's store but no jump line in grab.conf: choose its jump host "
                       "(4), or Directly (1)");
    CHECK(server_ops::edit_jump(s.env(), "Main").lost.empty());
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = Main\n");
    CHECK(server_ops::edit_jump(s.env(), "Box").lost.empty());
    CHECK(box.lost.empty());
}

TEST_CASE("jump hosts: the jump host answered at the prompt is checked as the save and the fetch would check it") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = Main\n"
                                     "\n[Bare]\nport = 22\n"
                                     "\n[Old]\nhost = old.invalid\nuser = u\nauth = agent\ncommon_flags = --bind 10.0.0.2\n");
    const auto env = s.env();
    CHECK(server_ops::check_jump(env, "New", "Mian").error_or("") == "there's no server called Mian");
    CHECK(server_ops::check_jump(env, "New", "new").error_or("") == "a server can't be its own jump host");
    CHECK(server_ops::check_jump(env, "New", "Box").error_or("") ==
          "Box goes through Main itself, and grab takes one jump host: choose Main, or connect Box directly");
    CHECK(server_ops::check_jump(env, "Main", "Old").error_or("") ==
          "Box goes through Main, so Main connects directly or through a proxy");
    // One grab doesn't connect to: said with its own reason.
    CHECK(server_ops::check_jump(env, "New", "Bare").error_or("").starts_with(
        "[New] goes through Bare, which grab doesn't connect to: [Bare] has no connection details"));
    CHECK(server_ops::check_jump(env, "New", "Old").error_or("").starts_with(
        "[New] goes through Old, which grab doesn't connect to: [Old] common_flags' --bind 10.0.0.2 isn't read any more"));
    // Not trusted yet: trust it first, nothing dialled.
    CHECK(server_ops::check_jump(env, "New", "main").error_or("") ==
          "[New] goes through Main, whose host key isn't trusted yet: trust Main first (Trust on Main's card, or grab "
          "server trust Main)");
    Scratch::pins(std::format("jump.invalid {}\n", key));
    CHECK(server_ops::check_jump(env, "New", "main") == std::expected<std::string, std::string>("Main"));
    CHECK(server_ops::check_jump(env, "New", "a\tb").error_or("").contains("control"));
}

// ---- the window (chunk 2) -------------------------------------------------------------------------

TEST_CASE("jump hosts: the window's Save says each problem of the jump host beside its Through list") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = Main\n"
                                     "\n[Bare]\nport = 22\n");
    const auto env = s.env();
    const auto why = [&](std::string_view name, std::string_view jump) {
        const auto p = server_ops::check_jump_field(env, name, jump);
        if (!p) return std::string("ok");
        CHECK(p->field == "jump");
        return p->why;
    };
    CHECK(why("New", "") == "choose the server to go through");
    CHECK(why("New", " ") == "choose the server to go through");
    CHECK(why("New", "Mian") == "there's no server called Mian");
    CHECK(why("New", "new") == "a server can't be its own jump host");
    CHECK(why("New", "Box") == "Box goes through Main itself, and grab takes one jump host: choose Main, or connect Box directly");
    CHECK(why("Main", "Bare") == "Box goes through Main, so Main connects directly or through a proxy");
    CHECK(why("New", "Bare").starts_with("[New] goes through Bare, which grab doesn't connect to: [Bare] has no connection details"));
    // Not trusted yet: what to do, in the window's words (nothing dialled); in any case as written.
    CHECK(why("New", "Main") == "Main's host key isn't trusted yet: Trust Main first (Trust… on Main's card)");
    CHECK(why("New", "main") == "Main's host key isn't trusted yet: Trust Main first (Trust… on Main's card)");
    CHECK(why("Box", "Main") == "Main's host key isn't trusted yet: Trust Main first (Trust… on Main's card)");
    Scratch::pins(std::format("jump.invalid {}\n", key));
    CHECK(why("New", "main") == "ok");
    CHECK(why("Box", "Main") == "ok");
}

TEST_CASE("jump hosts: the window's list offers each Edit its jump host from one read of grab's store") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\nauth = agent\njump = main\n"
                                     "\n[Lab]\nhost = lab.invalid\nport = 23\nuser = giorgi\nauth = agent\n");
    REQUIRE(passwords::save(s.store(), {{"Lab", {{std::string(guard::jump_copy_key),
                                                   passwords::Secret{.binding = login("giorgi", "lab.invalid", 23),
                                                                     .value = "ssh -J dragon@jump.invalid:22 -p 23 "
                                                                              "giorgi@lab.invalid"}}}}}));
    const auto env = s.env();
    const auto store = passwords::load(env.passwords);
    REQUIRE(store.has_value());
    // As edit_jump reads it itself: the line in the jump host's spelling, a copy kept with no line.
    for (const auto& name : {"Box", "Lab", "Main"}) {
        CAPTURE(name);
        const auto given = server_ops::edit_jump(env, name, store);
        const auto own = server_ops::edit_jump(env, name);
        CHECK(given.jump == own.jump);
        CHECK(given.lost == own.lost);
        CHECK(given.servers == own.servers);
        CHECK(given.why_not == own.why_not);
    }
    CHECK(server_ops::edit_jump(env, "Box", store).jump == "Main");
    CHECK(server_ops::edit_jump(env, "Lab", store).lost.starts_with("[Lab] has a jump host kept in grab's store"));
    // The store as given: one that couldn't be read keeps nothing to say.
    const std::expected<passwords::Store, std::string> unread(std::unexpect, "fake: can't be read");
    CHECK(server_ops::edit_jump(env, "Lab", unread).lost.empty());
    CHECK(server_ops::edit_jump(env, "Lab", passwords::Store{}).lost.empty());
}

TEST_CASE("jump hosts: grab server list's and test's words for the route, the jump host and Remove's warning") {
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = 10.0.0.5\nuser = giorgi\nauth = agent\njump = Main\n"
                                     "\n[Lab]\nhost = 10.0.0.6\nuser = giorgi\nauth = agent\njump = Main\n"
                                     "\n[Pi]\nhost = pi.invalid\nport = 2222\nuser = u\nauth = agent\njump_only = true\n"
                                     "\n[Gone]\nhost = 10.0.0.7\nuser = u\nauth = agent\njump = Mian\n");
    const auto all = s.list();
    const auto info = [&](std::string_view name) { return *std::ranges::find(all, name, &server_ops::ServerInfo::name); };
    CHECK(server_ops::route_text(info("Box")) == "through the jump host Main");
    CHECK(server_ops::route_text(info("Main")).empty());
    CHECK(server_ops::jump_host_text(info("Main")) == "jump host for Box, Lab");
    CHECK(server_ops::jump_host_text(info("Pi")) == "jump host only");
    CHECK(server_ops::jump_host_text(info("Box")).empty());
    // The test's header names the jump host as -v does; a line grab can't follow is the test's to say.
    CHECK(server_ops::test_route_text(all, info("Box")) == "through the jump host Main (dragon@jump.invalid:22)");
    CHECK(server_ops::test_route_text(all, info("Main")).empty());
    CHECK(server_ops::test_route_text(all, info("Gone")).empty());
    CHECK_FALSE(info("Gone").unusable.empty());
    // Remove of the jump host says first who goes through it, and what becomes of them.
    CHECK(server_ops::remove_warning(s.env(), "Main") ==
          "Box and Lab go through Main. After removing Main they won't connect until you choose another way for them in "
          "Edit.");
    CHECK(server_ops::remove_warning(s.env(), "Box").empty());
    CHECK(server_ops::remove_warning(s.env(), "Mian") ==
          "Gone goes through Mian. After removing Mian it won't connect until you choose another way for it in Edit.");

    // Main jump-only too, through a proxy itself.
    s.write(std::string(main_conf) + "jump_only = true\nproxy = socks5://127.0.0.1:9050\n"
                                     "\n[Box]\nhost = 10.0.0.5\nuser = giorgi\nauth = agent\njump = Main\n");
    const auto again = s.list();
    CHECK(server_ops::jump_host_text(again[0]) == "jump host for Box (jump host only)");
    CHECK(server_ops::route_text(again[0]) == "through the SOCKS5 proxy 127.0.0.1:9050 (in grab.conf)");
}

TEST_CASE("jump hosts: a jump line the section alone refuses lists the server as not usable, with its details") {
    Scratch s;
    s.write(std::string(main_conf) +
            "\n[Bad]\nhost = 10.0.0.6\nport = 2222\nuser = giorgi\nauth = agent\nproxy = socks5://127.0.0.1:9050\njump = Main\n"
            "\n[Self]\nhost = 10.0.0.7\nuser = u\nauth = agent\njump = self\n"
            "\n[Zone]\nhost = fe80::1%eth0\nuser = u\nauth = agent\njump = Main\n"
            "\n[Broken]\nhost = 10.0.0.8\nuser = u\nauth = what\njump = Main\n");
    const auto bad = s.info("Bad");
    CHECK(bad.error.empty());
    CHECK(bad.host == "10.0.0.6");
    CHECK(bad.port == 2222);
    CHECK(bad.user == "giorgi");
    CHECK(bad.jump == "Main");
    CHECK(bad.unusable ==
          "[Bad] has both a proxy and a jump host: choose one in Edit (a jump host's own proxy carries the first step)");
    CHECK(s.info("Self").unusable == "[Self] jump = self: a server can't be its own jump host");
    CHECK(s.info("Zone").unusable == "[Zone] host fe80::1%eth0: an address with a zone can't be reached through a jump host");
    // Anything else wrong with the section: unreadable as before.
    CHECK(s.info("Broken").error == "[Broken] auth must be agent, key, password or stored_key, got 'what'");
    // Its Test says it as not usable, nothing dialled; an Edit starts from its details.
    const auto tested = server_ops::test_connection(s.env(), "Bad");
    REQUIRE_MESSAGE(tested.has_value(), tested.error_or(""));
    CHECK(server_ops::test_lines(*tested) == std::vector<std::string>{"not usable: " + bad.unusable});
    CHECK_FALSE(tested->grab_ok.has_value());
    CHECK(server_ops::edit_defaults(bad).host == "10.0.0.6");
    CHECK(server_ops::test_connection(s.env(), "Broken").error_or("") == s.info("Broken").error);
}

TEST_CASE("jump hosts: an Edit of a section only its jump line refuses saves from its details, its secrets kept") {
    Scratch s;
    constexpr std::string_view bad =
        "\n[Bad]\nhost = 10.0.0.6\nport = 2222\nuser = giorgi\nauth = {}\nproxy = socks5://127.0.0.1:9050\njump = Main\n{}";
    const auto bad_login = login("giorgi", "10.0.0.6", 2222);
    // The route the prompt gives: 1 (directly) or 4 (through Main); never both a proxy and a jump host.
    const auto edit_to = [&](std::string_view route) {
        auto wanted = server_ops::edit_defaults(s.info("Bad"));
        wanted.proxy = proxy::Proxy{};
        wanted.jump = std::string(route);
        // ssh-agent with no key file given keeps the one it had (as Enter at the prompt).
        if (wanted.auth == Auth::agent) wanted.key_file.clear();
        CHECK_FALSE(server_ops::edit_needs_password(s.info("Bad"), wanted));
        return server_ops::update_server(s.env(), wanted, std::nullopt, keys_of("10.0.0.6", 2222));
    };
    for (const std::string_view route : {"", "Main"}) {
        CAPTURE(route);
        // A saved password: Enter at the password keeps it.
        s.write(std::string(main_conf) + std::format(bad, "password", ""));
        REQUIRE(passwords::save(s.store(), {{"Bad", {{std::string(passwords::password),
                                                       passwords::Secret{.binding = bad_login, .value = "fake-pw"}}}}}));
        CHECK(s.info("Bad").secret_saved == true);
        const auto saved = edit_to(route);
        REQUIRE_MESSAGE(saved.has_value(), saved.error_or(""));
        CHECK(passwords::value_for(s.secrets(), "Bad", passwords::password, bad_login) == "fake-pw");
        CHECK(s.info("Bad").jump == route);
        CHECK(s.info("Bad").unusable.empty());
        CHECK_FALSE(section_of(s.text(), "Bad").contains("proxy = socks5"));

        // A key kept in grab's store: offered and saved as it is.
        s.write(std::string(main_conf) + std::format(bad, "stored_key", ""));
        REQUIRE(passwords::save(s.store(), {{"Bad", {{std::string(passwords::key_pem),
                                                       passwords::Secret{.binding = bad_login, .value = "fake-pem"}}}}}));
        CHECK(s.info("Bad").auth == Auth::stored_key);
        const auto stored = edit_to(route);
        REQUIRE_MESSAGE(stored.has_value(), stored.error_or(""));
        CHECK(passwords::value_for(s.secrets(), "Bad", passwords::key_pem, bad_login) == "fake-pem");
        CHECK(section_of(s.text(), "Bad").contains("\nauth = stored_key\n"));

        // ssh-agent with its key file, and what the server answered before: all kept.
        s.write(std::string(main_conf) +
                std::format(bad, "agent", "key_file = C:/keys/bad.pub\nmd5sum_command = md5sum\npath_override = /srv\n"));
        REQUIRE(passwords::save(s.store(), {}));
        const auto agent = edit_to(route);
        REQUIRE_MESSAGE(agent.has_value(), agent.error_or(""));
        const auto section = section_of(s.text(), "Bad");
        CHECK(section.contains("\nkey_file = C:/keys/bad.pub\n"));
        CHECK(section.contains("\nmd5sum_command = md5sum\n"));
        CHECK(section.contains("\npath_override = /srv\n"));
    }
}

TEST_CASE("jump hosts: a server used only as a jump host is never listed as the default, not even the only one") {
    Scratch s;
    s.write("[J]\nhost = j.invalid\nuser = u\nauth = agent\njump_only = true\n");
    auto list = server_ops::list_servers(s.env());
    REQUIRE(list.size() == 1);
    CHECK_FALSE(list[0].is_default);
    CHECK(list[0].jump_only);
    s.write("[grab]\ndefault_remote = J\n\n[J]\nhost = j.invalid\nuser = u\nauth = agent\njump_only = true\n\n"
            "[B]\nhost = b.invalid\nuser = u\nauth = agent\njump = J\n");
    list = server_ops::list_servers(s.env());
    REQUIRE(list.size() == 2);
    CHECK_FALSE(list[0].is_default);
    CHECK_FALSE(list[1].is_default);
    s.write("[A]\nhost = a.invalid\nuser = u\nauth = agent\n");
    list = server_ops::list_servers(s.env());
    REQUIRE(list.size() == 1);
    CHECK(list[0].is_default);
}

TEST_CASE("jump hosts: a jump-only server's Test only logs in, and its line says so") {
    server_ops::TestResult t;
    t.grab_ok = true;
    t.login_only = true;
    t.agreed = ssh::Agreed{.kex = "curve25519-sha256", .host_key = "ssh-ed25519", .cipher = "chacha20-poly1305@openssh.com",
                           .mac = {}};
    CHECK(server_ops::test_lines(t) == std::vector<std::string>{"grab: OK, logged in (used only as a jump host), agreed: "
                                                                "curve25519-sha256 ssh-ed25519 chacha20-poly1305@openssh.com"});
}

#ifdef _WIN32
namespace {

// The jump-host registry logging in to an in-memory jump host for one test, set back at its end.
struct FakeLogins {
    explicit FakeLogins(const std::shared_ptr<test::FakeJumpHost>& host) : saved(jump::options()) {
        auto o = saved;
        o.log_in = host->log_in();
        jump::set_options(std::move(o));
    }
    ~FakeLogins() {
        try {
            jump::stop_all();
            jump::set_options(saved);
        } catch (...) {
            std::fputs("the jump hosts' logins didn't stop\n", stderr);
        }
    }
    FakeLogins(const FakeLogins&) = delete;
    FakeLogins& operator=(const FakeLogins&) = delete;
    jump::Options saved;
};

} // namespace

TEST_CASE("jump hosts: a jump-only server's Test logs in and stops there (decision 5)") {
    const auto rclone = test::test_rclone();
    const auto keygen = test::ssh_keygen();
    if (!rclone || !keygen) {
        MESSAGE(test::no_test_rclone << ", or no ssh-keygen.exe; skipped");
        return;
    }
    Scratch s;
    std::filesystem::create_directories(s.dir / "served");
    test::make_key(*keygen, s.dir / "host", {"-t", "ed25519"}, "");
    test::make_key(*keygen, s.dir / "user", {"-t", "ed25519"}, "");
    REQUIRE(util::write_file_atomic(s.dir / "authorized_keys", util::read_file(s.dir / "user.pub").value_or("")));
    std::optional<test::RcloneServe> served;
    served.emplace(*rclone,
                   std::vector<std::string>{"serve", "sftp", util::path_to_utf8(s.dir / "served"), "--addr", "127.0.0.1:0",
                                            "--key", util::path_to_utf8(s.dir / "host"), "--authorized-keys",
                                            util::path_to_utf8(s.dir / "authorized_keys"), "--config", "NUL"},
                   s.dir);
    REQUIRE(served->started());
    const int port = test::listening_port(s.dir / "serve.log");
    REQUIRE_MESSAGE(port > 0, util::read_file(s.dir / "serve.log").value_or(""));
    REQUIRE(test::answers(port));
    const auto pub = util::split(util::trim(util::read_file(s.dir / "host.pub").value_or("")), ' ');
    REQUIRE(pub.size() >= 2);
    Scratch::pins(std::format("[127.0.0.1]:{} {} {}\n", port, pub[0], pub[1]));
    s.write(std::format("[Main]\nhost = 127.0.0.1\nport = {}\nuser = tester\nauth = key\nkey_file = {}\njump_only = true\n",
                        port, util::path_to_utf8(s.dir / "user")));
    const auto tested = server_ops::test_connection(s.env(), "Main");
    REQUIRE(tested.has_value());
    CHECK_MESSAGE(tested->ok(), tested->grab_error);
    CHECK(tested->login_only);
    CHECK(tested->grab_search.empty()); // nothing listed, searched or checked
    CHECK(tested->checksums.empty());
    CHECK_FALSE(tested->agreed.kex.empty());
    served.reset(); // before the folder: it holds its log open
}

TEST_CASE("jump hosts: a refused jump-host login kept for its servers is tried again after a Test, Trust or save") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->refuse = "Channel open failure (connect failed)"; // once logged in: Main couldn't reach Box
    const FakeLogins logins(host);
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\n" + s.key_login() + "jump = Main\n");
    Scratch::pins(std::format("jump.invalid {}\n[box.invalid]:23 {}\n", key, key));
    const auto logins_now = [&] {
        int n = 0;
        host->with([&](test::FakeJumpHost& h) { n = h.logins; });
        return n;
    };
    // A request for Box, as a download makes one: what it was told.
    const auto ask = [&] {
        const auto ctx = engine::load_context(s.conf, std::string("Box"), false);
        REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
        const auto target = engine::ssh_target(*ctx);
        REQUIRE_MESSAGE(target.has_value(), target.error_or(""));
        REQUIRE(target->jump);
        try {
            const auto end = jump::tunnel(*target->jump, target->host, target->port, std::chrono::seconds(5));
            jump::forget(end);
            ssh::close_tracked_socket(end);
            return std::string("opened");
        } catch (const ssh::Error& e) {
            return std::string(e.what());
        }
    };
    const std::string refused = "the jump host Main: jump.invalid didn't accept this user name and password";
    // Main's login refused once: kept, every request gets it without a login of its own.
    const auto refuse_once = [&] {
        jump::stop_all();
        host->with([](test::FakeJumpHost& h) { h.login_errors = {test::refused_login("dragon")}; });
        const int before = logins_now();
        CHECK(ask() == refused);
        CHECK(ask() == refused);
        CHECK(logins_now() == before + 1);
    };
    const std::string reached = "Main couldn't reach box.invalid:23";
    // A Test of Box logs in again itself.
    refuse_once();
    int before = logins_now();
    const auto tested = server_ops::test_connection(s.env(), "Box");
    REQUIRE(tested.has_value());
    CHECK_MESSAGE(tested->grab_error.contains(reached), tested->grab_error);
    CHECK(logins_now() == before + 1);
    // Trust, an Edit's save and an Add of another server through Main each forget it: the next
    // request logs in once.
    const std::vector<std::pair<std::string, std::function<void()>>> forgetting = {
        {"Trust", [&] { REQUIRE(server_ops::trust_server(s.env(), "Box", keys_of("box.invalid", 23))); }},
        {"Edit",
         [&] {
             REQUIRE(server_ops::update_server(s.env(), server_ops::edit_defaults(s.info("Box")), std::nullopt,
                                               std::nullopt));
         }},
        {"Add", [&] {
             auto lab = box("Main");
             lab.name = "Lab";
             lab.host = "lab.invalid";
             REQUIRE(server_ops::add_server(s.env(), lab, std::nullopt, keys_of("lab.invalid", 23)));
         }}};
    for (const auto& [what, forget] : forgetting) {
        CAPTURE(what);
        refuse_once();
        before = logins_now();
        forget();
        const auto said = ask();
        CHECK_MESSAGE(said.contains(reached), said);
        CHECK(logins_now() == before + 1);
    }
}

TEST_CASE("jump hosts: trusting the key at a jump host's address lets the servers behind it go on, whichever server it was trusted for; a refused login stays refused (ADD-SERVER.md 5.4)") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->refuse = "Channel open failure (connect failed)"; // once logged in: Main couldn't reach Box
    const FakeLogins logins(host);
    Scratch s;
    s.write(std::string(main_conf) + "\n[Twin]\nhost = jump.invalid\nuser = other\n" + s.key_login() +
            "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\n" + s.key_login() + "jump = Main\n");
    const std::string pins = std::format("jump.invalid {}\n[box.invalid]:23 {}\n", key, key);
    Scratch::pins(pins);
    const auto ctx = engine::load_context(s.conf, std::string("Box"), false);
    REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
    const auto target = engine::ssh_target(*ctx);
    REQUIRE_MESSAGE(target.has_value(), target.error_or(""));
    ssh::Pools pools;
    const auto pool = pools.get("Box", *target, 4);
    const auto ask = [&] {
        try {
            (void)pool->acquire();
        } catch (const ssh::Error& e) {
            return std::string(e.what());
        }
        return std::string("connected");
    };
    const auto refused_with = [&](ssh::Error e) {
        jump::stop_all();
        pools.try_again("Box");
        host->with([&](test::FakeJumpHost& h) { h.login_errors = {std::move(e)}; });
        const auto said = ask();
        CHECK(ask() == said); // kept
        return pools.refused("Box");
    };
    const std::string changed_line = "jump.invalid ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIIcfvRjeLDCODVUFjj961s567tBrFJqxX5X3c6gThli2";
    const auto trust_twin = [&] {
        REQUIRE(server_ops::trust_server(s.env(), "Twin", server_ops::HostKeys{.lines = {changed_line}, .fingerprints = {},
                                                                              .as = key_check::Case::changed}));
    };
    const auto key_refusal = refused_with(ssh::Error(
        budget::Failure::fatal, ssh::changed_key_problem({.server = {}, .user = "dragon", .host = "jump.invalid", .port = 22, .edit = "Main"})));
    REQUIRE(key_refusal.has_value());
    if (key_refusal) {
        CHECK(refusal::cause(*key_refusal) == "jumpKeyChanged");
        CHECK(refusal::not_tried("Box", *key_refusal) ==
              "not tried: the jump host Main's host key has changed: Host key… on its card in Settings, then Retry");
    }
    // By the jump host's key, not one at Box's own address.
    CHECK(pools.stopped_by_key("jump.invalid", 22) == std::vector<std::string>{"Box"});
    CHECK(pools.stopped_by_key("box.invalid", 23).empty());
    CHECK(pools.key_settled("box.invalid", 23).empty());
    CHECK(pools.refused("Box").has_value());
    trust_twin();
    CHECK_FALSE(pools.refused("Box"));
    CHECK_MESSAGE(ask().contains("Main couldn't reach box.invalid:23"), ask());
    // A password it refused is another matter: Main's own Edit, Test or Retry tries that again.
    Scratch::pins(pins);
    REQUIRE(refused_with(test::refused_login("dragon")).has_value());
    trust_twin();
    const auto still = pools.refused("Box");
    REQUIRE(still.has_value());
    if (still) CHECK(refusal::cause(*still) == "jump");
    CHECK(pools.key_settled("jump.invalid", 22).empty());
    CHECK(pools.refused("Box").has_value());
    // Nor does a Trust of Main that finds the key it trusts already, and writes nothing.
    CHECK_FALSE(server_ops::trust_server(s.env(), "Main", server_ops::HostKeys{.lines = {changed_line}, .fingerprints = {},
                                                                               .as = key_check::Case::same}).value_or(true));
    CHECK(pools.refused("Box").has_value());
    // The trusted key met there again by another server's login: forgotten without a Trust, and Box logs in.
    REQUIRE(refused_with(ssh::Error(budget::Failure::fatal, ssh::changed_key_problem({.server = {}, .user = "dragon", .host = "jump.invalid",
                                                                                       .port = 22, .edit = "Main"}))).has_value());
    CHECK(pools.key_settled("jump.invalid", 22) == std::vector<std::string>{"Box"});
    CHECK_FALSE(pools.refused("Box"));
    CHECK_MESSAGE(ask().contains("Main couldn't reach box.invalid:23"), ask());
}

TEST_CASE("jump hosts: a server's click tries its jump host's refused login once more, and what was refused is said to be the jump host's") {
    auto host = std::make_shared<test::FakeJumpHost>();
    host->refuse = "Channel open failure (connect failed)"; // once logged in: Main couldn't reach Box
    const FakeLogins logins(host);
    Scratch s;
    s.write(std::string(main_conf) + "\n[Box]\nhost = box.invalid\nport = 23\nuser = giorgi\n" + s.key_login() + "jump = Main\n");
    Scratch::pins(std::format("jump.invalid {}\n[box.invalid]:23 {}\n", key, key));
    const auto logins_now = [&] {
        int n = 0;
        host->with([&](test::FakeJumpHost& h) { n = h.logins; });
        return n;
    };
    jump::stop_all();
    host->with([](test::FakeJumpHost& h) { h.login_errors = {test::refused_login("dragon")}; });
    const auto ctx = engine::load_context(s.conf, std::string("Box"), false);
    REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
    const auto target = engine::ssh_target(*ctx);
    REQUIRE_MESSAGE(target.has_value(), target.error_or(""));
    ssh::Pools pools;
    CHECK_FALSE(pools.refused("Box")); // no pool of it yet
    const auto pool = pools.get("Box", *target, 4);
    CHECK_FALSE(pools.refused("Box"));
    const auto ask = [&]() -> ssh::Error {
        try {
            (void)pool->acquire();
        } catch (const ssh::Error& e) {
            return e;
        }
        return {budget::Failure::other, "connected"};
    };
    const int before = logins_now();
    const auto first = ask();
    CHECK(std::string(first.what()) == "the jump host Main: jump.invalid didn't accept this user name and password");
    CHECK_FALSE(first.remembered);
    // Kept by the jump host, not by the server's pool, and told as the jump host's, with its one time.
    CHECK_FALSE(pool->remembered());
    const auto said = pools.refused("Box");
    REQUIRE(said.has_value());
    const auto again = ask();
    CHECK(again.remembered);
    CHECK(logins_now() == before + 1);
    if (said) {
        CHECK(said->from == budget::From::jump_host);
        CHECK(said->problem.kind == ssh::Kind::password_refused);
        CHECK(first.refused_at == said->at);
        CHECK(again.refused_at == said->at);
        CHECK(refusal::cause(*said) == "jump");
    }
    // The click (a Retry, F5): the jump host logs in once more, whatever asks.
    pools.try_again("Box");
    CHECK_FALSE(pools.refused("Box"));
    CHECK(std::string(ask().what()).contains("Main couldn't reach box.invalid:23"));
    CHECK(logins_now() == before + 2);
    pools.try_again("Nobody"); // a server without a pool: nothing to do
}

TEST_CASE("jump hosts: every way grab reaches a server behind a jump host asks the jump host for it, never dials it") {
    // x.invalid exists nowhere: a direct dial would fail looking it up ("can't find the server").
    // The jump host is asked for it by name, and answers "connect failed".
    auto host = std::make_shared<test::FakeJumpHost>();
    host->refuse = "Channel open failure (connect failed)";
    const FakeLogins logins(host);
    Scratch s;
    s.write("[grab]\ndefault_remote = bx\n\n[Main]\nhost = jump.invalid\nuser = u\nauth = agent\n\n"
            "[bx]\nhost = x.invalid\nport = 23\nuser = u\n" + s.key_login() + "jump = Main\n");
    Scratch::pins(std::format("jump.invalid {}\n[x.invalid]:23 {}\n", key, key));
    std::size_t seen = 0;
    const auto through = [&](std::string_view what, const std::string& error) {
        CAPTURE(what);
        CHECK_MESSAGE(error.find("Main couldn't reach x.invalid:23") != std::string::npos, error);
        CHECK(error.find("can't find") == std::string::npos);
        std::vector<std::pair<std::string, int>> asked;
        host->with([&](test::FakeJumpHost& h) { asked = h.asked; });
        CHECK(asked.size() > seen);
        for (auto i = seen; i < asked.size(); ++i) CHECK(asked[i] == std::pair<std::string, int>{"x.invalid", 23});
        seen = asked.size();
    };

    const auto env = s.env();
    // Test, which says the route it took.
    const auto tested = server_ops::test_connection(env, "bx");
    REQUIRE(tested.has_value());
    CHECK(tested->grab_ok == false);
    CHECK(tested->jump == "Main");
    through("Test", tested->grab_error);
    // Trust's host-key scan, an Edit's, and Add's for a new server given the jump host.
    for (const auto purpose : {server_ops::Purpose::trust, server_ops::Purpose::edit}) {
        const auto reach = server_ops::reach_for(env, "bx", purpose);
        REQUIRE_MESSAGE(reach.has_value(), reach.error_or(""));
        const auto keys = server_ops::scan_host_keys("x.invalid", 23, {}, *reach);
        REQUIRE_FALSE(keys.has_value());
        through("scan", keys.error().what);
    }
    NewServer added;
    added.name = "nw";
    added.host = "x.invalid";
    added.port = 23;
    added.user = "u";
    added.auth = Auth::agent;
    added.jump = "Main";
    const auto add_reach = server_ops::reach_for_save(env, added);
    REQUIRE_MESSAGE(add_reach.has_value(), add_reach.error_or(""));
    through("Add's fetch", server_ops::scan_host_keys("x.invalid", 23, {}, *add_reach).error_or(ssh::Problem{}).what);

    // The context the window and the commands load: searches, lists, Browse.
    const auto ctx = engine::load_context(s.conf, std::string("bx"), false);
    REQUIRE_MESSAGE(ctx.has_value(), ctx.error_or(""));
    engine::SearchRequest req;
    req.target = "x";
    through("search", engine::search(*ctx, req).error_or(""));
    through("search_both", engine::search_both(*ctx, req).error_or(""));
    through("file list", file_list::fetch(*ctx, 1).error_or(""));
    const auto browsed = browse::list_live(*ctx, "", {});
    REQUIRE_FALSE(browsed.has_value());
    through("Browse", browsed.error().message);

    // Everything else takes a pool of the target ssh_target makes (Pools::get in the window and
    // the commands): one new pool each, so each one logs in.
    const auto target = engine::ssh_target(*ctx);
    REQUIRE_MESSAGE(target.has_value(), target.error_or(""));
    REQUIRE(target->jump);
    const auto fresh = [&] {
        return std::make_shared<ssh::Pool>([t = *target] { return ssh::open_session(t, "bx"); },
                                           ssh::Pools::download_options(2));
    };
    fetch::Connections connections;
    connections.configure("bx", 4);
    // Browse's account check (filesAccount) and the server changes.
    const auto where = [&] {
        return server_files::Where{.server = "bx",
                                   .pool = fresh(),
                                   .connections = &connections,
                                   .timeout = target->timeout,
                                   .on_command = {},
                                   .home = {},
                                   .on_undo = {}};
    };
    through("filesAccount", server_files::account(where()).error_or(""));
    through("rename", server_files::rename(where(), "a.txt", "b.txt").error_or(""));
    // Verify's check, a preview's read, Play.
    const auto hashes = ssh::hash_check(*fresh(), {}).value_or(ssh::HashCheck{});
    CHECK_FALSE(hashes.works);
    through("Verify", hashes.answer);
    {
        ssh::Reader reader(fresh(), "a.txt", ssh::ReadOptions{});
        const auto stat = reader.stat();
        REQUIRE_FALSE(stat.has_value());
        through("preview", stat.error().message);
    }
    {
        play::Server player(connections);
        const auto played = player.play(play::Server::File{.server = "bx",
                                                           .pool = fresh(),
                                                           .path = "v.mp4",
                                                           .name = "v.mp4",
                                                           .connections = 2,
                                                           .logins_at_once = 0,
                                                           .ahead = std::uint64_t{16} << 20,
                                                           .depth = 0,
                                                           .spares = 1},
                                        {}, {});
        REQUIRE_FALSE(played.has_value());
        through("Play", played.error());
    }
    // Uploads: their check, the upload's own first look, the cleaner of what one left.
    upload::Check check;
    check.server = "bx";
    check.dir = "up";
    upload::look_server(check, fresh(), connections);
    through("upload check", check.why);
    through("upload", upload::probe(*fresh(), "bx", "up").error_or(""));
    through("uploads' cleaner",
            upload::remove_temp(*fresh(), "up/" + upload::temp_name("a.txt", upload::new_token())).error_or(""));
    // A pool.
    std::string pooled;
    try {
        (void)fresh()->acquire();
    } catch (const ssh::Error& e) {
        pooled = e.what();
    }
    through("pool", pooled);
    // All of it on one jump-host login, the one for x.invalid:23 (decision 7).
    host->with([](test::FakeJumpHost& h) { CHECK(h.logins == 1); });
}
#endif
