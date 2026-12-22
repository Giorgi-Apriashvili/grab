#pragma once

// The host keys a server shows beside the ones grab trusts for its address (ADD-SERVER.md 5.4, decision 3):
// whether they are the same, new, or changed, what both programs say of it, and which addresses showed a
// changed key in this run. Pins belong to host:port as grab's known_hosts names it, whatever the way there
// (a proxy, a jump host) and however many servers are saved for it.

#include "ssh.hpp"

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace grab::key_check {

enum class Case {
    fresh,   // no key is trusted for the address yet
    same,    // one of the trusted keys is shown, and none shown differs from a trusted one of its type
    changed, // anything else: a trusted type shown with another key, or none of the trusted types shown
};

struct Check {
    Case is = Case::fresh;
    std::vector<ssh::HostKey> trusted; // as known_hosts has them; the fingerprint "" where the key can't be read
    std::vector<ssh::HostKey> shown;
    // same: keys shown of a type none is trusted of. Named in the Details, never pinned: each type is read
    // over a connection of its own, so someone in between could pass the trusted one through and answer this
    // one himself.
    std::vector<ssh::HostKey> beside;
};

// The keys `known_hosts` (a file's text) pins for host:port, in its order: "[host]:port", for port 22 the
// plain host too, hashed names as well (servers::names_host); comments and marker lines aside.
[[nodiscard]] std::vector<ssh::HostKey> pinned(std::string_view host, int port, std::string_view known_hosts);
// `lines`: the keys the server shows, as ssh::known_host_line writes them for host:port.
[[nodiscard]] Check compare(std::string_view host, int port, std::string_view known_hosts,
                            std::span<const std::string> lines);
// A `same` whose trusted keys a login wouldn't take as `known_hosts` has them: it goes by the plain "host" or
// "[host]:port" and the key's whole base64 (ssh::pinned_algorithms, ssh::check_known_host), where pinned() also
// reads a hashed name, "[host]:22" and a key without its padding, as a hand or an import may leave them. The
// lines to write in place of that address's: the trusted keys the server showed, never the ones `beside` them.
// Empty: a login takes them as they are.
[[nodiscard]] std::vector<std::string> mended(std::string_view host, int port, std::string_view known_hosts, const Check& check);
// Whether `known_hosts` pins host:port with keys a login takes as they are written there (nothing would be
// mended): the login then goes by them, with no reading of the server's keys before it.
[[nodiscard]] bool usable(std::string_view host, int port, std::string_view known_hosts);

// One line of the changed warning, in both programs: the trusted key of a type, then under it the one shown
// now, so that a difference is easy to see.
struct Row {
    bool trusted = false; // else what the server shows now
    std::string type;     // as ssh-keygen names it ("ED25519"), printable whatever known_hosts holds
    std::string hash;     // "SHA256:..."; "" when no key of that type is there
    bool same = false;    // the trusted key, shown again beside one that changed
    bool operator==(const Row&) const = default;
};
[[nodiscard]] std::vector<Row> rows(const Check& check);

// ---- what both programs say --------------------------------------------------------------------------

// "Main, Wrong1": saved servers' names in a message.
[[nodiscard]] std::string names(const std::vector<std::string>& servers);
// Add, Edit or Trust read the keys trusted already: "Host key: the one already trusted for Box." `servers`:
// those saved at the address; none: "Host key: the one already trusted for box.example:22."
[[nodiscard]] std::string same_text(const std::vector<std::string>& servers, std::string_view host, int port);
// Host key…'s answer: "The host key is the one grab trusted (ED25519 SHA256:...)."
[[nodiscard]] std::string checked_text(const Check& check);
// `beside`, for the Details: "It also shows another kind of key, which grab doesn't use or trust: RSA
// SHA256:..."; "" for none.
[[nodiscard]] std::string beside_text(const Check& check);

// ---- the changed keys seen in this run ---------------------------------------------------------------

// A login (Connection::check_host_key) or a reading of its keys met another key at host:port than the trusted
// one: its servers' cards say so until a connection there shows a trusted key, or the key is trusted.
void note_changed(std::string_view host, int port, std::vector<ssh::HostKey> shown);
void forget_changed(std::string_view host, int port);
// Whether host:port showed a changed key that `known_hosts` still doesn't trust: another grab may have
// trusted it meanwhile.
[[nodiscard]] bool changed(std::string_view host, int port, std::string_view known_hosts);
// Told of each change of that (the window's cards), on the thread that met it.
using OnChange = std::function<void(const std::string& host, int port, bool changed)>;
void on_change(OnChange hook);

} // namespace grab::key_check
