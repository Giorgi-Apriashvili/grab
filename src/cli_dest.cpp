#include "cli_dest.hpp"

#include "local_name.hpp"
#include "remote.hpp"
#include "saveto.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <istream>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab {

namespace {

void error(std::ostream& err, std::string_view msg) { err << std::format("grab: error: {}\n", msg); }

constexpr std::string_view no_terminal = "no DEST given and no terminal to ask for one; pass DEST, e.g. grab NAME E:\\Downloads";

// One spelling of a folder, to tell two apart ("E:\Series\" and e:\series are one).
std::filesystem::path::string_type folder_key(const std::filesystem::path& folder) { return local::key(folder.lexically_normal() / ""); }

} // namespace

std::expected<std::filesystem::path, std::string> prepare_destination(const std::filesystem::path& in, bool create) {
    std::error_code ec;
    auto dest = std::filesystem::absolute(in, ec);
    if (ec) return util::failf("bad destination '{}': {}", util::path_to_utf8(in), ec.message());
    dest = dest.lexically_normal();
    if (std::filesystem::exists(dest, ec) && !std::filesystem::is_directory(dest, ec)) {
        return util::failf("destination '{}' exists and is not a directory", util::path_to_utf8(dest));
    }
    if (!create) return dest;
    std::filesystem::create_directories(dest, ec);
    if (ec) {
        return util::failf("cannot create destination '{}': {}", util::path_to_utf8(dest),
                           ec.message());
    }
    return dest;
}

std::expected<DestStart, DestStop> dest_start(const DestSetup& setup, std::ostream& err) {
    // A given DEST is checked before the search, so a typo fails fast; the rules aren't read.
    if (setup.dest) {
        auto prepared = prepare_destination(*setup.dest, !setup.dry_run);
        if (!prepared) {
            error(err, prepared.error());
            return std::unexpected(DestStop::config);
        }
        return DestStart{.dest = std::move(*prepared), .rules = {}, .by_rules = false};
    }
    // Read as they are, never moved aside or written: that is the window's (SAVETO.md 3.4).
    auto loaded = saveto::peek(setup.rules_file);
    if (!loaded.damaged.empty()) {
        err << std::format("grab: note: the save-to rules couldn't be read ({}); going on without them\n", loaded.damaged);
        loaded.rules.clear();
    }
    const auto mine = loaded.rules.find(setup.server);
    const bool by_rules = mine != loaded.rules.end() && !mine->second.rules.empty();
    // Asked after the pick, which needs a terminal; with rules, only a pick under none is.
    if (!by_rules && !setup.interactive) {
        error(err, no_terminal);
        return std::unexpected(DestStop::usage);
    }
    return DestStart{.dest = std::nullopt, .rules = by_rules ? std::move(mine->second) : saveto::Server{}, .by_rules = by_rules};
}

std::expected<std::vector<PickDest>, DestStop> dest_of_picks(const DestStart& start, const DestSetup& setup, const Picked& picks,
                                                             std::istream& in, std::ostream& err) {
    const std::size_t total = picks.paths.size();
    if (start.dest) return std::vector<PickDest>(total, PickDest{.folder = *start.dest, .dir_is_dest = false, .rule = {}, .no_rule = false});
    std::vector<PickDest> out(total);
    std::vector<saveto::Going> going; // the rules' folders
    if (start.by_rules) {
        // The window's own choice (SAVETO.md 3.7): the deepest rule, the server's folders below it
        // followed. A pick inside a folder picked in the same run isn't left out: the picks go one
        // after another, and it is found there.
        std::vector<saveto::Pick> asked;
        asked.reserve(total);
        for (const auto& path : picks.paths) asked.push_back(saveto::Pick{.server = setup.server, .path = path, .folder = picks.folders});
        const saveto::Rules rules{{setup.server, start.rules}};
        const auto plan = saveto::plan(asked, saveto::Request{.dest = {},
                                                              .once = false,
                                                              .rules = &rules,
                                                              .homes = {},
                                                              .mapping = picks.mapping,
                                                              .live = {},
                                                              .holders = {}});
        for (std::size_t i = 0; i < total; ++i) {
            const auto& d = plan.picks[i];
            if (d.rule.empty()) {
                out[i].no_rule = true;
                continue;
            }
            out[i] = PickDest{.folder = d.dest, .dir_is_dest = picks.folders && d.dir_is_dest, .rule = d.rule, .no_rule = false};
            going.push_back(saveto::Going{.folder = d.dest, .rule = d.rule, .rule_to = d.rule_to, .once = false});
        }
    }
    // The picks under no rule: asked about, which needs a terminal.
    std::vector<std::size_t> rest;
    for (std::size_t i = 0; i < total; ++i) {
        if (out[i].rule.empty()) rest.push_back(i);
    }
    if (!rest.empty() && !setup.interactive) {
        error(err, !start.by_rules ? std::string(no_terminal)
                                   : std::format("no DEST given, {} no save-to rule, and there is no terminal to ask; pass DEST, "
                                                 "e.g. grab NAME E:\\Downloads",
                                                 rest.size() == 1 ? std::string("1 pick has") : std::format("{} picks have", rest.size())));
        return std::unexpected(DestStop::usage);
    }
    // A drive that isn't there, or a folder that is a file: nothing is fetched, never a quiet fall
    // back to the question.
    if (auto why = saveto::unusable(going, saveto::Words::command)) {
        error(err, *why);
        return std::unexpected(DestStop::config);
    }
    // Where the rules send theirs, once per folder.
    std::set<std::pair<std::filesystem::path::string_type, std::string>> said;
    for (const auto& d : out) {
        if (d.rule.empty() || !said.emplace(folder_key(d.folder), d.rule).second) continue;
        err << std::format("Saving to {} (save-to rule for {})\n", util::path_to_utf8(d.folder), d.rule);
    }
    if (!rest.empty()) {
        std::filesystem::path answered;
        for (int attempt = 0;; ++attempt) {
            auto answer = ask_destination(in, err, picks.cwd, rest.size() < total ? rest.size() : 0);
            if (!answer) {
                error(err, answer.error());
                return std::unexpected(DestStop::usage);
            }
            auto prepared = prepare_destination(*answer, !setup.dry_run);
            if (prepared) {
                answered = std::move(*prepared);
                break;
            }
            error(err, prepared.error());
            if (attempt == 2) return std::unexpected(DestStop::config);
        }
        for (const std::size_t i : rest) out[i].folder = answered;
    }
    // The rules' folders made as DEST is (not with -n), each once.
    std::map<std::filesystem::path::string_type, std::filesystem::path> made;
    for (auto& d : out) {
        if (d.rule.empty()) continue;
        const auto key = folder_key(d.folder);
        if (const auto it = made.find(key); it != made.end()) {
            d.folder = it->second;
            continue;
        }
        auto prepared = prepare_destination(d.folder, !setup.dry_run);
        if (!prepared) {
            error(err, prepared.error());
            return std::unexpected(DestStop::config);
        }
        d.folder = std::move(*prepared);
        made.emplace(key, d.folder);
    }
    return out;
}

std::string why_text(const PickDest& d) {
    if (!d.rule.empty()) return std::format("save-to rule for {}", d.rule);
    return d.no_rule ? "no save-to rule" : "";
}

std::vector<std::string> rules_log(std::string_view server, std::span<const PickDest> going) {
    const auto by_rule = std::ranges::count_if(going, [](const PickDest& d) { return !d.rule.empty(); });
    if (by_rule == 0) return {};
    return {"-> by rules", std::string(server), std::format("{} of {} picks", by_rule, going.size())};
}

} // namespace grab
