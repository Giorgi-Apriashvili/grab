#include "server_form.hpp"

#include "config.hpp"
#include "fetch.hpp"
#include "json.hpp"
#include "key_check.hpp"
#include "local_name.hpp"
#include "proxy.hpp"
#include "server_conf.hpp"
#include "server_ops.hpp"
#include "servers.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "ssh_words.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::server_form {

namespace {

using json::Value;
using server_ops::Anyway;
using server_ops::HostKeys;
using server_ops::Save;

// Written through a volatile pointer, so that the compiler keeps it: nobody reads the bytes after.
void wipe_text(std::string& s) {
    volatile char* p = s.data();
    for (std::size_t i = 0; i < s.size(); ++i) p[i] = '\0';
    s.clear();
}

std::string typed_text(const Value& msg, std::string_view key) {
    return std::string(util::trim_typed(msg.string_of(key).value_or("")));
}

int number(const Value& msg, std::string_view key) {
    const Value* v = msg.find(key);
    return v != nullptr && v->kind == Value::Kind::number ? static_cast<int>(v->number) : 0;
}

bool on(const Value& msg, std::string_view key) {
    const Value* v = msg.find(key);
    return v != nullptr && v->kind == Value::Kind::boolean && v->boolean;
}

// The route the form gives (PROXIES.md 3.5): "proxyKind" none (directly), socks5 or http, with "proxyHost",
// "proxyPort" and "proxyUser" as typed; its password ("proxySecret") is read apart. nullopt: no kind chosen (an
// Edit whose proxy grab can't offer has to choose one).
std::optional<proxy::Proxy> proxy_of(const Value& msg) {
    const std::string kind = msg.string_of("proxyKind").value_or("");
    if (kind == "none") return proxy::Proxy{};
    if (kind != "socks5" && kind != "http") return std::nullopt;
    return proxy::Proxy{.kind = kind == "socks5" ? proxy::Kind::socks5 : proxy::Kind::http,
                        .host = typed_text(msg, "proxyHost"),
                        .port = number(msg, "proxyPort"),
                        .user = typed_text(msg, "proxyUser"),
                        .password = {}};
}

// A field's seconds (whole or to the millisecond, as grab.conf may hold them), null for blank; `least` to a day.
std::expected<std::optional<std::chrono::milliseconds>, ssh::Problem> seconds(const Value& msg, const char* field, int least) {
    const Value* v = msg.find(field);
    if (v == nullptr || v->kind == Value::Kind::null) return std::nullopt;
    if (v->kind != Value::Kind::number || !(v->number >= least && v->number <= 86400)) {
        return std::unexpected(ssh::Problem{.what = least == 0 ? "a number of seconds from 0 (no limit) to 86400 (24 hours), or blank"
                                                               : "a number of seconds from 1 to 86400 (24 hours), or blank",
                                            .field = field});
    }
    return std::chrono::milliseconds(std::llround(v->number * 1000));
}

// The Connection group (SETTINGS.md 3.3), always given by the form: blank (null) leaves the line out, so [grab]'s
// value applies, else grab's own. A time the section holds in another form that means the same ("1m30s") stays as
// written.
std::expected<servers::NewServer::ConnectKeys, ssh::Problem> connect_keys(const Value& msg) {
    servers::NewServer::ConnectKeys keys;
    if (const auto bind = msg.string_of("bind"); bind && !util::trim(*bind).empty()) keys.bind = std::string(util::trim(*bind));
    const auto connect = seconds(msg, "connectTimeout", 0);
    if (!connect) return std::unexpected(connect.error());
    const auto io = seconds(msg, "ioTimeout", 1);
    if (!io) return std::unexpected(io.error());
    keys.connect_timeout = *connect;
    keys.io_timeout = *io;
    return keys;
}

const server_ops::ServerInfo* saved(const std::vector<server_ops::ServerInfo>& list, std::string_view name) {
    const auto it = std::ranges::find(list, name, &server_ops::ServerInfo::name);
    return it == list.end() ? nullptr : &*it;
}

ssh::Problem problem(server_ops::Problem p) { return {.what = std::move(p.why), .hint = std::move(p.hint), .field = std::move(p.field)}; }

} // namespace

void Secret::wipe() { wipe_text(s_); }

void Sent::wipe() {
    secret.wipe();
    proxy_secret.wipe();
}

Sent read(const Value& msg) {
    Sent out;
    out.form = number(msg, "form");
    out.again = on(msg, "again");
    const bool editing = on(msg, "editing");
    out.save = editing ? Save::edit : Save::add;
    servers::NewServer& s = out.server;
    // Typed or pasted: one trim for the window and `grab server` (never for a password). A saved server's
    // name, an Edit's or the jump host's, comes as grab.conf has it, whatever it begins or ends with.
    s.name = server_ops::form_name(msg.string_of("name").value_or(""), editing);
    s.host = typed_text(msg, "host");
    s.user = typed_text(msg, "user");
    s.port = number(msg, "port");
    s.max_depth = number(msg, "depth");
    s.auth = server_conf::parse_auth(msg.string_of("auth").value_or("password")).value_or(servers::Auth::password);
    if (s.auth == servers::Auth::key) s.key_file = typed_text(msg, "keyFile");
    if (const Value* roots = msg.find("roots"); roots != nullptr && roots->kind == Value::Kind::array) {
        for (const auto& r : roots->items) {
            if (r.kind == Value::Kind::string && !util::trim(r.str).empty()) s.search_roots.push_back(normalize_root(r.str));
        }
    }
    out.secret = Secret(msg.string_of("secret").value_or(""));
    // The route, always given (PROXIES.md decision 5, as `grab server` asks it): directly, a proxy, or
    // "jump", another saved server as the jump host (JUMPHOSTS.md decision 4; "" none).
    const bool through = msg.string_of("proxyKind") == "jump";
    s.proxy = through ? std::optional(proxy::Proxy{}) : proxy_of(msg);
    s.jump = through ? server_ops::form_name(msg.string_of("jump").value_or(""), true) : std::string();
    // Used only as a jump host (decision 5), always given by the form.
    s.jump_only = on(msg, "jumpOnly");
    // Sent only with a user.
    if (s.proxy && s.proxy->kind != proxy::Kind::none && !s.proxy->user.empty()) out.proxy_secret = Secret(msg.string_of("proxySecret").value_or(""));

    const auto wrong = [&](const char* field, std::string why) {
        if (!out.wrong) out.wrong = ssh::Problem{.what = std::move(why), .field = field};
    };
    if (!s.proxy) wrong("connect", "choose how grab connects to it: Directly, SOCKS5 proxy, HTTP proxy or Another server");
    if (through && s.jump->empty()) wrong("jump", "choose the server to go through");
    if (s.max_depth < 1 || s.max_depth > 64) wrong("depth", "a number from 1 to 64");
    if (const int most = number(msg, "connections"); most != 0) { // 0 or missing: automatic
        if (most < 1 || most > 64) wrong("connections", "a number from 1 to 64, or blank for automatic");
        else s.max_connections = most;
    }
    if (msg.find("bind") != nullptr) {
        auto keys = connect_keys(msg);
        if (keys) s.connect = std::move(*keys);
        else if (!out.wrong) out.wrong = std::move(keys.error());
    }
    return out;
}

Typed::Typed(const Sent& sent) : server_(sent.server) {
    if (server_.proxy) server_.proxy->password = sent.proxy_secret.value();
    if (!sent.secret.empty()) secret_ = sent.secret.value();
}

Typed::~Typed() {
    if (server_.proxy) wipe_text(server_.proxy->password);
    if (secret_) wipe_text(*secret_);
}

std::optional<ssh::Problem> check(const server_ops::Env& env, const Sent& sent) {
    const servers::NewServer& s = sent.server;
    const bool editing = sent.save == Save::edit;
    std::vector<server_ops::ServerInfo> list;
    const server_ops::ServerInfo* now = nullptr;
    if (editing) {
        list = server_ops::list_servers(env);
        now = saved(list, s.name);
        if (now == nullptr) return ssh::Problem{.what = "no server called " + s.name};
    } else {
        if (auto why = servers::validate_name(s.name)) {
            const bool hidden = !local::hidden_character(s.name).empty();
            return ssh::Problem{.what = std::move(*why), .hint = hidden ? std::string(ssh::retype_hint) : std::string(), .field = "name"};
        }
        if (auto why = server_ops::name_taken(env, s.name)) return ssh::Problem{.what = std::move(*why), .field = "name"};
    }
    if (sent.wrong) return sent.wrong;
    const Typed typed(sent);
    // The checks grab.conf's details get everywhere (G5, G28), the proxy's password's length and the Connection
    // group's address included. An Edit's user left as it was isn't refused for a character that doesn't show.
    if (auto why = server_ops::check_server(typed.server(), now != nullptr ? std::string_view(now->user) : std::string_view())) {
        return problem(std::move(*why));
    }
    const auto no_secret = [](const char* what) { return ssh::Problem{.what = what, .field = "secret"}; };
    if (sent.secret.empty() && now != nullptr && server_ops::edit_needs_password(*now, s)) {
        const bool had = now->error.empty() && now->auth == servers::Auth::password && now->secret_saved == true;
        return no_secret(had ? "enter the password again for the new user, host or port" : "enter the password");
    }
    if (sent.secret.empty() && now == nullptr && s.auth == servers::Auth::password) return no_secret("enter the password");
    // The jump host chosen, as the fetch through it and the save take it (JUMPHOSTS.md 3.11): a saved server grab
    // connects to, with no jump host of its own, its key trusted first.
    if (s.jump && !s.jump->empty()) {
        if (auto why = server_ops::check_jump_field(env, s.name, *s.jump)) return problem(std::move(*why));
    }
    // Its key file, opened here with its passphrase (5.2), the last as it takes the longest.
    return server_ops::check_key(env, s, sent.secret.value());
}

bool needs_login(const server_ops::Env& env, const Sent& sent) {
    if (sent.save == Save::add) return true;
    const auto list = server_ops::list_servers(env);
    const auto* now = saved(list, sent.server.name);
    const Typed typed(sent);
    return now == nullptr || server_ops::edit_needs_login(*now, typed.server(), typed.secret());
}

bool asks_click(const ssh::Problem& why) { return ssh::held(why) && !ssh::about_host_key(why.kind); }

std::string block_warning(const ssh::Problem& why) {
    if (!ssh::server_counted(why.kind)) return {};
    std::string out = "Many servers block an address for a while after a few failed logins.";
    // The others' hints say what to do before the next try.
    if (why.kind == ssh::Kind::password_refused) out += " Check the user name and password before trying again.";
    if (why.kind == ssh::Kind::key_refused || why.kind == ssh::Kind::agent_keys_refused) out += " Check the user name and the key before trying again.";
    return out;
}

ssh::Problem said_after_save(const Failed& failed, const servers::NewServer& s) {
    if (!failed.refused) return failed.why;
    const bool direct = (!s.proxy || s.proxy->kind == proxy::Kind::none) && (!s.jump || s.jump->empty());
    return ssh::problem_of(ssh::said_for({.server = s.name, .user = s.user, .host = s.host, .port = s.port, .direct = direct}, failed.refused->error));
}

Value failed_message(int form, const Failed& failed) {
    const auto text = [](const std::string& s) { return Value::make_string(s); };
    Value v = Value::make_object();
    v.set("type", text("serverLoginFailed"));
    v.set("form", Value::make_number(form));
    v.set("field", text(failed.why.field));
    v.set("what", text(failed.why.what));
    v.set("hint", text(failed.why.hint));
    v.set("detail", text(failed.why.detail));
    v.set("warning", text(block_warning(failed.why)));
    v.set("saveAnyway", Value::make_bool(failed.anyway != Anyway::no));
    v.set("refused", Value::make_bool(asks_click(failed.why)));
    // Servers don't say which of the two is wrong (5.6).
    v.set("userToo", Value::make_bool(failed.why.kind == ssh::Kind::password_refused && failed.why.jump.empty()));
    return v;
}

Went go(const server_ops::Env& env, const Sent& sent, const std::optional<HostKeys>& kept, const Waits& waits) {
    using How = Went::How;
    const Typed typed(sent);
    const servers::NewServer& s = typed.server();
    std::string note;
    const auto ask = [&](server_ops::ReadKeys read) {
        Went out;
        out.how = How::ask;
        out.read = std::move(read);
        out.note = std::move(note);
        return out;
    };
    const auto cancelled = [] {
        Went out;
        out.how = How::cancelled;
        return out;
    };
    const auto failed = [](Failed why) {
        Went out;
        out.failed = std::move(why);
        return out;
    };

    // The server's keys, through the jump host or the proxy the form gives, with the bind and the times it gives.
    // Refused for a server grab doesn't connect to, before anything dials.
    ssh::Watch watch;
    bool dialled = false;
    const auto read_keys = [&](const std::optional<HostKeys>& trusted) -> std::expected<server_ops::ReadKeys, ssh::Problem> {
        auto reach = server_ops::reach_for_save(env, s);
        if (!reach) return std::unexpected(ssh::Problem{.what = reach.error()});
        dialled = true;
        watch = waits.watch();
        auto read = server_ops::read_host_keys(env, s.host, s.port, watch, *reach, trusted);
        if (read) note = server_ops::fetch_note(env.known_hosts, s.host, s.port, read->keys, *reach);
        wipe_text(reach->proxy.password);
        return read;
    };
    // The keys trusted there already, of another server than an Edit's own.
    const auto known = [&](const std::vector<std::string>& servers, const std::string& beside) {
        const bool own = sent.save == Save::edit && std::ranges::contains(servers, s.name);
        if (!own && waits.known) waits.known({.said = key_check::same_text(servers, s.host, s.port), .beside = beside});
    };

    std::optional<HostKeys> keys = kept;
    if (server_ops::must_read_keys(env, s.host, s.port, kept)) {
        // What the login would say of the agent before it connects, said before the keys are read and asked about.
        // Nothing is trusted there yet, so there is nothing to save anyway.
        watch = waits.watch();
        auto stuck = server_ops::agent_stuck(env, sent.save, s, typed.secret(), watch.stop);
        if (watch.stop.stop_requested()) return cancelled();
        if (stuck) return failed({.why = std::move(*stuck), .refused = {}});
        auto read = read_keys(kept);
        if (watch.stop.stop_requested()) return cancelled();
        if (!read) {
            const Anyway anyway = dialled ? server_ops::may_save_anyway(read.error(), false) : Anyway::no;
            return failed({.why = std::move(read.error()), .anyway = anyway, .refused = {}});
        }
        if (read->check.is != key_check::Case::same) return ask(std::move(*read));
        known(read->servers, key_check::beside_text(read->check));
        keys = std::move(read->keys);
    }

    watch = waits.watch();
    auto tried = server_ops::try_login(env, sent.save, s, typed.secret(), keys, watch, waits.seat);
    if (watch.stop.stop_requested()) return cancelled();
    if (!tried) return failed({.why = {.what = tried.error()}, .refused = {}});
    // known_hosts' own key, which only the login has looked at: said once it was the one.
    const auto& problem = tried->problem;
    const bool met = !problem || (problem->jump.empty() && (problem->stage == ssh::Stage::login || problem->stage == ssh::Stage::after_login));
    if (!keys && met) known(server_ops::servers_at(env, s.host, s.port), {});
    if (tried->ok()) {
        Went out;
        out.how = How::logged_in;
        out.keys = std::move(keys);
        out.tested = std::move(*tried);
        return out;
    }
    if (tried->read_keys) {
        auto read = read_keys(keys);
        if (watch.stop.stop_requested()) return cancelled();
        // The trusted ones after all, or not to be read now: what the login met is what there is to say.
        if (read && read->check.is != key_check::Case::same) return ask(std::move(*read));
    }
    return failed({.why = std::move(*tried->problem), .anyway = tried->anyway, .refused = std::move(tried->refused)});
}

std::expected<std::string, std::string> save(const server_ops::Env& env, const Sent& sent, const std::optional<HostKeys>& keys,
                                             const server_ops::Findings& found) {
    const Typed typed(sent);
    return sent.save == Save::add ? server_ops::add_server(env, typed.server(), typed.secret(), keys, found)
                                  : server_ops::update_server(env, typed.server(), typed.secret(), keys, found);
}

std::expected<std::string, std::string> save_anyway(const server_ops::Env& env, const Sent& sent, const std::optional<HostKeys>& keys,
                                                    const Failed& past) {
    const Typed typed(sent);
    return server_ops::save_anyway(env, sent.save, typed.server(), typed.secret(), past.anyway == Anyway::without_key ? std::nullopt : keys, past.why);
}

std::shared_ptr<void> login_seat(fetch::Connections& connections, ssh::Pools& pools, const std::string& server, const std::stop_token& stop) {
    // A short user at High priority, as a Test: a transfer above its share hands one back.
    auto seat = std::make_shared<fetch::Listing>(connections, server, stop, 1);
    if (seat->connections() == 0) return nullptr;
    if (const auto pool = pools.current(server)) pool->leave_room();
    return seat;
}

// ---- the open form ---------------------------------------------------------------------------------

Open::Place Open::place(const servers::NewServer& s) {
    std::string route;
    if (s.proxy && s.proxy->kind != proxy::Kind::none) route = proxy::said(*s.proxy);
    else if (s.jump && !s.jump->empty()) route = "jump " + *s.jump;
    return {.host = s.host, .port = s.port, .route = std::move(route)};
}

// The details a login goes by, and the server an Edit is for: what a login field is on the page (app.js
// LOGIN_FIELDS). As a digest (login_turn.cpp's way), so that no password stays here between two messages.
std::string Open::digest(const Sent& sent) {
    const servers::NewServer& s = sent.server;
    const Place at = place(s);
    const std::string port = std::to_string(s.port);
    const std::string auth(server_conf::auth_name(s.auth));
    const std::string bind = s.connect ? s.connect->bind.value_or("") : std::string();
    const std::array<std::string_view, 9> fields{sent.save == Save::edit ? std::string_view(s.name) : std::string_view(), s.host, port,
                                                 s.user, auth, s.key_file, at.route, bind, sent.save == Save::edit ? "edit" : "add"};
    std::string all;
    std::size_t size = 0;
    for (const auto field : fields) size += field.size() + 22;
    all.reserve(size + sent.secret.value().size() + sent.proxy_secret.value().size() + 44); // never moved while it holds them
    const auto add = [&all](std::string_view field) {
        all += std::to_string(field.size());
        all += ':';
        all += field;
        all += ';';
    };
    for (const auto field : fields) add(field);
    add(sent.secret.value());
    add(sent.proxy_secret.value());
    std::string out = util::sha256_hex(all);
    wipe_text(all);
    return out;
}

bool Open::meets(int form) {
    if (form <= closed_) return false;
    if (form != form_) {
        forget();
        form_ = form;
        closed_ = form - 1;
    }
    return true;
}

void Open::forget() {
    form_ = 0;
    running_ = false;
    failed_.reset();
    trusted_.reset();
    tried_.reset();
}

Open::Start Open::start(const Sent& sent) {
    if (!meets(sent.form) || running_) return Start::no;
    if (failed_ && asks_click(failed_->why.why) && !sent.again && failed_->details == digest(sent)) return Start::same;
    running_ = true;
    return Start::yes;
}

std::optional<Failed> Open::start_anyway(const Sent& sent) {
    if (!meets(sent.form) || running_ || !failed_ || failed_->why.anyway == Anyway::no || failed_->details != digest(sent)) return std::nullopt;
    running_ = true;
    return failed_->why;
}

void Open::ended(int form) {
    if (is(form)) running_ = false;
}

void Open::worked(int form) {
    if (is(form)) failed_.reset();
}

void Open::failed(const Sent& sent, Failed why) {
    if (is(sent.form)) failed_ = Kept{.details = digest(sent), .why = std::move(why)};
}

std::optional<HostKeys> Open::keys(const Sent& sent) {
    if (!is(sent.form) || !trusted_) return std::nullopt;
    if (trusted_->at != place(sent.server)) {
        trusted_.reset();
        // Its Save anyway was with those keys.
        if (failed_ && failed_->why.anyway == Anyway::yes) failed_.reset();
        return std::nullopt;
    }
    return trusted_->keys;
}

void Open::trust(int form, const servers::NewServer& at, HostKeys keys) {
    if (is(form)) trusted_ = Trusted{.at = place(at), .keys = std::move(keys)};
}

bool Open::first_there(const Sent& sent) {
    const Place at = place(sent.server);
    if (tried_ == at) return false;
    tried_ = at;
    return true;
}

void Open::close(int form) {
    if (form <= closed_) return;
    closed_ = form;
    if (form_ <= form) forget();
}

void Open::reset() {
    forget();
    closed_ = 0;
}

} // namespace grab::server_form
