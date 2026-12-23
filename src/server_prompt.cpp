#include "server_prompt.hpp"

#include "guard.hpp"
#include "key_check.hpp"
#include "proxy.hpp"
#include "server_conf.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "util.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::server_prompt {

namespace {

// Asks until `refused` takes the answer (nullopt); its reason is said each time it doesn't.
// nullopt when the input ran out.
template <class Refused>
std::optional<std::string> ask_until(const Console& io, std::string_view prompt, std::string_view def,
                                     Refused refused) {
    for (;;) {
        auto a = io.ask(prompt, def);
        if (!a) return std::nullopt;
        if (auto why = refused(*a)) {
            io.say("  " + *why);
            continue;
        }
        return a;
    }
}

// The proxy's own questions once its kind is chosen: its address, its user and, with a user, its
// password; `offered` (nullptr: none) gives the defaults, and its password is kept with Enter while
// `password_saved` and the kind, address and user stay the offered ones.
std::optional<proxy::Proxy> ask_proxy_details(const Console& io, const proxy::Proxy* offered, bool password_saved,
                                              proxy::Kind kind, std::string_view server) {
    using proxy::Kind;
    proxy::Proxy p;
    p.kind = kind;
    const bool had = offered != nullptr && offered->kind != Kind::none;
    // Each answer the check takes goes into `p`, so `p` holds the last one when the asking ends.
    auto address = ask_until(io, "Proxy host:port", had ? proxy::address(offered->host, offered->port) : "",
                             [&](const std::string& v) -> std::optional<std::string> {
                                 auto read = proxy::parse_address(v);
                                 if (!read) return read.error();
                                 p.host = std::move(read->host);
                                 p.port = read->port;
                                 return server_conf::check_proxy(p, server);
                             });
    if (!address) return std::nullopt;

    // An offered user is kept with Enter; "-" is none.
    const std::string_view had_user = had ? std::string_view(offered->user) : std::string_view();
    auto user = ask_until(io, had_user.empty() ? "Proxy user name (Enter if none)" : "Proxy user name (- for none)",
                          had_user, [&](const std::string& v) -> std::optional<std::string> {
                              p.user = v == "-" ? std::string() : v;
                              // rclone's "user:password" form: the password would land in grab.conf
                              // and in messages, and the copy for older grabs splits at the ':'
                              // (an HTTP user is refused it by check_proxy, for Basic login).
                              if (p.kind == Kind::socks5 && p.user.contains(':')) {
                                  return "a proxy user name can't hold ':' here: type the password at its own "
                                         "question (the copy for older grabs can't hold it either)";
                              }
                              return server_conf::check_proxy(p, server);
                          });
    if (!user) return std::nullopt;
    if (p.user.empty()) return p;

    // The saved password goes on only to the proxy and user it was typed for (as update_server
    // keeps it).
    const bool keeps = password_saved && had && offered->kind == p.kind && offered->host == p.host &&
                       offered->port == p.port && offered->user == p.user;
    for (;;) {
        auto typed = io.secret(keeps ? "Proxy password (not shown; Enter keeps the saved one)"
                                     : "Proxy password (not shown; Enter if none)");
        if (!typed) return std::nullopt;
        if (p.kind == Kind::socks5 && typed->size() > 255) {
            std::ranges::fill(*typed, '\0');
            io.say("  the proxy's password is longer than SOCKS5 allows (255 bytes)");
            continue;
        }
        p.password = std::move(*typed);
        return p;
    }
}

// The jump host's name, asked until `jumps.check` takes one; `def` the offered one. Its name as its
// section spells it, or nullopt when the input ran out.
std::optional<std::string> ask_jump_host(const Console& io, const Jumps& jumps, std::string_view def) {
    const auto& servers = jumps.offer.servers;
    const std::string prompt = servers.empty() ? std::string("Jump host (a saved server)")
                                               : std::format("Jump host (a saved server: {})", util::join(servers, ", "));
    std::string named;
    auto answer = ask_until(io, prompt, def, [&](const std::string& v) -> std::optional<std::string> {
        if (v.empty()) return "give the name of a saved server";
        auto checked = jumps.check(v);
        if (!checked) return checked.error();
        named = std::move(*checked);
        return std::nullopt;
    });
    if (!answer) return std::nullopt;
    return named;
}

} // namespace

std::optional<Route> ask_route(const Console& io, const server_ops::ProxyOffer& offer, const Jumps& jumps,
                               const servers::NewServer& s) {
    using proxy::Kind;
    const std::string_view server = s.name;
    const std::string_view host = s.host;
    const server_ops::JumpOffer& j = jumps.offer;
    // A proxy and a jump host both (refused, 3.8): nothing is offered, one has to be chosen.
    const bool both = offer.proxy && offer.proxy->kind != Kind::none && !j.jump.empty();
    const proxy::Proxy* const offered = offer.proxy && !both ? &*offer.proxy : nullptr;
    // No jump line, but a jump host was chosen for it (grab refuses it rather than go around one):
    // nothing is offered either, so Enter never takes it directly.
    const bool lost = !j.lost.empty() && (offered == nullptr || offered->kind == Kind::none);
    if (both) {
        io.say("  " + server_conf::jump_and_proxy_text(server));
    } else if (lost) {
        io.say("  " + j.lost);
    } else if (offered == nullptr && !offer.why.empty()) {
        io.say("  " + offer.why);
    }
    if (offered != nullptr && offer.from == guard::ProxyFrom::kept) {
        io.say(std::format("  {} goes through {}, kept in grab's store (from rclone, or a proxy line since removed): "
                           "Enter keeps it, and the save writes it into grab.conf",
                           server, proxy::said(*offered)));
    }
    const std::string_view was = offered == nullptr || lost      ? ""
                                 : offered->kind == Kind::socks5 ? "2"
                                 : offered->kind == Kind::http   ? "3"
                                 : !j.jump.empty()               ? "4"
                                                                 : "1";
    auto how = ask_until(io,
                         "Connect  1) directly  2) through a SOCKS5 proxy  3) through an HTTP proxy  4) through another "
                         "server (jump host)",
                         was, [&](const std::string& v) -> std::optional<std::string> {
                             if (v != "1" && v != "2" && v != "3" && v != "4") return "1, 2, 3 or 4";
                             // A proxy, and a jump host, take the server's name or address as it is
                             // (3.8): a zone means nothing there.
                             if (v == "4" && host.contains('%')) {
                                 return std::format("the host {} is an address with a zone, which can't be reached "
                                                    "through a jump host: choose 1",
                                                    host);
                             }
                             if (v == "4" && !j.why_not.empty()) return j.why_not;
                             if (v != "1" && v != "4" && host.contains('%')) {
                                 return std::format("the host {} is an address with a zone, which can't go through a "
                                                    "proxy: choose 1",
                                                    host);
                             }
                             return std::nullopt;
                         });
    if (!how) return std::nullopt;

    Route out;
    if (*how == "4") {
        auto named = ask_jump_host(io, jumps, was == "4" ? std::string_view(j.jump) : std::string_view());
        if (!named) return std::nullopt;
        out.jump = std::move(*named);
    } else if (*how != "1") {
        auto p = ask_proxy_details(io, offered, offer.password_saved, *how == "2" ? Kind::socks5 : Kind::http, server);
        if (!p) return std::nullopt;
        out.proxy = std::move(*p);
    }

    // Only of a server others go through, or one that is jump-only already (decision 5); Enter
    // keeps what it is.
    if (j.asks_jump_only) {
        auto only = ask_until(io,
                              std::format("Only a jump host for other servers (kept out of searches and downloads)? {}",
                                          j.jump_only ? "[Y/n]" : "[y/N]"),
                              "", [](const std::string& v) -> std::optional<std::string> {
                                  const auto a = util::to_lower(v);
                                  if (a.empty() || a == "y" || a == "yes" || a == "n" || a == "no") return std::nullopt;
                                  return "y or n";
                              });
        if (!only) return std::nullopt;
        const auto a = util::to_lower(*only);
        out.jump_only = a.empty() ? j.jump_only : a == "y" || a == "yes";
    }
    return out;
}

std::vector<std::string> changed_warning(std::string_view host, int port, const key_check::Check& check,
                                         const std::vector<std::string>& whose, const std::vector<std::string>& servers) {
    std::vector<std::string> out{
        std::format("WARNING: {} presents a DIFFERENT host key than the one grab trusted{}.", proxy::address(host, port),
                    whose.empty() ? std::string(" there") : std::format(" ({})", key_check::names(whose)))};
    for (const auto& r : key_check::rows(check)) {
        std::string key = std::format("{:<7} {}{}", r.type, r.hash, r.same && !r.trusted ? "  (the same)" : "");
        if (r.hash.empty()) key = std::format("no {} key{}", r.type, r.trusted ? "" : " shown");
        out.push_back(std::format("  {:<9} {}", r.trusted ? "trusted:" : "now:", key));
    }
    out.emplace_back("Either the server's keys were replaced, or something else is answering at this address.");
    // It is replaced as soon as it is answered. The window's Add and Edit log in first and replace it with the save
    // (ADD-SERVER.md 5.5, chunk 6): these words change once the command's do too (chunk 7).
    out.push_back(std::format("Ask the server's owner before you trust it. Trusting replaces the old key{}.",
                              servers.empty() ? std::string() : " for: " + key_check::names(servers)));
    return out;
}

bool accept_changed_key(bool console, std::string_view answer) { return console && util::to_lower(util::trim(answer)) == "yes"; }

std::string changed_piped_hint(std::string_view command) { return std::format("check it, then run `{}` on a console", command); }

} // namespace grab::server_prompt
