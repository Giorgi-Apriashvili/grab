#pragma once

// Questions of `grab server add` and `edit` that don't need a console to be tried: the console's
// reading and printing stay in server_cli.cpp, which hands them in. The route (PROXIES.md
// decision 5, JUMPHOSTS.md 3.12): asked as the window's form asks it, directly, through a SOCKS5
// or an HTTP proxy (its address, its user and, with a user, its password, never shown), or through
// another saved server, a jump host; then, of a server others go through, whether it is only a
// jump host. And a changed host key (ADD-SERVER.md 5.4), which add, edit and trust warn of alike.

#include "key_check.hpp"
#include "proxy.hpp"
#include "server_ops.hpp"
#include "servers.hpp"

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::server_prompt {

// How questions are put. `ask` shows the prompt, with `def` in brackets when there is one, and
// gives the answer trimmed (Enter: `def`); `secret` the same without echo, Enter an empty
// answer; nullopt from either when the input ran out. `say` prints a line between them: why an
// answer can't be taken, before the question comes again.
struct Console {
    std::function<std::optional<std::string>(std::string_view prompt, std::string_view def)> ask;
    std::function<std::optional<std::string>(std::string_view prompt)> secret;
    std::function<void(std::string_view line)> say;
};

// The fourth way (JUMPHOSTS.md 3.12): `offer` as server_ops::edit_jump gives it, and `check` the
// jump host answered (server_ops::check_jump): its name as its section spells it, or why the server
// can't go through it.
struct Jumps {
    server_ops::JumpOffer offer;
    std::function<std::expected<std::string, std::string>(std::string_view jump)> check;
};

// The route asked: the proxy (kind none: directly or through the jump host), the jump host's name
// ("" none), and the jump-only answer (nullopt: not asked, the section's stays).
struct Route {
    proxy::Proxy proxy;
    std::string jump;
    std::optional<bool> jump_only;
};

// How server `s` (its name and host) is reached, asked with `offer` and `jumps.offer` as the
// defaults (server_ops::edit_proxy and edit_jump; directly for a new server): "Connect  1) directly
// 2) through a SOCKS5 proxy  3) through an HTTP proxy  4) through another server (jump host)".
// 2 and 3: the proxy's host:port, its user name (Enter keeps the offered one; "-" is none) and,
// with a user, its password, not shown: Enter keeps the saved one while the kind, address and user
// are the offered ones and one is saved, else Enter is none. Each answer is checked as grab.conf's
// `proxy` line is (server_conf::check_proxy), a SOCKS5 password for its 255 bytes, and a host with
// a zone can't go through a proxy. 1-3 are asked as before 4 was there, so a script that pipes
// them needs no new line. 4: "Jump host (a saved server: Main, Lab)", asked again with the reason
// `jumps.check` gives for an unknown name, the server itself, a chain, one grab doesn't connect to
// or one not trusted yet; 4 itself is refused with `jumps.offer.why_not`, or for a host with a
// zone. An edit going through a jump host offers 4 and that jump host. Nothing is offered when
// `offer` has no proxy (its `why` is said first), or for both a proxy and a jump host (said too):
// one has to be chosen. Then, only when `jumps.offer.asks_jump_only` (a saved server others go
// through, or jump-only already; never a new one): "Only a jump host for other servers (kept out
// of searches and downloads)? [y/N]" ([Y/n] for a jump-only one: Enter keeps what it is). Returns
// the route, the proxy with its password as typed (empty: none, or the saved one as above:
// NewServer::proxy), or nullopt when the input ran out.
[[nodiscard]] std::optional<Route> ask_route(const Console& io, const server_ops::ProxyOffer& offer, const Jumps& jumps,
                                             const servers::NewServer& s);

// ---- a changed host key ------------------------------------------------------------------------------

// "WARNING: box.example:22 presents a DIFFERENT host key than the one grab trusted (Main).", the trusted and
// the shown fingerprints one under the other, and what trusting it replaces, line by line. `whose`: the
// servers the trusted key is named for; `servers`: every saved one at the address (server_ops::servers_at),
// either of them empty when none is saved there.
[[nodiscard]] std::vector<std::string> changed_warning(std::string_view host, int port, const key_check::Check& check,
                                                       const std::vector<std::string>& whose,
                                                       const std::vector<std::string>& servers);
inline constexpr std::string_view changed_question = "Type yes to trust the NEW key";
// Whether `answer` takes a changed key: the full word yes, in any case, typed on a console. Never one that
// comes from a pipe, whatever it says: a script answers a question it was written for, not this one.
[[nodiscard]] bool accept_changed_key(bool console, std::string_view answer);
// What to do where no console answers, after "the host key has changed; nothing was changed": "check it, then
// run `grab server trust Main` on a console". `command`: ssh::trust_command of a server saved at the address;
// where none is, the command that asked ("grab server add").
[[nodiscard]] std::string changed_piped_hint(std::string_view command);

} // namespace grab::server_prompt
