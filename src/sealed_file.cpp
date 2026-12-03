#include "sealed_file.hpp"

#include "config.hpp"
#include "json.hpp"
#include "util.hpp"

#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace grab::sealed_file {

namespace {

// The file as it is now.
struct Read {
    json::Value servers;
    bool newer = false;
    std::string damaged; // why it can't be read; empty when it can (or there is none)
    bool io = false;     // not read at all (an I/O error): its content may be good
};

// A file whose content can't be read, and why.
Read damaged(std::string why) { return Read{.servers = {}, .newer = false, .damaged = std::move(why), .io = false}; }

Read read(const std::filesystem::path& file, const Kind& kind) {
    auto data = util::read_file_if_exists(file);
    if (!data) return Read{.servers = {}, .newer = false, .damaged = std::move(data.error()), .io = true};
    if (!*data) return Read{.servers = {}, .newer = false, .damaged = {}, .io = false}; // none yet
    const std::string& saved = **data;
    if (!saved.starts_with(kind.header)) return damaged(std::format("it isn't a file of {}", kind.what));
    const auto text = util::unprotect_for_user(std::string_view(saved).substr(kind.header.size()), kind.purpose);
    if (!text) return damaged("it can't be decrypted: another Windows account's, or damaged");
    auto doc = json::parse(*text);
    const json::Value* v = doc && doc->kind == json::Value::Kind::object ? doc->find("version") : nullptr;
    if (v == nullptr || v->kind != json::Value::Kind::number || v->number < 1) return damaged("it isn't what grab saves there");
    const bool newer = v->number > kind.version;
    const json::Value* servers = doc->find("servers");
    return Read{.servers = servers != nullptr ? *servers : json::Value{}, .newer = newer, .damaged = {}, .io = false};
}

std::expected<void, std::string> write(const std::filesystem::path& file, const Kind& kind, json::Value servers) {
    if (servers.kind != json::Value::Kind::object || servers.keys.empty()) {
        std::error_code ec;
        std::filesystem::remove(file, ec);
        if (ec) return util::fail(ec.message());
        return {};
    }
    json::Value doc = json::Value::make_object();
    doc.set("version", json::Value::make_number(kind.version));
    doc.set("servers", std::move(servers));
    const auto sealed = util::protect_for_user(json::stringify(doc), kind.purpose);
    if (!sealed) return util::fail("Windows couldn't encrypt it for your account");
    return util::write_file_atomic(file, std::string(kind.header) + *sealed);
}

} // namespace

Loaded load(const std::filesystem::path& file, const Kind& kind) {
    // Left where it is: not read at all (its content may be good), or not even the lock.
    const auto left = [](std::string why) { return Loaded{.servers = {}, .newer = false, .damaged = std::move(why), .aside = {}}; };
    Read first = read(file, kind);
    if (first.damaged.empty()) return Loaded{.servers = std::move(first.servers), .newer = first.newer, .damaged = {}, .aside = {}};
    if (first.io) return left(std::move(first.damaged));
    // Moved aside only while no other grab writes it, and only if it still can't be read then.
    auto lock = lock_settings();
    if (!lock) return left(std::move(first.damaged));
    Read now = read(file, kind);
    if (now.damaged.empty()) return Loaded{.servers = std::move(now.servers), .newer = now.newer, .damaged = {}, .aside = {}};
    if (now.io) return left(std::move(now.damaged));
    auto moved = util::move_aside(file, "bad");
    return Loaded{.servers = {}, .newer = false, .damaged = std::move(now.damaged), .aside = moved ? *moved : std::filesystem::path{}};
}

Loaded peek(const std::filesystem::path& file, const Kind& kind) {
    Read now = read(file, kind);
    return Loaded{.servers = std::move(now.servers), .newer = now.newer, .damaged = std::move(now.damaged), .aside = {}};
}

Updated update(const std::filesystem::path& file, const Kind& kind, const Edit& edit) {
    // Refused, the file left alone: what it holds isn't known.
    const auto unread = [&](std::string_view why) {
        return Updated{.changed = false, .error = std::format("{}{}", kind.cant_save, why), .unread = true, .damaged = {}, .aside = {}};
    };
    auto lock = lock_settings();
    if (!lock) return unread(lock.error());
    Read now = read(file, kind);
    std::string damaged;
    std::filesystem::path aside;
    if (now.io) return unread(now.damaged);
    if (!now.damaged.empty()) {
        auto moved = util::move_aside(file, "bad");
        if (!moved) return unread(std::format("{}, and it couldn't be moved aside: {}", now.damaged, moved.error()));
        damaged = std::move(now.damaged);
        aside = std::move(*moved);
        now = Read{.servers = {}, .newer = false, .damaged = {}, .io = false}; // the change starts from none
    }
    const auto done = [&](bool changed, std::string error) {
        return Updated{.changed = changed, .error = std::move(error), .unread = false, .damaged = damaged, .aside = aside};
    };
    auto next = edit(now.servers);
    if (!next) return done(false, std::move(next.error()));
    if (!*next) return done(false, {});
    if (now.newer) return done(false, std::string(kind.newer_text));
    if (auto saved = write(file, kind, std::move(**next)); !saved) return done(false, std::format("{}{}", kind.cant_save, saved.error()));
    return done(true, {});
}

} // namespace grab::sealed_file
