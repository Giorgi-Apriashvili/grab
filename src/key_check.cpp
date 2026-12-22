#include "key_check.hpp"

#include "local_name.hpp"
#include "proxy.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::key_check {

namespace {

constexpr std::size_t type_most = 40; // characters of a type known_hosts names

// Base64's padding is optional in what a hand wrote.
std::string_view unpadded(std::string_view key) {
    while (key.ends_with('=')) key.remove_suffix(1);
    return key;
}

bool same_key(const ssh::HostKey& a, const ssh::HostKey& b) { return a.type == b.type && unpadded(a.key) == unpadded(b.key); }

bool any_of_type(const std::vector<ssh::HostKey>& keys, const std::string& type) {
    return std::ranges::contains(keys, type, &ssh::HostKey::type);
}
bool holds(const std::vector<ssh::HostKey>& keys, const ssh::HostKey& key) {
    return std::ranges::any_of(keys, [&](const ssh::HostKey& k) { return same_key(k, key); });
}

// As ssh-keygen names the type; one of a file grab didn't write is whatever stands there.
std::string label(std::string_view type) { return local::outside_text(servers::key_label(type), type_most); }

// "ED25519 SHA256:..., RSA SHA256:..."
std::string said(const std::vector<ssh::HostKey>& keys) {
    std::vector<std::string> out;
    out.reserve(keys.size());
    for (const auto& k : keys) out.push_back(std::format("{} {}", label(k.type), k.fingerprint));
    return util::join(out, ", ");
}

Check compare_keys(std::string_view host, int port, std::string_view known_hosts, std::vector<ssh::HostKey> shown) {
    Check out{.is = Case::fresh, .trusted = pinned(host, port, known_hosts), .shown = std::move(shown), .beside = {}};
    if (out.trusted.empty()) return out;
    bool matches = false;
    bool differs = false;
    for (const auto& key : out.shown) {
        if (holds(out.trusted, key)) matches = true;
        else if (any_of_type(out.trusted, key.type)) differs = true;
        else out.beside.push_back(key);
    }
    out.is = matches && !differs ? Case::same : Case::changed;
    if (out.is != Case::same) out.beside.clear();
    return out;
}

// The shown keys that are trusted.
std::vector<ssh::HostKey> met(const Check& check) {
    std::vector<ssh::HostKey> out;
    for (const auto& k : check.shown) {
        if (holds(check.trusted, k)) out.push_back(k);
    }
    return out;
}

// This run's changed keys, by host:port as grab.conf writes it (pins compare it as written).
struct Seen {
    std::mutex mutex;
    std::map<std::pair<std::string, int>, std::vector<ssh::HostKey>> at;
    OnChange hook;

    static Seen& get() {
        static Seen s;
        return s;
    }
};

} // namespace

std::vector<ssh::HostKey> pinned(std::string_view host, int port, std::string_view known_hosts) {
    std::vector<ssh::HostKey> out;
    for (const auto& raw : util::split(known_hosts, '\n')) {
        const auto line = util::trim(raw);
        if (line.empty() || line.front() == '#' || line.front() == '@') continue;
        const auto names_end = line.find_first_of(" \t");
        if (names_end == std::string_view::npos) continue;
        const auto names = util::split(line.substr(0, names_end), ',');
        if (std::ranges::none_of(names, [&](const std::string& n) { return servers::names_host(n, host, port); })) continue;
        const auto rest = util::trim(line.substr(names_end));
        const auto type_end = rest.find_first_of(" \t");
        if (type_end == std::string_view::npos) continue;
        const auto after = util::trim(rest.substr(type_end)); // the key, then a comment
        ssh::HostKey key{.type = std::string(rest.substr(0, type_end)),
                         .key = std::string(after.substr(0, after.find_first_of(" \t"))),
                         .fingerprint = {}};
        if (const auto blob = util::base64_decode(key.key); blob && !blob->empty()) key.fingerprint = ssh::fingerprint(*blob);
        out.push_back(std::move(key));
    }
    return out;
}

Check compare(std::string_view host, int port, std::string_view known_hosts, std::span<const std::string> lines) {
    std::vector<ssh::HostKey> shown;
    for (const auto& line : lines) {
        for (auto& key : pinned(host, port, line)) shown.push_back(std::move(key));
    }
    return compare_keys(host, port, known_hosts, std::move(shown));
}

std::vector<std::string> mended(std::string_view host, int port, std::string_view known_hosts, const Check& check) {
    if (check.is != Case::same) return {};
    const std::string offered = ssh::pinned_algorithms(known_hosts, host, port);
    bool usable = true;
    std::vector<std::string> out;
    for (const auto& key : met(check)) {
        out.push_back(ssh::known_host_line(host, port, key));
        usable = usable && offered.contains(ssh::pinned_algorithms(out.back(), host, port)) &&
                 ssh::check_known_host(known_hosts, host, port, util::base64_decode(key.key).value_or("")) == ssh::KnownHost::match;
    }
    if (usable) out.clear();
    return out;
}

bool usable(std::string_view host, int port, std::string_view known_hosts) {
    std::vector<std::string> lines; // as if the server showed every pinned key
    for (const auto& key : pinned(host, port, known_hosts)) lines.push_back(ssh::known_host_line(host, port, key));
    const auto check = compare(host, port, known_hosts, lines);
    return check.is == Case::same && mended(host, port, known_hosts, check).empty();
}

std::vector<Row> rows(const Check& check) {
    std::vector<std::string> types; // the trusted ones first
    for (const auto* keys : {&check.trusted, &check.shown}) {
        for (const auto& k : *keys) {
            if (!std::ranges::contains(types, k.type)) types.push_back(k.type);
        }
    }
    std::vector<Row> out;
    for (const auto& type : types) {
        for (const bool trusted : {true, false}) {
            const auto& mine = trusted ? check.trusted : check.shown;
            const auto& other = trusted ? check.shown : check.trusted;
            bool any = false;
            for (const auto& k : mine) {
                if (k.type != type) continue;
                any = true;
                out.push_back(Row{.trusted = trusted,
                                  .type = label(k.type),
                                  .hash = k.fingerprint.empty() ? "a key grab can't read" : k.fingerprint,
                                  .same = holds(other, k)});
            }
            if (!any) out.push_back(Row{.trusted = trusted, .type = label(type), .hash = {}, .same = false});
        }
    }
    return out;
}

std::string names(const std::vector<std::string>& servers) {
    std::vector<std::string> out;
    out.reserve(servers.size());
    for (const auto& s : servers) out.push_back(local::shown(s));
    return util::join(out, ", ");
}

std::string same_text(const std::vector<std::string>& servers, std::string_view host, int port) {
    return std::format("Host key: the one already trusted for {}.", servers.empty() ? proxy::address(host, port) : names(servers));
}

std::string checked_text(const Check& check) {
    const auto keys = met(check);
    return keys.size() == 1 ? std::format("The host key is the one grab trusted ({}).", said(keys))
                            : std::format("The host keys are the ones grab trusted ({}).", said(keys));
}

std::string beside_text(const Check& check) {
    if (check.beside.empty()) return {};
    return std::format("It also shows {}, which grab doesn't use or trust: {}",
                       check.beside.size() == 1 ? "another kind of key" : "other kinds of keys", said(check.beside));
}

void note_changed(std::string_view host, int port, std::vector<ssh::HostKey> shown) {
    auto& s = Seen::get();
    OnChange tell;
    {
        std::scoped_lock lock(s.mutex);
        auto& at = s.at[{std::string(host), port}];
        if (!at.empty() && at == shown) return;
        at = std::move(shown);
        tell = s.hook;
    }
    if (tell) tell(std::string(host), port, true);
}

void forget_changed(std::string_view host, int port) {
    auto& s = Seen::get();
    OnChange tell;
    {
        std::scoped_lock lock(s.mutex);
        if (s.at.erase({std::string(host), port}) == 0) return;
        tell = s.hook;
    }
    if (tell) tell(std::string(host), port, false);
}

bool changed(std::string_view host, int port, std::string_view known_hosts) {
    auto& s = Seen::get();
    std::vector<ssh::HostKey> shown;
    {
        std::scoped_lock lock(s.mutex);
        const auto it = s.at.find({std::string(host), port});
        if (it == s.at.end()) return false;
        shown = it->second;
    }
    return compare_keys(host, port, known_hosts, std::move(shown)).is == Case::changed;
}

void on_change(OnChange hook) {
    auto& s = Seen::get();
    std::scoped_lock lock(s.mutex);
    s.hook = std::move(hook);
}

} // namespace grab::key_check
