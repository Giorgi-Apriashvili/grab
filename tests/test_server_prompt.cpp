// The route questions of `grab server add` and `edit` (server_prompt.hpp; PROXIES.md decision 5,
// JUMPHOSTS.md 3.12), answered by a script instead of a console: what is asked, with which default,
// what is said when an answer can't be taken, and the proxy or jump host that comes out. Every
// secret is an obviously fake one.

#include "guard.hpp"
#include "key_check.hpp"
#include "proxy.hpp"
#include "server_ops.hpp"
#include "server_prompt.hpp"
#include "servers.hpp"
#include "ssh_words.hpp"

#include <doctest/doctest.h>

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace grab;
using proxy::Kind;

namespace {

// Answers in order, as server_cli's console gives them: trimmed, Enter (an empty answer) giving
// the default; secrets as typed. Running out is the end of the input.
class Script {
public:
    explicit Script(std::vector<std::string> answers, std::vector<std::string> secrets = {})
        : answers_(std::move(answers)), secrets_(std::move(secrets)) {}

    std::vector<std::string> asked; // "prompt [default]", or the prompt alone
    std::vector<std::string> secret_asked;
    std::vector<std::string> said;

    [[nodiscard]] server_prompt::Console console() {
        return server_prompt::Console{
            .ask = [this](std::string_view prompt, std::string_view def) -> std::optional<std::string> {
                asked.push_back(def.empty() ? std::string(prompt) : std::string(prompt) + " [" + std::string(def) + "]");
                if (next_ == answers_.size()) return std::nullopt;
                const std::string a = answers_[next_++];
                return a.empty() ? std::string(def) : a;
            },
            .secret = [this](std::string_view prompt) -> std::optional<std::string> {
                secret_asked.emplace_back(prompt);
                if (next_secret_ == secrets_.size()) return std::nullopt;
                return secrets_[next_secret_++];
            },
            .say = [this](std::string_view line) { said.emplace_back(line); },
        };
    }
    // The proxy asked, with no jump host offered.
    [[nodiscard]] std::optional<proxy::Proxy> run(const server_ops::ProxyOffer& offer, std::string_view host = "box.example") {
        auto r = route(offer, jumps(), host);
        if (!r) return std::nullopt;
        CHECK(r->jump.empty());
        return r->proxy;
    }
    [[nodiscard]] std::optional<server_prompt::Route> route(const server_ops::ProxyOffer& offer,
                                                            const server_prompt::Jumps& j,
                                                            std::string_view host = "box.example") {
        servers::NewServer s;
        s.name = "Box";
        s.host = std::string(host);
        return server_prompt::ask_route(console(), offer, j, s);
    }
    // The route asked, the input never running out (an empty route and a failed check when it does).
    [[nodiscard]] server_prompt::Route answered(const server_ops::ProxyOffer& offer, const server_prompt::Jumps& j,
                                                std::string_view host = "box.example") {
        const auto r = route(offer, j, host);
        CHECK_MESSAGE(r.has_value(), "the input ran out");
        return r.value_or(server_prompt::Route{});
    }
    // A jump host offer for Box, and the check server_ops::check_jump would make: Main and Lab are
    // saved servers, Lab goes through Main, Pi isn't trusted yet; the names it was asked.
    [[nodiscard]] server_prompt::Jumps jumps(server_ops::JumpOffer offer = {.jump = {}, .servers = {"Main", "Pi"},
                                                                            .why_not = {}, .lost = {},
                                                                            .asks_jump_only = false,
                                                                            .jump_only = false}) {
        return server_prompt::Jumps{
            .offer = std::move(offer),
            .check = [this](std::string_view name) -> std::expected<std::string, std::string> {
                checked.emplace_back(name);
                if (name == "Main" || name == "main") return std::string("Main");
                if (name == "Box") return std::unexpected(std::string("a server can't be its own jump host"));
                if (name == "Lab") {
                    return std::unexpected(std::string(
                        "Lab goes through Main itself, and grab takes one jump host: choose Main, or connect Lab directly"));
                }
                if (name == "Pi") {
                    return std::unexpected(std::string("[Box] goes through Pi, whose host key isn't trusted yet: trust Pi "
                                                       "first (Trust on Pi's card, or grab server trust Pi)"));
                }
                return std::unexpected(std::format("there's no server called {}", name));
            },
        };
    }
    std::vector<std::string> checked;

private:
    std::vector<std::string> answers_;
    std::vector<std::string> secrets_;
    std::size_t next_ = 0;
    std::size_t next_secret_ = 0;
};

proxy::Proxy socks(int port, std::string user = {}, std::string password = {}) {
    return proxy::Proxy{.kind = Kind::socks5, .host = "127.0.0.1", .port = port, .user = std::move(user),
                        .password = std::move(password)};
}

const server_ops::ProxyOffer directly{.proxy = proxy::Proxy{}, .from = guard::ProxyFrom::none, .password_saved = false,
                                      .why = {}};

server_ops::ProxyOffer offering(proxy::Proxy p, bool saved, guard::ProxyFrom from = guard::ProxyFrom::line) {
    return server_ops::ProxyOffer{.proxy = std::move(p), .from = from, .password_saved = saved, .why = {}};
}

constexpr std::string_view connect_question = "Connect  1) directly  2) through a SOCKS5 proxy  3) through an HTTP proxy  4) "
                                              "through another server (jump host)";
constexpr std::string_view jump_question = "Jump host (a saved server: Main, Pi)";
constexpr std::string_view jump_only_question = "Only a jump host for other servers (kept out of searches and downloads)?";

} // namespace

TEST_CASE("server prompt: a new server connects directly with Enter; a proxy's user gets its password, not shown") {
    Script enter({""});
    CHECK(enter.run(directly) == proxy::Proxy{});
    CHECK(enter.asked == std::vector<std::string>{std::string(connect_question) + " [1]"});
    CHECK(enter.secret_asked.empty());

    Script with_login({"2", "127.0.0.1:9050", "alice"}, {"fake-proxy-pw"});
    CHECK(with_login.run(directly) == socks(9050, "alice", "fake-proxy-pw"));
    CHECK(with_login.asked == std::vector<std::string>{std::string(connect_question) + " [1]", "Proxy host:port",
                                                       "Proxy user name (Enter if none)"});
    CHECK(with_login.secret_asked == std::vector<std::string>{"Proxy password (not shown; Enter if none)"});
    CHECK(with_login.said.empty());

    // No user: no password asked; an IPv6 proxy in brackets.
    Script open({"3", "[::1]:3128", ""});
    CHECK(open.run(directly) == proxy::Proxy{.kind = Kind::http, .host = "::1", .port = 3128, .user = {}, .password = {}});
    CHECK(open.secret_asked.empty());
    // A user with no password: Enter is none.
    Script no_password({"2", "127.0.0.1:9050", "tor-circuit-1"}, {""});
    CHECK(no_password.run(directly) == socks(9050, "tor-circuit-1"));
}

TEST_CASE("server prompt: an answer grab can't take is asked again with the reason, never quoting it") {
    Script s({"5", "3", "socks5://fake-user:fake-pw@127.0.0.1:1080", "proxy.example", "proxy.example:3128", "fake:pw",
              "a b", "bob"},
             {"fake-proxy-pw"});
    CHECK(s.run(directly) == proxy::Proxy{.kind = Kind::http, .host = "proxy.example", .port = 3128, .user = "bob",
                                          .password = "fake-proxy-pw"});
    const std::string pasted = "  give the proxy's host and port alone, as 127.0.0.1:9050: its kind and user name are "
                               "asked on their own";
    CHECK(s.said == std::vector<std::string>{
                        "  1, 2, 3 or 4",
                        pasted,
                        "  give the proxy's port too (127.0.0.1:9050)",
                        "  the user name for an HTTP proxy can't hold ':' (Basic login)",
                        "  the proxy's user name can't hold spaces or control characters",
                    });
    CHECK(s.asked.size() == 8);

    // rclone's "user:password" form at a SOCKS5 user: asked again, the answer not quoted.
    Script colon({"2", "127.0.0.1:1080", "fake-user:fake-pw", "alice"}, {"fake-proxy-pw"});
    CHECK(colon.run(directly) == socks(1080, "alice", "fake-proxy-pw"));
    CHECK(colon.said == std::vector<std::string>{"  a proxy user name can't hold ':' here: type the password at its own "
                                                 "question (the copy for older grabs can't hold it either)"});
    CHECK(colon.asked.size() == 4);

    // A SOCKS5 password over 255 bytes, typed again.
    Script long_password({"2", "127.0.0.1:1080", "alice"}, {std::string(256, 'x'), "fake-ok"});
    CHECK(long_password.run(directly) == socks(1080, "alice", "fake-ok"));
    CHECK(long_password.said == std::vector<std::string>{"  the proxy's password is longer than SOCKS5 allows (255 bytes)"});
    CHECK(long_password.secret_asked.size() == 2);
    // An HTTP proxy's Basic password has no such limit.
    Script basic({"3", "127.0.0.1:3128", "alice"}, {std::string(300, 'y')});
    CHECK(basic.run(directly).value_or(proxy::Proxy{}).password.size() == 300);

    // A host with a zone can't go through a proxy: only directly.
    Script zoned({"2", "1"});
    CHECK(zoned.run(directly, "fe80::1%eth0") == proxy::Proxy{});
    CHECK(zoned.said == std::vector<std::string>{
                            "  the host fe80::1%eth0 is an address with a zone, which can't go through a proxy: choose 1"});
}

TEST_CASE("server prompt: an edit offers the current proxy; Enter keeps it, and its password only for the same proxy and user") {
    const auto line = offering(socks(9050, "alice"), true);
    Script keep({"", "", ""}, {""});
    CHECK(keep.run(line) == socks(9050, "alice"));
    CHECK(keep.asked == std::vector<std::string>{std::string(connect_question) + " [2]", "Proxy host:port [127.0.0.1:9050]",
                                                 "Proxy user name (- for none) [alice]"});
    CHECK(keep.secret_asked == std::vector<std::string>{"Proxy password (not shown; Enter keeps the saved one)"});
    CHECK(keep.said.empty());
    // A new one typed.
    Script typed({"", "", ""}, {"fake-new-pw"});
    CHECK(typed.run(line) == socks(9050, "alice", "fake-new-pw"));

    // Another port, user or kind: the saved password isn't for it.
    for (const auto& [answers, want] : {
             std::pair{std::vector<std::string>{"", "127.0.0.1:9051", ""}, socks(9051, "alice")},
             std::pair{std::vector<std::string>{"", "", "bob"}, socks(9050, "bob")},
             std::pair{std::vector<std::string>{"3", "", ""},
                       proxy::Proxy{.kind = Kind::http, .host = "127.0.0.1", .port = 9050, .user = "alice", .password = {}}},
         }) {
        Script other(answers, {""});
        CHECK(other.run(line) == want);
        CHECK(other.secret_asked == std::vector<std::string>{"Proxy password (not shown; Enter if none)"});
    }
    // None saved: Enter is none.
    Script unsaved({"", "", ""}, {""});
    CHECK(unsaved.run(offering(socks(9050, "alice"), false)) == socks(9050, "alice"));
    CHECK(unsaved.secret_asked == std::vector<std::string>{"Proxy password (not shown; Enter if none)"});
    // "-" takes the user away, and with it the password.
    Script no_user({"", "", "-"});
    CHECK(no_user.run(line) == socks(9050));
    CHECK(no_user.secret_asked.empty());
    // Directly.
    Script direct({"1"});
    CHECK(direct.run(line) == proxy::Proxy{});
    // An HTTP one by its IPv6 address, offered as written.
    Script v6({"", "", ""});
    CHECK(v6.run(offering(proxy::Proxy{.kind = Kind::http, .host = "::1", .port = 3128, .user = {}, .password = {}}, false)) ==
          proxy::Proxy{.kind = Kind::http, .host = "::1", .port = 3128, .user = {}, .password = {}});
    CHECK(v6.asked == std::vector<std::string>{std::string(connect_question) + " [3]", "Proxy host:port [[::1]:3128]",
                                               "Proxy user name (Enter if none)"});
}

TEST_CASE("server prompt: a proxy kept in grab's store is offered and said; with nothing offered one has to be chosen") {
    Script kept({"", "", ""}, {""});
    CHECK(kept.run(offering(socks(9, "fake-user"), true, guard::ProxyFrom::kept)) == socks(9, "fake-user"));
    CHECK(kept.said == std::vector<std::string>{
                           "  Box goes through the SOCKS5 proxy fake-user@127.0.0.1:9, kept in grab's store (from rclone, or "
                           "a proxy line since removed): Enter keeps it, and the save writes it into grab.conf"});
    CHECK(kept.secret_asked == std::vector<std::string>{"Proxy password (not shown; Enter keeps the saved one)"});

    const server_ops::ProxyOffer none{.proxy = std::nullopt, .from = guard::ProxyFrom::none, .password_saved = false,
                                      .why = "[Box] has both a SOCKS and an HTTP proxy (...)"};
    Script choose({"", "1"});
    CHECK(choose.run(none) == proxy::Proxy{});
    CHECK(choose.said == std::vector<std::string>{"  [Box] has both a SOCKS and an HTTP proxy (...)", "  1, 2, 3 or 4"});
    CHECK(choose.asked == std::vector<std::string>{std::string(connect_question), std::string(connect_question)});
    // Nothing offered: no address or user to keep either.
    Script fresh({"2", "127.0.0.1:1080", ""});
    CHECK(fresh.run(none) == socks(1080));
    CHECK(fresh.asked[1] == "Proxy host:port");
}

TEST_CASE("server prompt: the input running out at any question gives nothing") {
    const std::vector<std::string> all{"2", "127.0.0.1:9050", "alice"};
    for (std::size_t n = 0; n < all.size(); ++n) {
        CAPTURE(n);
        Script cut(std::vector<std::string>(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(n)));
        CHECK_FALSE(cut.run(directly).has_value());
    }
    Script no_secret(all);
    CHECK_FALSE(no_secret.run(directly).has_value());
    CHECK(no_secret.secret_asked.size() == 1);
}

// ---- the jump host (JUMPHOSTS.md 3.12) -------------------------------------------------------------

TEST_CASE("server prompt: answers 1-3 take the same lines as before 4 came, so a piped Add needs none more") {
    // A new server: the Connect question and the proxy's own, nothing after them.
    Script direct({"1"});
    const auto d = direct.answered(directly, direct.jumps());
    CHECK(d.proxy == proxy::Proxy{});
    CHECK(d.jump.empty());
    CHECK_FALSE(d.jump_only.has_value());
    CHECK(direct.asked == std::vector<std::string>{std::string(connect_question) + " [1]"});
    Script socks5({"2", "127.0.0.1:9050", ""});
    CHECK(socks5.answered(directly, socks5.jumps()).proxy == socks(9050));
    CHECK(socks5.asked.size() == 3);
    CHECK(socks5.checked.empty());
}

TEST_CASE("server prompt: 4 asks for a saved server, again with the reason for each name grab can't go through") {
    Script s({"4", "", "Mian", "Box", "Lab", "Pi", "main"});
    const auto r = s.answered(directly, s.jumps());
    CHECK(r.jump == "Main"); // as its section spells it
    CHECK(r.proxy == proxy::Proxy{});
    CHECK(s.asked == std::vector<std::string>{std::string(connect_question) + " [1]", std::string(jump_question),
                                              std::string(jump_question), std::string(jump_question),
                                              std::string(jump_question), std::string(jump_question),
                                              std::string(jump_question)});
    const std::string untrusted =
        "  [Box] goes through Pi, whose host key isn't trusted yet: trust Pi first (Trust on Pi's card, or grab server trust Pi)";
    CHECK(s.said == std::vector<std::string>{
                        "  give the name of a saved server",
                        "  there's no server called Mian",
                        "  a server can't be its own jump host",
                        "  Lab goes through Main itself, and grab takes one jump host: choose Main, or connect Lab directly",
                        untrusted,
                    });
    CHECK(s.checked == std::vector<std::string>{"Mian", "Box", "Lab", "Pi", "main"});
    CHECK(s.secret_asked.empty());
}

TEST_CASE("server prompt: 4 is refused for a server others go through, or with no server to go through, and for a zone") {
    const server_ops::JumpOffer through_it{.jump = {},
                                           .servers = {"Lab"},
                                           .why_not = "Box goes through Main, so Main connects directly or through a proxy",
                                           .lost = {},
                                           .asks_jump_only = false,
                                           .jump_only = false};
    Script s({"4", "1"});
    CHECK(s.answered(directly, s.jumps(through_it)).jump.empty());
    CHECK(s.said == std::vector<std::string>{"  Box goes through Main, so Main connects directly or through a proxy"});
    CHECK(s.checked.empty());

    Script zoned({"4", "2", "1"});
    CHECK(zoned.answered(directly, zoned.jumps(), "fe80::1%eth0").jump.empty());
    const std::string no_jump =
        "  the host fe80::1%eth0 is an address with a zone, which can't be reached through a jump host: choose 1";
    const std::string no_proxy = "  the host fe80::1%eth0 is an address with a zone, which can't go through a proxy: choose 1";
    CHECK(zoned.said == std::vector<std::string>{no_jump, no_proxy});
}

TEST_CASE("server prompt: an edit through a jump host offers 4 and it; with a proxy beside it nothing is offered") {
    const server_ops::JumpOffer via_main{
        .jump = "Main", .servers = {"Main", "Pi"}, .why_not = {}, .lost = {}, .asks_jump_only = false, .jump_only = false};
    Script keep({"", ""});
    CHECK(keep.answered(directly, keep.jumps(via_main)).jump == "Main");
    CHECK(keep.asked ==
          std::vector<std::string>{std::string(connect_question) + " [4]", std::string(jump_question) + " [Main]"});
    CHECK(keep.checked == std::vector<std::string>{"Main"});
    // Directly: the jump host goes.
    Script direct({"1"});
    const auto d = direct.answered(directly, direct.jumps(via_main));
    CHECK(d.jump.empty());
    CHECK(d.proxy == proxy::Proxy{});
    // A proxy instead: the jump host goes too.
    Script proxied({"2", "127.0.0.1:9050", ""});
    const auto p = proxied.answered(directly, proxied.jumps(via_main));
    CHECK(p.jump.empty());
    CHECK(p.proxy == socks(9050));

    // Both a proxy and a jump line (grab refuses such a server): no default, said why.
    Script both({"", "4", "Main"});
    CHECK(both.answered(offering(socks(9050), false), both.jumps(via_main)).jump == "Main");
    const std::string why = "  [Box] has both a proxy and a jump host: choose one in Edit (a jump host's own proxy carries "
                            "the first step)";
    CHECK(both.said == std::vector<std::string>{why, "  1, 2, 3 or 4"});
    CHECK(both.asked ==
          std::vector<std::string>{std::string(connect_question), std::string(connect_question), std::string(jump_question)});
}

TEST_CASE("server prompt: no jump line but grab's copy of a jump host kept: nothing offered, Enter asked again") {
    const std::string lost_text = "[Box] has a jump host kept in grab's store but no jump line in grab.conf: choose its "
                                  "jump host (4), or Directly (1)";
    const server_ops::JumpOffer lost{
        .jump = {}, .servers = {"Main", "Pi"}, .why_not = {}, .lost = lost_text, .asks_jump_only = false, .jump_only = false};
    // Enter alone is no answer: Directly is only ever typed.
    Script typed({"", "1"});
    const auto d = typed.answered(directly, typed.jumps(lost));
    CHECK(d.jump.empty());
    CHECK(d.proxy == proxy::Proxy{});
    CHECK(typed.said == std::vector<std::string>{"  " + lost_text, "  1, 2, 3 or 4"});
    CHECK(typed.asked == std::vector<std::string>{std::string(connect_question), std::string(connect_question)});
    // Its jump host chosen again.
    Script again({"4", "Main"});
    CHECK(again.answered(directly, again.jumps(lost)).jump == "Main");
    // Enter throughout runs out of input rather than connect it directly.
    Script enter({""});
    CHECK_FALSE(enter.route(directly, enter.jumps(lost)).has_value());
}

TEST_CASE("server prompt: the jump-only question comes only when the offer asks it; Enter keeps what the server is") {
    const auto offer = [](bool asks, bool only) {
        return server_ops::JumpOffer{
            .jump = {},
            .servers = {"Main"},
            .why_not = "Box goes through Main",
            .lost = {},
            .asks_jump_only = asks,
            .jump_only = only};
    };
    // Not asked (a new server, or one nothing goes through): nothing more than the route.
    Script none({"1"});
    CHECK_FALSE(none.answered(directly, none.jumps(offer(false, false))).jump_only.has_value());
    CHECK(none.asked.size() == 1);
    // Asked: [y/N], Enter keeps "no"; y makes it jump-only; an answer that isn't y or n is asked again.
    Script enter({"1", ""});
    CHECK(enter.answered(directly, enter.jumps(offer(true, false))).jump_only == false);
    CHECK(enter.asked.back() == std::string(jump_only_question) + " [y/N]");
    Script yes({"", "Y"});
    CHECK(yes.answered(directly, yes.jumps(offer(true, false))).jump_only == true);
    Script odd({"1", "maybe", "yes"});
    CHECK(odd.answered(directly, odd.jumps(offer(true, false))).jump_only == true);
    CHECK(odd.said == std::vector<std::string>{"  y or n"});
    // A jump-only server: [Y/n], Enter keeps it; n ends it.
    Script kept({"1", ""});
    CHECK(kept.answered(directly, kept.jumps(offer(true, true))).jump_only == true);
    CHECK(kept.asked.back() == std::string(jump_only_question) + " [Y/n]");
    Script ended({"1", "n"});
    CHECK(ended.answered(directly, ended.jumps(offer(true, true))).jump_only == false);
}

TEST_CASE("server prompt: the input running out at the jump host's question or the jump-only one gives nothing") {
    Script at_jump({"4"});
    CHECK_FALSE(at_jump.route(directly, at_jump.jumps()).has_value());
    Script refused_then_out({"4", "Mian"});
    CHECK_FALSE(refused_then_out.route(directly, refused_then_out.jumps()).has_value());
    Script at_only({"1"});
    const server_ops::JumpOffer asks{
        .jump = {}, .servers = {"Main"}, .why_not = {}, .lost = {}, .asks_jump_only = true, .jump_only = false};
    CHECK_FALSE(at_only.route(directly, at_only.jumps(asks)).has_value());
}

TEST_CASE("server prompt: a changed host key is taken by the full word yes on a console alone, never from a pipe (ADD-SERVER.md 5.4)") {
    for (const std::string_view answer : {"y", "yes", "YES", "Yes\r", ""}) {
        CAPTURE(answer);
        CHECK_FALSE(server_prompt::accept_changed_key(false, answer));
    }
    for (const std::string_view answer : {"yes", "YES", "Yes", " yes "}) {
        CAPTURE(answer);
        CHECK(server_prompt::accept_changed_key(true, answer));
    }
    for (const std::string_view answer : {"y", "Y", "", "no", "yes please", "ye", "1", "true"}) {
        CAPTURE(answer);
        CHECK_FALSE(server_prompt::accept_changed_key(true, answer));
    }
}

TEST_CASE("server prompt: the changed key's warning has both fingerprints under one another and every server there") {
    const std::string known = "[box.example]:23 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe\n";
    const std::string shown = "[box.example]:23 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIIcfvRjeLDCODVUFjj961s567tBrFJqxX5X3c6gThli2";
    const std::string rsa = "[box.example]:23 ssh-rsa AAAAB3NzaC1yc2EAAAABYQ==";
    using Lines = std::vector<std::string>;
    const auto warning = [&](const Lines& keys, const Lines& whose, const Lines& servers) {
        return server_prompt::changed_warning("box.example", 23, key_check::compare("box.example", 23, known, keys), whose, servers);
    };
    CHECK(warning({shown}, {"Main"}, {"Main", "Wrong1"}) ==
          Lines{"WARNING: box.example:23 presents a DIFFERENT host key than the one grab trusted (Main).",
                "  trusted:  ED25519 SHA256:ywO1vGcuyWrau4ru/uJwsZ9LRq+tgqE10Pd8d0IsAU4",
                "  now:      ED25519 SHA256:ZCom5G8qaBA9WJ9QsZNPs8koyWXQoXYylpHC8/DoVck",
                "Either the server's keys were replaced, or something else is answering at this address.",
                "Ask the server's owner before you trust it. Trusting replaces the old key for: Main, Wrong1."});
    // Only another kind of key now; no server saved there any more.
    const auto kinds = warning({rsa}, {}, {});
    REQUIRE(kinds.size() == 7);
    CHECK(kinds[0] == "WARNING: box.example:23 presents a DIFFERENT host key than the one grab trusted there.");
    CHECK(kinds[1] == "  trusted:  ED25519 SHA256:ywO1vGcuyWrau4ru/uJwsZ9LRq+tgqE10Pd8d0IsAU4");
    CHECK(kinds[2] == "  now:      no ED25519 key shown");
    CHECK(kinds[3] == "  trusted:  no RSA key");
    CHECK(kinds[4].starts_with("  now:      RSA     SHA256:"));
    CHECK(kinds[6] == "Ask the server's owner before you trust it. Trusting replaces the old key.");
    CHECK(server_prompt::changed_piped_hint(ssh::trust_command("Main")) == "check it, then run `grab server trust Main` on a console");
    CHECK(server_prompt::changed_piped_hint(ssh::trust_command("My Box")) ==
          "check it, then run `grab server trust \"My Box\"` on a console");
}
