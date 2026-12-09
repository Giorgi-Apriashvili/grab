#include "gui_state.hpp"

#include "activity.hpp"
#include "auto_retry.hpp"
#include "config.hpp"
#include "conn_budget.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "unpack_rows.hpp"
#include "unpack_write.hpp"
#include "upload_existing.hpp"
#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace grab {

std::filesystem::path state_dir(const std::filesystem::path& grab_conf) {
    const auto home = util::config_home() / "grab";
    const auto own = config_folder_name(grab_conf);
    return own ? home / "configs" / util::path_from_utf8(*own) : home;
}

std::string webview_profile(const std::filesystem::path& grab_conf) {
    if (!config_folder_name(grab_conf)) return {};
    std::error_code ec;
    return "grab-" + config_key(std::filesystem::absolute(grab_conf, ec).parent_path());
}

namespace {
constexpr std::string_view recent_header = "grab-recent-searches-sealed 1\n";
constexpr std::string_view recent_purpose = "grab recent searches";
} // namespace

json::Value load_recent(const std::filesystem::path& file) {
    if (auto data = util::read_file_if_exists(file)) {
        const std::optional<std::string>& saved = *data;
        if (!saved) return json::Value::make_array(); // none yet
        if (saved->starts_with(recent_header)) {
            const auto text =
                util::unprotect_for_user(std::string_view(*saved).substr(recent_header.size()), recent_purpose);
            if (text) {
                if (auto doc = json::parse(*text); doc && doc->kind == json::Value::Kind::array) return *doc;
            }
        }
    }
    // Unreadable, damaged, another user's, or DPAPI failing for now: moved aside, so the next
    // search's save doesn't replace it, and the list starts empty (review G215).
    if (!util::move_aside(file, "bad")) {
        // Not even that: the next search's save replaces it.
    }
    return json::Value::make_array();
}

bool save_recent(const std::filesystem::path& file, const json::Value& items) {
    json::Value kept = json::Value::make_array();
    if (items.kind == json::Value::Kind::array) {
        for (const auto& it : items.items) {
            if (kept.items.size() == recent_max) break;
            if (it.kind == json::Value::Kind::object && json::stringify(it).size() <= 4096) kept.push(it);
        }
    }
    std::error_code ec;
    if (kept.items.empty()) {
        std::filesystem::remove(file, ec);
        return !ec;
    }
    const auto sealed = util::protect_for_user(json::stringify(kept), recent_purpose);
    return sealed && util::write_file_atomic(file, std::string(recent_header) + *sealed).has_value();
}

std::optional<SortOrder> sort_from_json(const json::Value& v) {
    auto key = v.string_of("key");
    auto dir = v.string_of("dir");
    if (key != "name" && key != "size" && key != "modified") return std::nullopt;
    if (dir != "asc" && dir != "desc") return std::nullopt;
    SortOrder order{std::move(*key), std::move(*dir)};
    if (const auto* then = v.find("then"); then != nullptr && order.key == "size") {
        if (auto before = sort_from_json(*then); before && before->key != "size") {
            order.then_key = std::move(before->key);
            order.then_dir = std::move(before->dir);
        }
    }
    return order;
}

json::Value sort_to_json(const SortOrder& s) {
    json::Value v = json::Value::make_object();
    v.set("key", json::Value::make_string(s.key));
    v.set("dir", json::Value::make_string(s.dir));
    if (!s.then_key.empty()) v.set("then", sort_to_json(SortOrder{s.then_key, s.then_dir}));
    return v;
}

std::optional<double> split_from_json(const json::Value& v) {
    if (v.kind != json::Value::Kind::number) return std::nullopt;
    return std::clamp(v.number, split_min, split_max);
}

DownloadsView downloads_view_from_json(const json::Value& v) {
    DownloadsView view;
    if (v.kind != json::Value::Kind::object) return view;
    const auto known = [](std::string_view column) { return std::ranges::contains(download_columns, column); };
    if (const auto* sort = v.find("sort"); sort != nullptr) {
        auto key = sort->string_of("key");
        auto dir = sort->string_of("dir");
        if (key && known(*key) && (dir == "asc" || dir == "desc")) {
            view.sort = SortOrder{std::move(*key), std::move(*dir)};
        }
    }
    if (const auto* widths = v.find("widths"); widths != nullptr && widths->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < widths->keys.size(); ++i) {
            const auto& px = widths->items[i];
            if (!known(widths->keys[i]) || px.kind != json::Value::Kind::number) continue;
            // Clamped before the conversion: a huge number doesn't fit an int.
            view.widths[widths->keys[i]] = static_cast<int>(std::lround(std::clamp(
                px.number, static_cast<double>(min_column_px), static_cast<double>(max_column_px))));
        }
    }
    return view;
}

json::Value downloads_view_to_json(const DownloadsView& v) {
    json::Value out = json::Value::make_object();
    out.set("sort", v.sort ? sort_to_json(SortOrder{v.sort->key, v.sort->dir}) : json::Value{});
    json::Value widths = json::Value::make_object();
    for (const auto& [column, px] : v.widths) widths.set(column, json::Value::make_number(px));
    out.set("widths", std::move(widths));
    return out;
}

namespace {

// A limit's switch and its MiB/s ("limitOn" + "limitMiBps", or the upload limit's keys): what of
// them is valid goes into `on` and `mibps`.
void limit_from(const json::Value& doc, const char* on_key, const char* mibps_key, bool& on, double& mibps) {
    if (const auto* v = doc.find(on_key); v != nullptr && v->kind == json::Value::Kind::boolean) on = v->boolean;
    if (const auto* v = doc.find(mibps_key); v != nullptr && v->kind == json::Value::Kind::number &&
                                             v->number >= min_limit_mibps && v->number <= max_limit_mibps) {
        mibps = v->number;
    }
}

// A change of a limit made during the schedule ("limitChange", "uploadLimitChange"); nullopt for
// anything broken.
std::optional<schedule::Override> override_from(const json::Value* c) {
    if (c == nullptr || c->kind != json::Value::Kind::object) return std::nullopt;
    const auto* on = c->find("on");
    const auto* mibps = c->find("mibps");
    const auto* scheduled = c->find("scheduled");
    const auto* until = c->find("until");
    auto in_range = [](const json::Value* v) {
        return v != nullptr && v->kind == json::Value::Kind::number && v->number >= min_limit_mibps &&
               v->number <= max_limit_mibps;
    };
    if (on == nullptr || on->kind != json::Value::Kind::boolean || !in_range(mibps) || !in_range(scheduled) ||
        until == nullptr || until->kind != json::Value::Kind::number || until->number <= 0 || until->number >= 1e15) {
        return std::nullopt;
    }
    return schedule::Override{.limit = {.on = on->boolean, .mibps = mibps->number},
                              .scheduled = scheduled->number,
                              .until = static_cast<std::int64_t>(until->number)};
}

json::Value override_to_json(const schedule::Override& o) {
    json::Value c = json::Value::make_object();
    c.set("on", json::Value::make_bool(o.limit.on));
    c.set("mibps", json::Value::make_number(o.limit.mibps));
    c.set("scheduled", json::Value::make_number(o.scheduled));
    c.set("until", json::Value::make_number(static_cast<double>(o.until)));
    return c;
}

GuiState gui_state_from(const json::Value* doc) {
    GuiState s;
    if (doc == nullptr || doc->kind != json::Value::Kind::object) return s;

    auto number = [](const json::Value* v) -> std::optional<int> {
        if (v == nullptr || v->kind != json::Value::Kind::number) return std::nullopt;
        return static_cast<int>(v->number);
    };
    if (const auto* w = doc->find("window"); w != nullptr && w->kind == json::Value::Kind::object) {
        const auto x = number(w->find("x"));
        const auto y = number(w->find("y"));
        const auto width = number(w->find("width"));
        const auto height = number(w->find("height"));
        if (x && y && width && height && *width > 0 && *height > 0) {
            WindowPlacement p{*x, *y, *width, *height, false};
            if (const auto* m = w->find("maximized"); m && m->kind == json::Value::Kind::boolean) {
                p.maximized = m->boolean;
            }
            s.window = p;
        }
    }
    if (const auto* l = doc->find("layout"); l != nullptr && l->kind == json::Value::Kind::number && l->number >= 0 &&
                                             l->number <= 1000 && l->number == std::floor(l->number)) {
        s.layout = static_cast<int>(l->number);
    }
    s.last_remote = doc->string_of("lastRemote").value_or("");
    if (const auto* sort = doc->find("sort")) s.sort = sort_from_json(*sort);
    if (const auto* split = doc->find("split")) s.split = split_from_json(*split);
    if (const auto* view = doc->find("downloads")) s.downloads = downloads_view_from_json(*view);
    if (const auto* d = doc->find("destinations"); d != nullptr && d->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < d->keys.size(); ++i) {
            if (d->items[i].kind == json::Value::Kind::string && !d->items[i].str.empty()) {
                s.destinations[d->keys[i]] = d->items[i].str;
            }
        }
    }
    if (auto p = number(doc->find("parallel"))) s.parallel = std::clamp(*p, min_parallel, max_parallel);
    if (const auto* on = doc->find("verifyDownloads"); on != nullptr && on->kind == json::Value::Kind::boolean) {
        s.verify_downloads = on->boolean;
    }
    if (const auto e = upload::parse_existing(doc->string_of("uploadExisting").value_or(""))) {
        s.upload_existing = std::string(upload::name(*e));
    }
    limit_from(*doc, "limitOn", "limitMiBps", s.limit_on, s.limit_mibps);
    limit_from(*doc, "uploadLimitOn", "uploadLimitMiBps", s.upload_limit_on, s.upload_limit_mibps);
    if (const auto* rules = doc->find("speedSchedule")) s.speed_schedule = schedule::from_json(*rules);
    s.limit_change = override_from(doc->find("limitChange"));
    s.upload_limit_change = override_from(doc->find("uploadLimitChange"));
    if (const auto* l = doc->find("serverLimits"); l != nullptr && l->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < l->keys.size(); ++i) {
            if (auto n = number(&l->items[i]); n && *n >= 1) s.server_limits[l->keys[i]] = *n;
        }
    }
    if (const auto* t = doc->find("timings"); t != nullptr && t->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < t->keys.size(); ++i) {
            // rclone serve's start, which previews and Play no longer wait for (phase 6).
            if (t->keys[i].starts_with("serve:")) continue;
            if (auto n = number(&t->items[i]); n && *n >= activity::min_ms && *n <= activity::max_ms) {
                s.timings[t->keys[i]] = *n;
            }
        }
    }
    if (const auto* on = doc->find("updateCheck"); on != nullptr && on->kind == json::Value::Kind::boolean) {
        s.update_check = on->boolean;
    }
    if (const auto* t = doc->find("lastUpdateCheck"); t != nullptr && t->kind == json::Value::Kind::number && t->number > 0) {
        s.last_update_check = static_cast<std::int64_t>(t->number);
    }
    s.latest_version = doc->string_of("latestVersion").value_or("");
    s.latest_page = doc->string_of("latestPage").value_or("");
    // Missing, or a word this grab doesn't know (a later grab's): Auto.
    if (const auto theme = doc->string_of("theme"); theme && is_theme(*theme)) s.theme = *theme;
    if (const auto* r = doc->find("autoRetry"); r != nullptr && r->kind == json::Value::Kind::object) {
        auto_retry::Settings a;
        if (const auto* on = r->find("on"); on != nullptr && on->kind == json::Value::Kind::boolean) a.on = on->boolean;
        if (const auto n = number(r->find("times"))) a.times = *n;
        if (const auto n = number(r->find("minutes"))) a.minutes = *n;
        s.auto_retry = auto_retry::clamped(a);
    }
    // Missing, or of another kind or a word this grab doesn't know: the default, as the theme.
    if (const auto* on = doc->find("browseLive"); on != nullptr && on->kind == json::Value::Kind::boolean) {
        s.browse_live = on->boolean;
    }
    if (const auto f = doc->string_of("dateFormat"); f && is_date_format(*f)) s.date_format = *f;
    if (const auto f = doc->string_of("sizeFormat"); f && is_size_format(*f)) s.size_format = *f;
    // Settings → Transfers → After download: missing, or of another kind or a word this grab
    // doesn't know, the default (off; keep the archives).
    if (const auto* on = doc->find("unpack"); on != nullptr && on->kind == json::Value::Kind::boolean) s.unpack = on->boolean;
    if (const auto f = unpack::parse_fate(doc->string_of("afterUnpack").value_or(""))) s.after_unpack = std::string(unpack::fate_name(*f));
    // Keep-awake: on unless gui.json says off (decision 8).
    if (const auto* on = doc->find("keepAwake"); on != nullptr && on->kind == json::Value::Kind::boolean) s.keep_awake = on->boolean;
    return s;
}

} // namespace

bool is_theme(std::string_view name) { return name == "auto" || name == "light" || name == "dark"; }

bool is_date_format(std::string_view name) { return name == "iso" || name == "windows"; }

bool is_size_format(std::string_view name) { return name == "iec" || name == "explorer" || name == "si"; }

util::DateStyle date_style_of(std::string_view name) {
    return name == "windows" ? util::DateStyle::windows : util::DateStyle::iso;
}

util::SizeStyle size_style_of(std::string_view name) {
    return name == "explorer" ? util::SizeStyle::explorer : name == "si" ? util::SizeStyle::si : util::SizeStyle::iec;
}

bool theme_is_dark(std::string_view theme, bool windows_dark) {
    if (theme == "light") return false;
    if (theme == "dark") return true;
    return windows_dark;
}

namespace {

// A change's words in the middle of a sentence: "copying holiday".
std::string mid_sentence(std::string_view words) {
    std::string out(words);
    if (!out.empty() && out[0] >= 'A' && out[0] <= 'Z') out[0] = static_cast<char>(out[0] - 'A' + 'a');
    return out;
}

// Transfers running, queued, or failed and waiting to be tried again by themselves (Quit and closing
// to the tray speak of them together).
bool transfers_active(const TrayStatus& s) { return s.running + s.queued + s.retrying > 0; }

// "Downloads are still running or queued"; with none running or queued but failed ones waiting for
// their next try, "A failed download waits to be tried again" ("2 failed downloads wait ...").
std::string transfers_words(const TrayStatus& s) {
    if (s.running + s.queued > 0) return "Downloads are still running or queued";
    return s.retrying == 1 ? std::string("A failed download waits to be tried again")
                           : std::format("{} failed downloads wait to be tried again", s.retrying);
}

// What goes on after the downloads: "an archive is unpacking", "3 archives are unpacking" (waiting for
// their turn among them), "a download is moving", "2 downloads are moving" (AFTER-DOWNLOAD.md 9), or
// both joined: "an archive is unpacking and a download is moving".
std::string after_words(const TrayStatus& s) {
    std::string out;
    if (s.unpacking > 0) out = s.unpacking == 1 ? "an archive is unpacking" : std::format("{} archives are unpacking", s.unpacking);
    if (s.moving > 0) {
        out += std::format("{}{}", out.empty() ? "" : " and ",
                           s.moving == 1 ? std::string("a download is moving") : std::format("{} downloads are moving", s.moving));
    }
    return out;
}

// Unpacking or moving after the downloads.
bool after_active(const TrayStatus& s) { return s.unpacking + s.moving > 0; }

std::string capitalized(std::string words) {
    if (!words.empty() && words[0] >= 'a' && words[0] <= 'z') words[0] = static_cast<char>(words[0] - 'a' + 'A');
    return words;
}

} // namespace

std::string tray_tip(const TrayStatus& s) {
    const int active = s.running + s.queued;
    std::string transfers;
    if (active > 0) transfers += std::format(" {} downloading", active);
    if (s.paused > 0) transfers += std::format("{} {} paused", active > 0 ? "," : "", s.paused);
    if (!transfers.empty() && s.total > 0) transfers += std::format(", {}%", s.bytes * 100 / s.total);
    if (s.unpacking > 0) transfers += std::format("{} {} unpacking", transfers.empty() ? "" : ",", s.unpacking);
    if (s.moving > 0) transfers += std::format("{} {} moving", transfers.empty() ? "" : ",", s.moving);
    if (s.retrying > 0) transfers += std::format("{} {} waiting to try again", transfers.empty() ? "" : ",", s.retrying);
    if (transfers.empty() && s.change.empty()) return "grab";
    if (s.change.empty()) return "grab:" + transfers;
    if (transfers.empty()) return std::format("grab: {}", mid_sentence(s.change));
    return std::format("grab:{}; {}", transfers, mid_sentence(s.change));
}

bool keeps_running(const TrayStatus& s) { return transfers_active(s) || after_active(s) || !s.change.empty(); }

std::string quit_question(const TrayStatus& s) {
    // Only failed transfers waiting for their next try (3.20): quitting drops the try (they come back
    // paused at the next start).
    if (s.retrying > 0 && s.running + s.queued == 0 && !after_active(s) && s.change.empty()) {
        return s.retrying == 1 ? "A failed download waits to be tried again by itself.\n\nQuit anyway?"
                               : std::format("{} failed downloads wait to be tried again by themselves.\n\nQuit anyway?", s.retrying);
    }
    // An archive unpacking (AFTER-DOWNLOAD.md 3.8): stopped, its work folder removed, it comes back
    // paused at the next start. A download moving (section 9) the same: its temp copy removed.
    if (after_active(s) && !transfers_active(s) && s.change.empty()) {
        if (s.moving == 0) {
            return s.unpacking == 1 ? "An archive is still unpacking.\n\nStop it and quit?"
                                    : std::format("{} archives are still unpacking.\n\nStop them and quit?", s.unpacking);
        }
        if (s.unpacking == 0) {
            return s.moving == 1 ? "A download is still moving.\n\nStop it and quit?"
                                 : std::format("{} downloads are still moving.\n\nStop them and quit?", s.moving);
        }
        return std::format("{}.\n\nStop them and quit?", capitalized(after_words(s)));
    }
    if (after_active(s)) {
        const std::string others = transfers_active(s) && !s.change.empty()
                                       ? std::format("{}, {} is still going, and", transfers_words(s), mid_sentence(s.change))
                                   : transfers_active(s) ? std::format("{}, and", transfers_words(s))
                                                         : std::format("{} is still going, and", s.change);
        return std::format("{} {}.\n\nStop them and quit?", others, after_words(s));
    }
    if (transfers_active(s) && !s.change.empty()) {
        return std::format("{}, and {} is still going.\n\nStop them and quit?", transfers_words(s), mid_sentence(s.change));
    }
    if (transfers_active(s)) return "Downloads are still running or queued.\n\nCancel them and quit?";
    if (!s.change.empty()) return std::format("{} is still going.\n\nStop it and quit?", s.change);
    return {};
}

TrayNotice tray_notice(const TrayStatus& s) {
    constexpr std::string_view again = "Click the grab icon to open it again.";
    if (s.running + s.queued > 0 && !s.change.empty()) {
        return TrayNotice{.title = "grab is still downloading",
                          .text = std::format("The downloads and {} continue in the background, and grab closes when they "
                                              "finish. {}",
                                              mid_sentence(s.change), again)};
    }
    // Failed transfers waiting for their next try, none running or queued: said with what else goes on.
    if (s.retrying > 0 && s.running + s.queued == 0) {
        std::string also;
        if (after_active(s)) also += ", " + after_words(s);
        if (!s.change.empty()) also += std::format(", {} is still going", mid_sentence(s.change));
        return TrayNotice{.title = "grab waits to try again",
                          .text = std::format("{} tried again in the background{}, and grab closes when it is done. {}",
                                              s.retrying == 1 ? std::string("A failed download is")
                                                              : std::format("{} failed downloads are", s.retrying),
                                              also, again)};
    }
    if (after_active(s) && !transfers_active(s)) {
        return TrayNotice{.title = s.unpacking > 0 ? "grab is still unpacking" : "grab is still moving",
                          .text = std::format("{} in the background, and grab closes when it is done. {}",
                                              capitalized(after_words(s)), again)};
    }
    if (!s.change.empty()) {
        return TrayNotice{.title = "grab is still working",
                          .text = std::format("{} continues in the background, and grab closes when it ends. {}", s.change, again)};
    }
    return TrayNotice{.title = "grab is still downloading",
                      .text = std::format("The downloads continue in the background, and grab closes when they finish. {}", again)};
}

GuiState parse_gui_state(std::string_view json_text) {
    const auto doc = json::parse(json_text);
    return gui_state_from(doc ? &*doc : nullptr);
}

std::expected<std::optional<GuiState>, std::string> read_gui_state(const std::filesystem::path& p) {
    auto text = util::read_file_if_exists(p);
    if (!text) return util::fail(text.error());
    if (!*text) return std::nullopt;
    const auto doc = json::parse(**text);
    if (!doc) return util::fail(doc.error());
    if (doc->kind != json::Value::Kind::object) return util::fail("not grab's settings");
    return gui_state_from(&*doc);
}

std::string gui_state_to_json(const GuiState& state) {
    using json::Value;
    Value root = Value::make_object();
    if (state.window) {
        Value w = Value::make_object();
        w.set("x", Value::make_number(state.window->x));
        w.set("y", Value::make_number(state.window->y));
        w.set("width", Value::make_number(state.window->width));
        w.set("height", Value::make_number(state.window->height));
        w.set("maximized", Value::make_bool(state.window->maximized));
        root.set("window", std::move(w));
    }
    if (state.layout > 0) root.set("layout", Value::make_number(state.layout));
    root.set("lastRemote", Value::make_string(state.last_remote));
    Value dest = Value::make_object();
    for (const auto& [remote, path] : state.destinations) dest.set(remote, Value::make_string(path));
    root.set("destinations", std::move(dest));
    if (state.sort) root.set("sort", sort_to_json(*state.sort));
    if (state.split) root.set("split", Value::make_number(*state.split));
    if (state.downloads != DownloadsView{}) root.set("downloads", downloads_view_to_json(state.downloads));
    root.set("parallel", Value::make_number(state.parallel));
    root.set("verifyDownloads", Value::make_bool(state.verify_downloads));
    // Not the default only: a gui.json without it is Ask, as an older grab leaves it.
    if (state.upload_existing != "ask" && upload::parse_existing(state.upload_existing)) {
        root.set("uploadExisting", Value::make_string(state.upload_existing));
    }
    root.set("limitOn", Value::make_bool(state.limit_on));
    root.set("limitMiBps", Value::make_number(state.limit_mibps));
    root.set("speedSchedule", schedule::to_json(state.speed_schedule));
    if (state.limit_change) root.set("limitChange", override_to_json(*state.limit_change));
    // The upload limit's own keys: an older grab reads the ones above as the download limit, as it
    // wrote them.
    root.set("uploadLimitOn", Value::make_bool(state.upload_limit_on));
    root.set("uploadLimitMiBps", Value::make_number(state.upload_limit_mibps));
    if (state.upload_limit_change) root.set("uploadLimitChange", override_to_json(*state.upload_limit_change));
    Value timings = Value::make_object();
    for (const auto& [step, ms] : state.timings) timings.set(step, Value::make_number(ms));
    root.set("timings", std::move(timings));
    root.set("updateCheck", Value::make_bool(state.update_check));
    root.set("lastUpdateCheck", Value::make_number(static_cast<double>(state.last_update_check)));
    if (!state.latest_version.empty()) {
        root.set("latestVersion", Value::make_string(state.latest_version));
        root.set("latestPage", Value::make_string(state.latest_page));
    }
    // Not Auto only: a gui.json without it is Auto, as an older grab leaves it.
    if (state.theme != "auto" && is_theme(state.theme)) root.set("theme", Value::make_string(state.theme));
    // Not the default only, as the theme.
    if (state.auto_retry != auto_retry::Settings{}) {
        Value r = Value::make_object();
        r.set("on", Value::make_bool(state.auto_retry.on));
        r.set("times", Value::make_number(state.auto_retry.times));
        r.set("minutes", Value::make_number(state.auto_retry.minutes));
        root.set("autoRetry", std::move(r));
    }
    // Settings → Interface: not the defaults only, as the theme.
    if (state.browse_live) root.set("browseLive", Value::make_bool(true));
    if (state.date_format != "iso" && is_date_format(state.date_format)) {
        root.set("dateFormat", Value::make_string(state.date_format));
    }
    if (state.size_format != "iec" && is_size_format(state.size_format)) {
        root.set("sizeFormat", Value::make_string(state.size_format));
    }
    // Settings → Transfers → After download: not the defaults only, as the theme.
    if (state.unpack) root.set("unpack", Value::make_bool(true));
    if (const auto f = unpack::parse_fate(state.after_unpack); f && *f != unpack::Fate::keep) {
        root.set("afterUnpack", Value::make_string(state.after_unpack));
    }
    if (!state.keep_awake) root.set("keepAwake", Value::make_bool(false));
    return json::stringify(root);
}

bool move_before(std::vector<int>& ids, int id, int before) {
    if (id == before) return false;
    const auto from = std::ranges::find(ids, id);
    if (from == ids.end()) return false;
    if (before != 0 && std::ranges::find(ids, before) == ids.end()) return false;
    const std::vector<int> old = ids;
    ids.erase(from);
    const auto to = before == 0 ? ids.end() : std::ranges::find(ids, before);
    ids.insert(to, id);
    return ids != old;
}

namespace {

// A folder's saved file; nullopt without a path.
std::optional<SavedFile> file_from(const json::Value& f) {
    auto file_path = f.string_of("path");
    if (!file_path || file_path->empty()) return std::nullopt;
    SavedFile sf;
    sf.path = *file_path;
    if (const auto* s = f.find("size"); s != nullptr && s->kind == json::Value::Kind::number && s->number > 0) {
        sf.size = static_cast<std::uint64_t>(s->number);
    }
    sf.modtime = f.string_of("modtime").value_or("");
    const auto state = f.string_of("state").value_or("queued");
    sf.state = state == "paused" || state == "done" || state == "skipped" || state == "failed" ? state : "queued";
    for (auto [key, flag] : {std::pair{"fetched", &sf.fetched}, std::pair{"verified", &sf.verified}}) {
        const auto* b = f.find(key);
        *flag = b != nullptr && b->kind == json::Value::Kind::boolean && b->boolean;
    }
    sf.local = f.string_of("local").value_or("");
    if (sf.state == "failed") sf.error = f.string_of("error").value_or("");
    if (auto p = f.string_of("priority"); p == "high" || p == "low") sf.priority = *p;
    if (const auto* r = f.find("resend"); r != nullptr && r->kind == json::Value::Kind::boolean) sf.resend = r->boolean;
    // A file's own choice; Ask is none (it follows the upload's).
    if (const auto e = upload::parse_existing(f.string_of("choice").value_or("")); e && *e != upload::Existing::ask) {
        sf.choice = std::string(upload::name(*e));
    }
    return sf;
}

// A folder's files as text, after its other keys (queue_to_json): `item` is its JSON object without
// them, closed by the '}' that is replaced.
void append_files(std::string& item, const std::vector<SavedFile>& files) {
    item.pop_back(); // its '}'
    item += R"(,"files":[)";
    bool first = true;
    for (const auto& f : files) {
        if (!first) item += ',';
        first = false;
        item += R"({"path":)" + json::quote(f.path) + R"(,"size":)" + std::to_string(f.size) +
                R"(,"modtime":)" + json::quote(f.modtime) + R"(,"state":)" + json::quote(f.state);
        if (f.fetched) item += R"(,"fetched":true)";
        if (f.verified) item += R"(,"verified":true)";
        if (!f.local.empty()) item += R"(,"local":)" + json::quote(f.local);
        if (f.state == "failed" && !f.error.empty()) item += R"(,"error":)" + json::quote(f.error);
        if (f.priority == "high" || f.priority == "low") item += R"(,"priority":)" + json::quote(f.priority);
        if (f.resend) item += R"(,"resend":true)";
        if (!f.choice.empty()) item += R"(,"choice":)" + json::quote(f.choice);
        item += '}';
    }
    item += "]}";
}

std::vector<SavedDownload> queue_from(const json::Value* doc) {
    std::vector<SavedDownload> out;
    if (doc == nullptr || doc->kind != json::Value::Kind::array) return out;
    for (const auto& v : doc->items) {
        SavedDownload d;
        auto remote = v.string_of("remote");
        auto path = v.string_of("path");
        auto dest = v.string_of("dest");
        if (!remote || !path || !dest || remote->empty() || path->empty() || dest->empty()) continue;
        d.remote = *remote;
        d.path = *path;
        d.dest = *dest;
        d.mode = v.string_of("mode") == "folder" ? "folder" : "file";
        d.name = v.string_of("name").value_or(*path);
        if (auto p = v.string_of("priority"); p == "high" || p == "low") d.priority = *p;
        if (const auto* r = v.find("resume"); r != nullptr && r->kind == json::Value::Kind::boolean) d.resume = r->boolean;
        if (const auto* o = v.find("spaceOk"); o != nullptr && o->kind == json::Value::Kind::boolean) d.space_ok = o->boolean;
        if (auto e = v.string_of("existing"); e == "replace" || e == "both" || e == "skip") d.existing = *e;
        d.local_name = v.string_of("localName").value_or("");
        if (const auto* e = v.find("expanded"); e != nullptr && e->kind == json::Value::Kind::boolean) d.expanded = e->boolean;
        if (auto r = v.string_of("nameReplace"); r && local::replace_problem(*r).empty()) d.name_replace = *r;
        if (const auto* o = v.find("dirIsDest"); o != nullptr && o->kind == json::Value::Kind::boolean) {
            d.dir_is_dest = o->boolean && d.mode == "folder"; // a file lands in dest under its name anyway
        }
        d.rule = v.string_of("rule").value_or("");
        // Unpacking (since 0.31): each true/false only when it is one; a set only with its first part
        // and a state this grab knows.
        const auto flag_of = [](const json::Value& o, const char* key) {
            const auto* b = o.find(key);
            return b != nullptr && b->kind == json::Value::Kind::boolean && b->boolean;
        };
        d.unpack = flag_of(v, "unpack");
        d.done = flag_of(v, "done");
        // A folder's files have their own.
        d.fetched = flag_of(v, "fetched") && d.mode == "file";
        d.servers = flag_of(v, "servers") && d.mode == "file";
        d.verified = flag_of(v, "verified") && d.mode == "file";
        if (const auto* sets = v.find("unpackSets"); sets != nullptr && sets->kind == json::Value::Kind::array) {
            for (const auto& u : sets->items) {
                auto first = u.string_of("first");
                auto state = u.string_of("state");
                if (!first || first->empty() || !state || !unpack_rows::parse_saved(*state)) continue;
                auto answer = u.string_of("existing");
                if (answer != "replace" && answer != "both" && answer != "skip") answer.reset();
                auto archives = u.string_of("archives");
                if (archives != "kept" && archives != "gone") archives.reset();
                d.unpack_sets.push_back(SavedDownload::UnpackSet{.first = *first,
                                                                 .state = *state,
                                                                 .error = u.string_of("error").value_or(""),
                                                                 .existing = answer.value_or(""),
                                                                 .archives = archives.value_or(""),
                                                                 .asked = flag_of(u, "asked"),
                                                                 .resume = flag_of(u, "resume")});
            }
        }
        // When done (since 0.31): a choice or a state this grab knows, else none.
        d.open = flag_of(v, "open");
        d.show = flag_of(v, "show");
        d.move_to = v.string_of("moveTo").value_or("");
        if (auto after = v.string_of("after"); after == "waiting" || after == "paused") d.after = *after;
        if (auto answer = v.string_of("afterExisting"); answer == "replace" || answer == "both" || answer == "skip") {
            d.after_existing = *answer;
        }
        d.after_result = v.string_of("afterResult").value_or("");
        d.after_resume = flag_of(v, "afterResume");
        d.move_temp = v.string_of("moveTemp").value_or("");
        if (const auto* t = v.find("total"); t != nullptr && t->kind == json::Value::Kind::number && t->number > 0) {
            d.total = static_cast<std::uint64_t>(t->number);
        }
        if (const auto* files = v.find("files"); files != nullptr && files->kind == json::Value::Kind::array) {
            for (const auto& f : files->items) {
                if (auto sf = file_from(f)) d.files.push_back(std::move(*sf));
            }
        }
        out.push_back(std::move(d));
    }
    return out;
}

// A list of strings saved under `key`; others in it are left out.
std::vector<std::string> strings_of(const json::Value& v, std::string_view key) {
    std::vector<std::string> out;
    if (const auto* list = v.find(key); list != nullptr && list->kind == json::Value::Kind::array) {
        for (const auto& s : list->items) {
            if (s.kind == json::Value::Kind::string) out.push_back(s.str);
        }
    }
    return out;
}

json::Value strings_value(const std::vector<std::string>& list) {
    json::Value v = json::Value::make_array();
    for (const auto& s : list) v.push(json::Value::make_string(s));
    return v;
}

SavedUploads uploads_from(const json::Value& doc) {
    SavedUploads out;
    if (const auto* list = doc.find("uploads"); list != nullptr && list->kind == json::Value::Kind::array) {
        for (const auto& v : list->items) {
            SavedUpload u;
            auto server = v.string_of("server");
            auto source = v.string_of("source");
            auto path = v.string_of("path");
            if (!server || !source || !path || server->empty() || source->empty() || path->empty()) continue;
            u.server = *server;
            u.source = *source;
            u.path = *path;
            u.kind = v.string_of("kind") == "folder" ? "folder" : "file";
            u.into = v.string_of("into").value_or("");
            u.name = v.string_of("name").value_or(*path);
            if (const auto* p = v.find("pos"); p != nullptr && p->kind == json::Value::Kind::number && p->number >= 0) {
                u.pos = static_cast<std::size_t>(p->number);
            }
            if (const auto* t = v.find("total"); t != nullptr && t->kind == json::Value::Kind::number && t->number > 0) {
                u.total = static_cast<std::uint64_t>(t->number);
            }
            if (auto p = v.string_of("priority"); p == "high" || p == "low") u.priority = *p;
            u.existing = v.string_of("existing").value_or("");
            if (const auto* r = v.find("resume"); r != nullptr && r->kind == json::Value::Kind::boolean) u.resume = r->boolean;
            if (const auto* e = v.find("expanded"); e != nullptr && e->kind == json::Value::Kind::boolean) u.expanded = e->boolean;
            if (const auto* files = v.find("files"); files != nullptr && files->kind == json::Value::Kind::array) {
                for (const auto& f : files->items) {
                    if (auto sf = file_from(f)) u.files.push_back(std::move(*sf));
                }
            }
            u.folders = strings_of(v, "folders");
            u.made = strings_of(v, "made");
            u.temps = strings_of(v, "temps");
            if (const auto* r = v.find("resend"); r != nullptr && r->kind == json::Value::Kind::boolean) u.resend = r->boolean;
            out.uploads.push_back(std::move(u));
        }
    }
    if (const auto* list = doc.find("leftovers"); list != nullptr && list->kind == json::Value::Kind::array) {
        for (const auto& v : list->items) {
            auto server = v.string_of("server");
            auto kind = v.string_of("kind");
            auto path = v.string_of("path");
            if (!server || !path || server->empty() || path->empty()) continue;
            if (kind != "temp" && kind != "partial" && kind != "folder") continue;
            out.leftovers.push_back(SavedLeftover{.server = *server, .kind = *kind, .path = *path});
        }
    }
    if (const auto* list = doc.find("changed"); list != nullptr && list->kind == json::Value::Kind::array) {
        for (const auto& v : list->items) {
            auto server = v.string_of("server");
            auto path = v.string_of("path");
            const auto* ended = v.find("ended");
            if (!server || !path || server->empty() || ended == nullptr || ended->kind != json::Value::Kind::number) continue;
            const auto* below = v.find("below");
            out.changed.push_back(SavedChanged{.server = *server,
                                               .path = *path,
                                               .below = below != nullptr && below->kind == json::Value::Kind::boolean && below->boolean,
                                               .ended = static_cast<std::int64_t>(ended->number)});
        }
    }
    return out;
}

} // namespace

SavedUploads parse_uploads(std::string_view json_text) {
    const auto doc = json::parse(json_text);
    if (!doc || doc->kind != json::Value::Kind::object) return {};
    return uploads_from(*doc);
}

std::expected<std::optional<SavedUploads>, std::string> read_uploads(const std::filesystem::path& p) {
    auto text = util::read_file_if_exists(p);
    if (!text) return util::fail(text.error());
    if (!*text) return std::nullopt;
    const auto doc = json::parse(**text);
    if (!doc) return util::fail(doc.error());
    if (doc->kind != json::Value::Kind::object) return util::fail("not saved uploads");
    // A newer grab's: never read as this one's, nor replaced by its save.
    if (const auto* v = doc->find("version"); v == nullptr || v->kind != json::Value::Kind::number ||
                                              v->number != uploads_version) {
        return util::fail("saved by another version of grab");
    }
    return uploads_from(*doc);
}

std::string uploads_to_json(const SavedUploads& u) {
    using json::Value;
    std::string out = std::format(R"({{"version":{},"uploads":[)", uploads_version);
    for (std::size_t k = 0; k < u.uploads.size(); ++k) {
        const auto& s = u.uploads[k];
        Value v = Value::make_object();
        v.set("pos", Value::make_number(static_cast<double>(s.pos)));
        v.set("server", Value::make_string(s.server));
        v.set("kind", Value::make_string(s.kind));
        v.set("source", Value::make_string(s.source));
        v.set("into", Value::make_string(s.into));
        v.set("path", Value::make_string(s.path));
        v.set("name", Value::make_string(s.name));
        v.set("total", Value::make_number(static_cast<double>(s.total)));
        v.set("priority", Value::make_string(s.priority));
        if (!s.existing.empty()) v.set("existing", Value::make_string(s.existing));
        if (s.resume) v.set("resume", Value::make_bool(true));
        if (s.expanded) v.set("expanded", Value::make_bool(*s.expanded));
        if (!s.folders.empty()) v.set("folders", strings_value(s.folders));
        if (!s.made.empty()) v.set("made", strings_value(s.made));
        if (!s.temps.empty()) v.set("temps", strings_value(s.temps));
        if (s.resend) v.set("resend", Value::make_bool(true));
        if (k > 0) out += ',';
        std::string item = json::stringify(v);
        if (!s.files.empty()) append_files(item, s.files);
        out += item;
    }
    out += R"(],"leftovers":[)";
    for (std::size_t k = 0; k < u.leftovers.size(); ++k) {
        const auto& l = u.leftovers[k];
        Value v = Value::make_object();
        v.set("server", Value::make_string(l.server));
        v.set("kind", Value::make_string(l.kind));
        v.set("path", Value::make_string(l.path));
        if (k > 0) out += ',';
        out += json::stringify(v);
    }
    out += ']';
    if (!u.changed.empty()) {
        out += R"(,"changed":[)";
        for (std::size_t k = 0; k < u.changed.size(); ++k) {
            const auto& c = u.changed[k];
            Value v = Value::make_object();
            v.set("server", Value::make_string(c.server));
            v.set("path", Value::make_string(c.path));
            if (c.below) v.set("below", Value::make_bool(true));
            v.set("ended", Value::make_number(static_cast<double>(c.ended)));
            if (k > 0) out += ',';
            out += json::stringify(v);
        }
        out += ']';
    }
    out += '}';
    return out;
}

std::vector<std::pair<bool, std::size_t>> combined_order(std::size_t downloads, const std::vector<SavedUpload>& uploads) {
    std::vector<std::size_t> by_pos(uploads.size());
    for (std::size_t k = 0; k < by_pos.size(); ++k) by_pos[k] = k;
    std::ranges::stable_sort(by_pos, {}, [&](std::size_t k) { return uploads[k].pos; });
    std::vector<std::pair<bool, std::size_t>> out;
    out.reserve(downloads + uploads.size());
    std::size_t next = 0; // the next download
    for (const std::size_t k : by_pos) {
        while (out.size() < uploads[k].pos && next < downloads) out.emplace_back(false, next++);
        out.emplace_back(true, k);
    }
    while (next < downloads) out.emplace_back(false, next++);
    return out;
}

std::vector<SavedDownload> parse_queue(std::string_view json_text) {
    const auto doc = json::parse(json_text);
    return queue_from(doc ? &*doc : nullptr);
}

std::expected<std::optional<std::vector<SavedDownload>>, std::string> read_queue(const std::filesystem::path& p) {
    auto text = util::read_file_if_exists(p);
    if (!text) return util::fail(text.error());
    if (!*text) return std::nullopt;
    const auto doc = json::parse(**text);
    if (!doc) return util::fail(doc.error());
    if (doc->kind != json::Value::Kind::array) return util::fail("not a saved queue");
    return queue_from(&*doc);
}

std::string queue_to_json(const std::vector<SavedDownload>& items) {
    using json::Value;
    Value list = Value::make_array();
    for (const auto& d : items) {
        Value v = Value::make_object();
        v.set("remote", Value::make_string(d.remote));
        v.set("mode", Value::make_string(d.mode));
        v.set("path", Value::make_string(d.path));
        v.set("name", Value::make_string(d.name));
        v.set("dest", Value::make_string(d.dest));
        v.set("total", Value::make_number(static_cast<double>(d.total)));
        v.set("priority", Value::make_string(d.priority));
        if (d.resume) v.set("resume", Value::make_bool(true));
        if (d.space_ok) v.set("spaceOk", Value::make_bool(true));
        if (!d.existing.empty()) v.set("existing", Value::make_string(d.existing));
        if (!d.local_name.empty()) v.set("localName", Value::make_string(d.local_name));
        if (d.expanded) v.set("expanded", Value::make_bool(*d.expanded));
        if (!d.name_replace.empty()) v.set("nameReplace", Value::make_string(d.name_replace));
        if (d.dir_is_dest) v.set("dirIsDest", Value::make_bool(true));
        if (!d.rule.empty()) v.set("rule", Value::make_string(d.rule));
        if (d.unpack) v.set("unpack", Value::make_bool(true));
        if (d.fetched && d.mode == "file") v.set("fetched", Value::make_bool(true));
        if (d.servers && d.mode == "file") v.set("servers", Value::make_bool(true));
        if (d.verified && d.mode == "file") v.set("verified", Value::make_bool(true));
        if (d.done) v.set("done", Value::make_bool(true));
        if (!d.unpack_sets.empty()) {
            Value sets = Value::make_array();
            for (const auto& u : d.unpack_sets) {
                Value e = Value::make_object();
                e.set("first", Value::make_string(u.first));
                e.set("state", Value::make_string(u.state));
                if (!u.error.empty()) e.set("error", Value::make_string(u.error));
                if (!u.existing.empty()) e.set("existing", Value::make_string(u.existing));
                if (!u.archives.empty()) e.set("archives", Value::make_string(u.archives));
                if (u.asked) e.set("asked", Value::make_bool(true));
                if (u.resume) e.set("resume", Value::make_bool(true));
                sets.push(std::move(e));
            }
            v.set("unpackSets", std::move(sets));
        }
        if (d.open) v.set("open", Value::make_bool(true));
        if (d.show) v.set("show", Value::make_bool(true));
        if (!d.move_to.empty()) v.set("moveTo", Value::make_string(d.move_to));
        if (!d.after.empty()) v.set("after", Value::make_string(d.after));
        if (!d.after_existing.empty()) v.set("afterExisting", Value::make_string(d.after_existing));
        if (!d.after_result.empty()) v.set("afterResult", Value::make_string(d.after_result));
        if (d.after_resume) v.set("afterResume", Value::make_bool(true));
        if (!d.move_temp.empty()) v.set("moveTemp", Value::make_string(d.move_temp));
        list.push(std::move(v));
    }
    // A folder's files are written straight as text, after its other keys: a 177,000-file folder
    // as JSON values would take far more memory and time than its text.
    std::string out = "[";
    for (std::size_t k = 0; k < items.size(); ++k) {
        if (k > 0) out += ',';
        std::string item = json::stringify(list.items[k]);
        if (!items[k].files.empty()) append_files(item, items[k].files);
        out += item;
    }
    out += ']';
    return out;
}

std::filesystem::path learned_limits_path(const std::filesystem::path& grab_conf) {
    return state_dir(grab_conf) / "limits.json";
}

namespace {

// limits.json's keys for the find checks and the limits' details; a server's limit can't take
// either (a number there, and server names have no spaces).
constexpr std::string_view find_checks_key = "find checks";
constexpr std::string_view details_key = "limit details";

// What limits.json holds: the learned limits by server (each with its details, or adopted) and
// the find checks by login.
struct Learned {
    std::map<std::string, budget::Learned> limits;
    std::map<std::string, SavedFindCheck, std::less<>> find_checks;
};

// gui.json's old numbers (grab 0.17 and older), adopted as a plain number of limits.json is.
std::map<std::string, budget::Learned> adopted(const std::map<std::string, int>& numbers) {
    std::map<std::string, budget::Learned> out;
    for (const auto& [server, n] : numbers) {
        out[server] = budget::Learned{.limit = n,
                                      .adopted = true,
                                      .under = {},
                                      .since = 0,
                                      .full = 0,
                                      .probe_after = 0,
                                      .probe_every = 0};
    }
    return out;
}

// One server's details into `l`; false when any is missing or damaged (the number is then adopted).
bool read_details(const json::Value& d, budget::Learned& l) {
    if (d.kind != json::Value::Kind::object) return false;
    auto whole = [&](std::string_view key, double lo, double hi) -> std::optional<std::int64_t> {
        const auto* v = d.find(key);
        if (v == nullptr || v->kind != json::Value::Kind::number || v->number < lo || v->number > hi ||
            v->number != std::floor(v->number)) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(v->number);
    };
    constexpr double most = 9'007'199'254'740'991.0; // what a JSON number holds exactly
    const auto under = whole("under", 1, 1000);
    auto route = d.string_of("route");
    const auto since = whole("since", 0, most);
    const auto full = whole("full", 0, most);
    const auto probe_after = whole("probe_after", 0, most);
    const auto probe_every = whole("probe_every", 0, most);
    if (!under || !route || route->empty() || !since || !full || !probe_after || !probe_every) return false;
    l.adopted = false;
    l.under = budget::Under{.ceiling = static_cast<int>(*under), .route = std::move(*route)};
    l.since = *since;
    l.full = *full;
    l.probe_after = *probe_after;
    l.probe_every = *probe_every;
    return true;
}

// The file as it is; nullopt when there is no file. A damaged one counts as empty: these are
// only hints, learned again (a limit from the next refusal, a find check by asking).
std::optional<Learned> read_learned(const std::filesystem::path& file) {
    auto text = util::read_file_if_exists(file);
    if (text && !*text) return std::nullopt;
    Learned out;
    if (!text) return out;
    auto doc = json::parse(**text);
    if (!doc || doc->kind != json::Value::Kind::object) return out;
    for (std::size_t i = 0; i < doc->keys.size(); ++i) {
        const auto& v = doc->items[i];
        if (v.kind == json::Value::Kind::number && v.number >= 1 && v.number <= 1000 && doc->keys[i] != find_checks_key &&
            doc->keys[i] != details_key) {
            out.limits[doc->keys[i]] = budget::Learned{.limit = static_cast<int>(v.number),
                                                       .adopted = true,
                                                       .under = {},
                                                       .since = 0,
                                                       .full = 0,
                                                       .probe_after = 0,
                                                       .probe_every = 0};
        }
    }
    // Details only beside a number: alone they say nothing grab can use.
    if (const auto* details = doc->find(details_key); details && details->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < details->keys.size(); ++i) {
            const auto it = out.limits.find(details->keys[i]);
            if (it == out.limits.end()) continue;
            budget::Learned l = it->second;
            if (read_details(details->items[i], l)) it->second = std::move(l);
        }
    }
    if (const auto* checks = doc->find(find_checks_key); checks && checks->kind == json::Value::Kind::object) {
        for (std::size_t i = 0; i < checks->keys.size(); ++i) {
            const auto& c = checks->items[i];
            const auto* works = c.find("works");
            const auto* checked = c.find("checked");
            auto answer = c.string_of("answer");
            if (works == nullptr || works->kind != json::Value::Kind::boolean || checked == nullptr ||
                checked->kind != json::Value::Kind::number || !answer) {
                continue;
            }
            out.find_checks[checks->keys[i]] = SavedFindCheck{
                .works = works->boolean, .answer = std::move(*answer), .checked = static_cast<std::int64_t>(checked->number)};
        }
    }
    return out;
}

std::expected<void, std::string> write_learned(const std::filesystem::path& file, const Learned& learned) {
    json::Value v = json::Value::make_object();
    json::Value details = json::Value::make_object();
    for (const auto& [name, l] : learned.limits) {
        if (name == find_checks_key || name == details_key) continue;
        v.set(name, json::Value::make_number(l.limit));
        if (l.adopted) continue;
        json::Value d = json::Value::make_object();
        d.set("under", json::Value::make_number(l.under.ceiling));
        d.set("route", json::Value::make_string(l.under.route));
        d.set("since", json::Value::make_number(static_cast<double>(l.since)));
        d.set("full", json::Value::make_number(static_cast<double>(l.full)));
        d.set("probe_after", json::Value::make_number(static_cast<double>(l.probe_after)));
        d.set("probe_every", json::Value::make_number(static_cast<double>(l.probe_every)));
        details.set(name, std::move(d));
    }
    if (!learned.find_checks.empty()) {
        json::Value checks = json::Value::make_object();
        for (const auto& [login, c] : learned.find_checks) {
            json::Value one = json::Value::make_object();
            one.set("works", json::Value::make_bool(c.works));
            one.set("answer", json::Value::make_string(c.answer));
            one.set("checked", json::Value::make_number(static_cast<double>(c.checked)));
            checks.set(login, std::move(one));
        }
        v.set(std::string(find_checks_key), std::move(checks));
    }
    if (!details.keys.empty()) v.set(std::string(details_key), std::move(details));
    return util::write_file_atomic(file, json::stringify(v));
}

} // namespace

std::map<std::string, int> load_learned_limits(const std::filesystem::path& file,
                                               const std::map<std::string, int>& before) {
    auto learned = read_learned(file);
    if (!learned) return before;
    std::map<std::string, int> out;
    for (const auto& [server, l] : learned->limits) out[server] = l.limit;
    return out;
}

std::expected<void, std::string> save_learned_limit(const std::filesystem::path& file, const std::string& server,
                                                    std::optional<int> limit, const std::map<std::string, int>& before) {
    auto lock = lock_settings();
    if (!lock) return util::fail(lock.error());
    auto learned = read_learned(file).value_or(Learned{.limits = adopted(before), .find_checks = {}});
    if (limit) learned.limits.insert_or_assign(server, adopted({{server, *limit}}).at(server));
    else learned.limits.erase(server);
    return write_learned(file, learned);
}

std::map<std::string, budget::Learned> load_limit_entries(const std::filesystem::path& file,
                                                          const std::map<std::string, int>& before) {
    auto learned = read_learned(file);
    return learned ? std::move(learned->limits) : adopted(before);
}

std::optional<budget::Learned> load_limit_entry(const std::filesystem::path& file, const std::string& server,
                                                const std::map<std::string, int>& before) {
    auto all = load_limit_entries(file, before);
    const auto it = all.find(server);
    if (it == all.end()) return std::nullopt;
    return std::move(it->second);
}

std::expected<std::optional<budget::Learned>, std::string> change_limit_entry(const std::filesystem::path& file,
                                                                              const std::string& server,
                                                                              const LimitChange& change,
                                                                              const std::map<std::string, int>& before) {
    auto lock = lock_settings();
    if (!lock) return util::fail(lock.error());
    auto learned = read_learned(file).value_or(Learned{.limits = adopted(before), .find_checks = {}});
    std::optional<budget::Learned> was;
    if (const auto it = learned.limits.find(server); it != learned.limits.end()) was = it->second;
    auto now = change(was);
    if (now == was) return now; // nothing to write
    if (now) learned.limits.insert_or_assign(server, *now);
    else learned.limits.erase(server);
    if (auto written = write_learned(file, learned); !written) return util::fail(written.error());
    return now;
}

std::optional<SavedFindCheck> load_find_check(const std::filesystem::path& file, std::string_view login) {
    auto learned = read_learned(file);
    if (!learned) return std::nullopt;
    const auto it = learned->find_checks.find(login);
    if (it == learned->find_checks.end()) return std::nullopt;
    return std::move(it->second);
}

std::expected<void, std::string> save_find_check(const std::filesystem::path& file, std::string_view login,
                                                 const std::optional<SavedFindCheck>& check, std::int64_t drop_before,
                                                 const std::map<std::string, int>& before) {
    auto lock = lock_settings();
    if (!lock) return util::fail(lock.error());
    auto learned = read_learned(file).value_or(Learned{.limits = adopted(before), .find_checks = {}});
    auto changed = std::erase_if(learned.find_checks, [&](const auto& kept) { return kept.second.checked < drop_before; });
    if (check) {
        learned.find_checks.insert_or_assign(std::string(login), *check);
        ++changed;
    } else if (const auto it = learned.find_checks.find(login); it != learned.find_checks.end()) {
        learned.find_checks.erase(it);
        ++changed;
    }
    if (changed == 0) return {}; // nothing to drop
    return write_learned(file, learned);
}

std::expected<void, std::string> save_gui_state(const std::filesystem::path& p, const GuiState& state) {
    return util::write_file_atomic(p, gui_state_to_json(state));
}

} // namespace grab
