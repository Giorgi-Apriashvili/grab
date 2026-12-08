#include "sfv.hpp"

#include "local_name.hpp"
#include "part_file.hpp"
#include "rclone_encoding.hpp"
#include "unpack_set.hpp"
#include "util.hpp"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab::sfv {

namespace {

namespace fs = std::filesystem;
using Key = fs::path::string_type;

constexpr std::size_t max_line = 4096;
constexpr std::size_t max_lines = 100000;
constexpr std::uint64_t max_file = std::uint64_t{1} << 20U;
// How much of a part one read takes: big enough that a 4 GB set is a thousand reads.
constexpr std::size_t read_block = std::size_t{4} << 20U;

std::string_view trim_blanks(std::string_view s) {
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string_view::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t") - b + 1);
}

// The CRC32 that 8 hex digits write; nullopt for anything else.
std::optional<std::uint32_t> crc_of(std::string_view hex) {
    if (hex.size() != 8) return std::nullopt;
    std::uint32_t crc = 0;
    for (const char c : hex) {
        std::uint32_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<std::uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<std::uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<std::uint32_t>(c - 'A' + 10);
        else return std::nullopt;
        crc = (crc << 4U) | digit;
    }
    return crc;
}

// Whether a line's name could be a part's: a plain name (a path never is), UTF-8.
bool plain_name(std::string_view name) {
    return !name.empty() && name.find_first_of("/\\:") == std::string_view::npos && rclone_enc::valid_utf8(name);
}

Key key_of(std::string_view utf8) {
    return local::key(util::path_from_utf8(utf8));
}

} // namespace

Parsed parse(std::string_view text) {
    Parsed out;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    std::size_t seen = 0;
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const std::string_view words = trim_blanks(line);
        if (words.empty() || words.front() == ';') continue;
        if (++seen > max_lines || line.size() > max_line || line.find('\0') != std::string_view::npos) {
            ++out.ignored;
            continue;
        }
        // The CRC32 is the last 8 characters, after a space or a tab; the name is what comes before.
        const auto crc = words.size() > 9 ? crc_of(words.substr(words.size() - 8)) : std::nullopt;
        const char gap = words.size() > 9 ? words[words.size() - 9] : '\0';
        const std::string_view name = crc ? trim_blanks(words.substr(0, words.size() - 9)) : std::string_view();
        if (!crc || (gap != ' ' && gap != '\t') || name.empty() || !rclone_enc::valid_utf8(name)) {
            ++out.ignored;
            continue;
        }
        out.lines.push_back(Line{.name = std::string(name), .crc = *crc});
    }
    return out;
}

std::expected<Parsed, std::string> load(const fs::path& p) {
    auto file = unpack::PartFile::open(p);
    if (!file) return util::fail(file.error().message);
    if (file->size() > max_file) return util::failf("it's larger than an .sfv can be ({} bytes)", file->size());
    std::string text(static_cast<std::size_t>(file->size()), '\0');
    const auto got = file->read(std::as_writable_bytes(std::span(text)));
    if (!got) return util::fail(got.error());
    text.resize(*got);
    return parse(text);
}

std::string_view state_name(State state) {
    switch (state) {
    case State::ok: return "ok";
    case State::differs: return "differs";
    case State::missing: return "missing";
    case State::not_listed: return "not-listed";
    case State::unreadable: return "unreadable";
    }
    return "unreadable"; // not reached: every State is above
}

bool passed(const Check& check) {
    return !check.cancelled && !check.parts.empty() &&
           std::ranges::all_of(check.parts, [](const PartCheck& p) { return p.state == State::ok; });
}

std::string problem(const Check& check) {
    if (check.cancelled) return "the .sfv check was cancelled";
    for (const auto& p : check.parts) {
        switch (p.state) {
        case State::ok: continue;
        case State::differs: return std::format("{} doesn't match the release's .sfv", p.name);
        case State::missing: return std::format("{} is missing", p.name);
        case State::not_listed: return std::format("the release's .sfv doesn't name {}", p.name);
        case State::unreadable: return std::format("{} couldn't be read: {}", p.name, p.error);
        }
    }
    return check.parts.empty() ? "the set has no parts to check" : "";
}

Check check(const fs::path& folder, std::span<const unpack_set::Part> parts, std::span<const Line> lines,
            const Options& options) {
    // Every CRC32 each name is given, by the name as Windows compares names.
    std::map<Key, std::vector<std::uint32_t>> given;
    for (const auto& line : lines) {
        if (plain_name(line.name)) given[key_of(line.name)].push_back(line.crc);
    }
    // What will be read: a part's path is the folder and the listing's name for it, never a line's.
    struct Planned {
        PartCheck result;
        const std::vector<std::uint32_t>* crcs = nullptr; // when a line names it
        fs::path path;                                     // when it is read
    };
    std::vector<Planned> plan;
    std::uint64_t total = 0;
    for (const auto& part : parts) {
        const auto it = given.find(key_of(part.name));
        const std::vector<std::uint32_t>* crcs = it == given.end() ? nullptr : &it->second;
        Planned p{.result = PartCheck{.name = part.name,
                                      .state = State::missing,
                                      .expected = crcs != nullptr ? std::optional(crcs->front()) : std::nullopt,
                                      .got = std::nullopt,
                                      .error = {}},
                  .crcs = crcs,
                  .path = {}};
        if (part.on_disk && crcs == nullptr) p.result.state = State::not_listed;
        if (part.on_disk && crcs != nullptr) {
            p.path = folder / util::path_from_utf8(part.name);
            std::error_code ec;
            const auto size = fs::file_size(p.path, ec);
            if (!ec) total += size;
        }
        plan.push_back(std::move(p));
    }

    Check out{.parts = {}, .cancelled = false};
    std::uint64_t done = 0;
    std::uint64_t reported = 0;
    const auto report = [&](std::uint64_t now) {
        now = std::min(now, total);
        if (now <= reported || !options.progress) return;
        reported = now;
        options.progress(now, total);
    };
    const auto cancelled = [&] { return options.cancel != nullptr && options.cancel->load(); };
    std::vector<std::byte> buffer(read_block);
    for (auto& p : plan) {
        if (p.path.empty()) {
            out.parts.push_back(std::move(p.result));
            continue;
        }
        auto file = unpack::PartFile::open(p.path);
        if (!file) {
            p.result.state = file.error().missing ? State::missing : State::unreadable;
            p.result.error = file.error().message;
            out.parts.push_back(std::move(p.result));
            continue;
        }
        auto crc = crc32_z(0, nullptr, 0);
        std::optional<std::string> failed;
        while (true) {
            if (cancelled()) {
                out.cancelled = true;
                return out;
            }
            const auto got = file->read(buffer);
            if (!got) {
                failed = got.error();
                break;
            }
            if (*got == 0) break;
            crc = crc32_z(crc, reinterpret_cast<const unsigned char*>(buffer.data()), *got);
            done += *got;
            report(done);
        }
        if (failed) {
            p.result.state = State::unreadable;
            p.result.error = std::move(*failed);
        } else {
            p.result.got = static_cast<std::uint32_t>(crc);
            const bool all_match = std::ranges::all_of(*p.crcs, [&](std::uint32_t c) { return c == *p.result.got; });
            p.result.state = all_match ? State::ok : State::differs;
        }
        out.parts.push_back(std::move(p.result));
    }
    if (total > reported && options.progress) options.progress(total, total);
    return out;
}

} // namespace grab::sfv
