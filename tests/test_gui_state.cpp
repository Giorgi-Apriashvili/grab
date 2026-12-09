#include "auto_retry.hpp"
#include "conn_budget.hpp"
#include "gui_state.hpp"
#include "json.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace grab;

TEST_CASE("gui state round-trips through JSON and a file") {
    GuiState s;
    s.window = WindowPlacement{-8, 20, 1280, 800, true};
    s.last_remote = "hetzner";
    s.sort = SortOrder{"modified", "desc"};
    s.destinations = {{"hetzner", "E:\\TV"}, {"arch_guest", "D:\\Box \"quoted\""}};
    s.parallel = 6;
    s.timings = {{"lsjson:Box.Guest", 2300}, {"update", 900}};
    s.limit_on = true;
    s.limit_mibps = 2.5;
    s.speed_schedule = {{0x1F, 18 * 60, 0, 5, 1.5}, {0x60, 22 * 60, 6 * 60, 2.5, std::nullopt},
                        {0x40, 6 * 60, 8 * 60, std::nullopt, 3}};
    s.limit_change = schedule::Override{{false, 5}, 5, 1760003600};
    s.upload_limit_on = true;
    s.upload_limit_mibps = 4;
    s.upload_limit_change = schedule::Override{{true, 0.5}, 1.5, 1760003700};
    s.verify_downloads = true;
    s.upload_existing = "newer";
    s.update_check = false;
    s.last_update_check = 1760000000;
    s.latest_version = "0.7.0";
    s.latest_page = "https://github.com/Giorgi-Apriashvili/grab/releases/tag/v0.7.0";
    s.layout = 2;
    s.split = 0.3125;
    s.downloads.sort = SortOrder{"progress", "desc"};
    s.downloads.widths = {{"name", 320}, {"status", 200}};
    s.theme = "dark";
    s.browse_live = true;
    s.date_format = "windows";
    s.size_format = "si";

    CHECK(parse_gui_state(gui_state_to_json(s)) == s);
    CHECK(parse_gui_state("{}").update_check); // on unless switched off
    CHECK_FALSE(parse_gui_state("{}").verify_downloads); // off unless switched on
    // Files already on the server: Ask unless a choice was saved (Settings → Uploads, or a
    // question's "Always do this"), each of the six choices kept; Ask is not written, so the file
    // an older grab saves (which drops the key) says the same.
    CHECK(parse_gui_state("{}").upload_existing == "ask");
    for (const char* choice : {"replace", "different", "newer", "skip", "both"}) {
        GuiState c;
        c.upload_existing = choice;
        CHECK(parse_gui_state(gui_state_to_json(c)).upload_existing == choice);
    }
    CHECK(gui_state_to_json(GuiState{}).find("uploadExisting") == std::string::npos);
    CHECK(parse_gui_state(R"({"uploadExisting":"overwrite"})").upload_existing == "ask");
    CHECK(parse_gui_state(R"({"uploadExisting":7})").upload_existing == "ask");

    const auto file = std::filesystem::temp_directory_path() / "grab_test_gui" / "gui.json";
    std::filesystem::remove_all(file.parent_path());
    CHECK(save_gui_state(file, s)); // creates the folder
    const auto back = read_gui_state(file);
    REQUIRE(back.has_value());
    CHECK(*back == std::optional<GuiState>(s));
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("broken or partial gui state falls back to defaults field by field") {
    CHECK(parse_gui_state("") == GuiState{});
    CHECK(parse_gui_state("not json") == GuiState{});
    CHECK(parse_gui_state("[1,2]") == GuiState{});

    const auto partial = parse_gui_state(
        R"({"window":{"x":1,"y":2,"width":0,"height":5},"mode":"sideways","lastRemote":"box",)"
        R"("destinations":{"box":"C:\\x","bad":7,"empty":""}})");
    CHECK_FALSE(partial.window.has_value()); // zero width is not a usable placement
    CHECK(partial.last_remote == "box");
    CHECK(partial.destinations == std::map<std::string, std::string>{{"box", "C:\\x"}});

    const auto missing = read_gui_state(std::filesystem::temp_directory_path() / "grab-test-missing" / "gui.json");
    CHECK((missing.has_value() && !missing->has_value())); // none: the defaults, nothing to say

    // Parallel downloads stay within 1..8; nonsense limits are dropped.
    CHECK(parse_gui_state(R"({"limitMiBps":0})").limit_mibps == 5.0); // out of range: default
    CHECK_FALSE(parse_gui_state(R"({"limitOn":"yes"})").limit_on);
    CHECK(parse_gui_state(R"({"parallel":0})").parallel == 1);
    CHECK(parse_gui_state(R"({"parallel":99})").parallel == 8);
    CHECK(parse_gui_state(R"({})").parallel == 4);
    CHECK(parse_gui_state(R"({"serverLimits":{"a":3,"b":0,"c":"x"}})").server_limits ==
          std::map<std::string, int>{{"a", 3}});
    CHECK(parse_gui_state(R"({"timings":{"a":1500,"b":0,"c":"x","d":99999999}})").timings ==
          std::map<std::string, int>{{"a", 1500}});
    // rclone serve's start timings (before phase 6) go; Play's warm part stays.
    CHECK(parse_gui_state(R"({"timings":{"serve:Main":2100,"warm:Main":3000,"lsjson:serve":900}})").timings ==
          std::map<std::string, int>{{"lsjson:serve", 900}, {"warm:Main", 3000}});

    // The speed schedule keeps its valid rules; a broken change of the limit is dropped.
    CHECK(parse_gui_state(R"({"speedSchedule":[{"days":["sat"],"from":"10:00","to":"12:00","mibps":8},{"days":[]}]})")
              .speed_schedule == std::vector<schedule::Rule>{{0x20, 10 * 60, 12 * 60, 8, std::nullopt}});
    CHECK(parse_gui_state(R"({"speedSchedule":"weekends"})").speed_schedule.empty());
    CHECK(parse_gui_state(R"({"limitChange":{"on":false,"mibps":5,"scheduled":5,"until":1760003600}})").limit_change);
    CHECK_FALSE(parse_gui_state(R"({"limitChange":{"on":false,"mibps":5,"scheduled":0,"until":1760003600}})").limit_change);
    CHECK_FALSE(parse_gui_state(R"({"limitChange":{"on":false,"mibps":5,"scheduled":5}})").limit_change);
    CHECK_FALSE(parse_gui_state(R"({"limitChange":{"on":false,"mibps":5,"scheduled":5,"until":1e300}})").limit_change);
    // The upload limit's keys the same way.
    CHECK(parse_gui_state(R"({"uploadLimitMiBps":0})").upload_limit_mibps == 5.0);
    CHECK(parse_gui_state(R"({"uploadLimitMiBps":12.5})").upload_limit_mibps == 12.5);
    CHECK_FALSE(parse_gui_state(R"({"uploadLimitOn":1})").upload_limit_on);
    CHECK(parse_gui_state(R"({"uploadLimitChange":{"on":true,"mibps":2,"scheduled":1,"until":1760003600}})")
              .upload_limit_change);
    CHECK_FALSE(parse_gui_state(R"({"uploadLimitChange":{"on":true,"mibps":2,"until":1760003600}})").upload_limit_change);
}

TEST_CASE("gui state: the two speed limits, with grab 0.23's gui.json and for it") {
    // A gui.json as grab 0.23 saved it: the download limit, its change during the schedule and
    // rules of download speeds only. All of it reads as it was; the upload limit is off at 5 MiB/s.
    const auto old = parse_gui_state(
        R"({"limitOn":true,"limitMiBps":12,"speedSchedule":[{"days":["mon","tue","wed","thu","fri"],"from":"18:00",)"
        R"("to":"00:00","mibps":5},{"days":["sat"],"from":"10:00","to":"12:00","mibps":8}],)"
        R"("limitChange":{"on":false,"mibps":12,"scheduled":5,"until":1760003600},"parallel":4})");
    CHECK(old.limit_on);
    CHECK(old.limit_mibps == 12);
    CHECK(old.limit_change == schedule::Override{{false, 12}, 5, 1760003600});
    CHECK(old.speed_schedule == std::vector<schedule::Rule>{{0x1F, 18 * 60, 0, 5, std::nullopt},
                                                            {0x20, 10 * 60, 12 * 60, 8, std::nullopt}});
    CHECK_FALSE(old.upload_limit_on);
    CHECK(old.upload_limit_mibps == 5.0);
    CHECK_FALSE(old.upload_limit_change);
    CHECK(parse_gui_state(gui_state_to_json(old)) == old);

    // Saved by this grab: the download limit's keys as grab 0.23 reads them (unchanged), the upload
    // limit's beside them; each read back on its own.
    GuiState both;
    both.limit_on = true;
    both.limit_mibps = 12;
    both.upload_limit_on = true;
    both.upload_limit_mibps = 4;
    both.upload_limit_change = schedule::Override{{false, 4}, 2, 1760003600};
    const auto text = gui_state_to_json(both);
    for (const char* key :
         {R"("limitOn":true)", R"("limitMiBps":12)", R"("uploadLimitOn":true)", R"("uploadLimitMiBps":4)",
          R"("uploadLimitChange":{"on":false,"mibps":4,"scheduled":2,"until":1760003600})"}) {
        CAPTURE(key);
        CHECK(text.find(key) != std::string::npos);
    }
    CHECK(text.find(R"("limitChange")") == std::string::npos); // no change of the download limit
    const auto back = parse_gui_state(text);
    CHECK(back == both);
    // An older grab saving it drops the upload keys: the upload limit is off again, the download
    // limit as it was.
    const auto dropped = parse_gui_state(R"({"limitOn":true,"limitMiBps":12})");
    CHECK(dropped.limit_on);
    CHECK(dropped.limit_mibps == 12);
    CHECK_FALSE(dropped.upload_limit_on);
}

TEST_CASE("auto-retry's settings: kept when not the default, brought into range, anything else the default") {
    CHECK(parse_gui_state("{}").auto_retry == auto_retry::Settings{});
    CHECK_FALSE(GuiState{}.auto_retry.on); // off by default
    CHECK(gui_state_to_json(GuiState{}).find("\"autoRetry\"") == std::string::npos); // the default isn't written
    GuiState s;
    s.auto_retry = auto_retry::Settings{.on = true, .times = 4, .minutes = 2};
    const auto text = gui_state_to_json(s);
    CHECK(text.find(R"("autoRetry":{"on":true,"times":4,"minutes":2})") != std::string::npos);
    CHECK(parse_gui_state(text).auto_retry == s.auto_retry);
    // Out of range: into it (never under a minute apart); of another kind: ignored.
    CHECK(parse_gui_state(R"({"autoRetry":{"on":true,"times":99,"minutes":0}})").auto_retry ==
          auto_retry::Settings{.on = true, .times = auto_retry::max_times, .minutes = auto_retry::min_minutes});
    CHECK(parse_gui_state(R"({"autoRetry":{"on":"yes","times":"3"}})").auto_retry == auto_retry::Settings{});
    CHECK(parse_gui_state(R"({"autoRetry":true})").auto_retry == auto_retry::Settings{});
}

TEST_CASE("the window's Appearance: Light and Dark are kept, Auto is not written, anything else is Auto") {
    // Auto unless chosen; Light and Dark round-trip. Auto is not written, so the gui.json an older
    // grab saves (which drops the key) says the same, and that grab follows Windows as it did.
    CHECK(parse_gui_state("{}").theme == "auto");
    CHECK(GuiState{}.theme == "auto");
    for (const char* theme : {"light", "dark"}) {
        CAPTURE(theme);
        GuiState s;
        s.theme = theme;
        const auto text = gui_state_to_json(s);
        CHECK(text.find(std::string(R"("theme":")") + theme + "\"") != std::string::npos);
        CHECK(parse_gui_state(text).theme == theme);
    }
    CHECK(gui_state_to_json(GuiState{}).find("\"theme\"") == std::string::npos);
    GuiState odd;
    odd.theme = "sepia"; // never set so, but never written either
    CHECK(gui_state_to_json(odd).find("\"theme\"") == std::string::npos);
    // Missing, a later grab's word, the wrong case or not a string: Auto.
    for (const char* text : {R"({"theme":"auto"})", R"({"theme":"sepia"})", R"({"theme":"Dark"})", R"({"theme":""})",
                             R"({"theme":1})", R"({"theme":null})", R"({"theme":{"mode":"dark"}})"}) {
        CAPTURE(text);
        CHECK(parse_gui_state(text).theme == "auto");
    }
    CHECK(parse_gui_state(R"({"theme":"light","parallel":6})").theme == "light");

    CHECK(is_theme("auto"));
    CHECK(is_theme("light"));
    CHECK(is_theme("dark"));
    CHECK_FALSE(is_theme(""));
    CHECK_FALSE(is_theme("Auto"));
    CHECK_FALSE(is_theme("system"));
}

TEST_CASE("Settings → Interface: folders listed live and the formats are kept when not the default, anything else the default") {
    // Off, ISO and KiB unless chosen; the defaults aren't written, so the gui.json an older grab
    // saves (which drops the keys) says the same.
    const GuiState none = parse_gui_state("{}");
    CHECK_FALSE(none.browse_live);
    CHECK(none.date_format == "iso");
    CHECK(none.size_format == "iec");
    CHECK(none == GuiState{});
    const auto plain = gui_state_to_json(GuiState{});
    for (const char* key : {"\"browseLive\"", "\"dateFormat\"", "\"sizeFormat\""}) {
        CAPTURE(key);
        CHECK(plain.find(key) == std::string::npos);
    }
    GuiState s;
    s.browse_live = true;
    s.date_format = "windows";
    s.size_format = "explorer";
    const auto text = gui_state_to_json(s);
    CHECK(text.find(R"("browseLive":true)") != std::string::npos);
    CHECK(text.find(R"("dateFormat":"windows")") != std::string::npos);
    CHECK(text.find(R"("sizeFormat":"explorer")") != std::string::npos);
    CHECK(parse_gui_state(text) == s);
    s.size_format = "si";
    CHECK(parse_gui_state(gui_state_to_json(s)).size_format == "si");
    // Never set so, but never written either.
    GuiState odd;
    odd.date_format = "rfc";
    odd.size_format = "bytes";
    CHECK(gui_state_to_json(odd).find("Format") == std::string::npos);
    // Missing, a later grab's word, the wrong case or kind: the default, each on its own.
    for (const char* bad : {R"({"browseLive":"yes"})", R"({"browseLive":1})", R"({"browseLive":null})",
                            R"({"dateFormat":"Windows"})", R"({"dateFormat":"locale"})", R"({"dateFormat":1})",
                            R"({"sizeFormat":"kib"})", R"({"sizeFormat":"KB"})", R"({"sizeFormat":["si"]})"}) {
        CAPTURE(bad);
        const auto g = parse_gui_state(bad);
        CHECK_FALSE(g.browse_live);
        CHECK(g.date_format == "iso");
        CHECK(g.size_format == "iec");
    }
    const auto mixed = parse_gui_state(R"({"browseLive":true,"dateFormat":"days","sizeFormat":"si"})");
    CHECK(mixed.browse_live);
    CHECK(mixed.date_format == "iso");
    CHECK(mixed.size_format == "si");

    CHECK(is_date_format("iso"));
    CHECK(is_date_format("windows"));
    CHECK_FALSE(is_date_format(""));
    CHECK_FALSE(is_date_format("ISO"));
    CHECK(is_size_format("iec"));
    CHECK(is_size_format("explorer"));
    CHECK(is_size_format("si"));
    CHECK_FALSE(is_size_format("kB"));
    // The styles the host's own texts take in the window (util::format_size, util::local_date).
    CHECK(size_style_of("iec") == util::SizeStyle::iec);
    CHECK(size_style_of("explorer") == util::SizeStyle::explorer);
    CHECK(size_style_of("si") == util::SizeStyle::si);
    CHECK(size_style_of("bytes") == util::SizeStyle::iec);
    CHECK(date_style_of("windows") == util::DateStyle::windows);
    CHECK(date_style_of("iso") == util::DateStyle::iso);
    CHECK(date_style_of("") == util::DateStyle::iso);
}

TEST_CASE("the window is dark under Dark, light under Light, and as Windows' apps are under Auto") {
    // The title bar (DWMWA_USE_IMMERSIVE_DARK_MODE) and the window's background before the page
    // paints: mode x Windows' setting.
    for (const bool windows_dark : {false, true}) {
        CAPTURE(windows_dark);
        CHECK(theme_is_dark("auto", windows_dark) == windows_dark);
        CHECK_FALSE(theme_is_dark("light", windows_dark));
        CHECK(theme_is_dark("dark", windows_dark));
        // Anything else is Auto, as gui.json reads it.
        CHECK(theme_is_dark("", windows_dark) == windows_dark);
        CHECK(theme_is_dark("sepia", windows_dark) == windows_dark);
    }
}

TEST_CASE("the tray: a change to a server's files keeps grab-gui working with its window closed, and is named") {
    const TrayStatus none;
    CHECK(tray_tip(none) == "grab");
    CHECK_FALSE(keeps_running(none));
    CHECK(quit_question(none).empty());
    // Downloads, as before.
    const TrayStatus downloads{.running = 2, .queued = 0, .paused = 1, .bytes = 43, .total = 100, .unpacking = 0, .retrying = 0, .moving = 0, .change = {}};
    CHECK(tray_tip(downloads) == "grab: 2 downloading, 1 paused, 43%");
    CHECK(keeps_running(downloads));
    CHECK(quit_question(downloads) == "Downloads are still running or queued.\n\nCancel them and quit?");
    CHECK(tray_notice(downloads).title == "grab is still downloading");
    CHECK(tray_notice(downloads).text ==
          "The downloads continue in the background, and grab closes when they finish. Click the grab icon to open it again.");
    // Paused ones alone keep nothing going.
    const TrayStatus paused{.running = 0, .queued = 0, .paused = 3, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 0, .moving = 0, .change = {}};
    CHECK(tray_tip(paused) == "grab: 3 paused");
    CHECK_FALSE(keeps_running(paused));
    // A copy running after the downloads ended: grab stays until it ends, and says so.
    const TrayStatus copying{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 0, .moving = 0, .change = "Copying holiday"};
    CHECK(keeps_running(copying));
    CHECK(tray_tip(copying) == "grab: copying holiday");
    CHECK(quit_question(copying) == "Copying holiday is still going.\n\nStop it and quit?");
    CHECK(tray_notice(copying).title == "grab is still working");
    CHECK(tray_notice(copying).text ==
          "Copying holiday continues in the background, and grab closes when it ends. Click the grab icon to open it again.");
    // Both.
    const TrayStatus both{.running = 1, .queued = 2, .paused = 0, .bytes = 1, .total = 4, .unpacking = 0, .retrying = 0, .moving = 0, .change = "Deleting tv"};
    CHECK(keeps_running(both));
    CHECK(tray_tip(both) == "grab: 3 downloading, 25%; deleting tv");
    CHECK(quit_question(both) == "Downloads are still running or queued, and deleting tv is still going.\n\nStop them and quit?");
    CHECK(tray_notice(both).text ==
          "The downloads and deleting tv continue in the background, and grab closes when they finish. Click the grab icon to "
          "open it again.");
}

TEST_CASE("each configuration's window has its own WebView2 profile; the default one keeps Default") {
    // The colour scheme is the profile's: one profile for two configurations' windows let one's
    // Appearance change the other's page.
    CHECK(webview_profile(util::config_home() / "grab" / "grab.conf").empty());
    const auto work = std::filesystem::temp_directory_path() / "grab-test-configs" / "work" / "grab.conf";
    const std::string own = webview_profile(work);
    CHECK(own.starts_with("grab-"));
    CHECK(own.size() == std::string("grab-").size() + 16);
    // A valid profile name: ASCII letters, digits and '-' only.
    CHECK(own.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos);
    CHECK(webview_profile(work.parent_path() / "other.conf") == own); // one per folder, as the window
    CHECK(webview_profile(work.parent_path().parent_path() / "play" / "grab.conf") != own);
}

TEST_CASE("Browse's folders are not kept: a start opens each server at its top") {
    // gui.json from 0.10 and 0.11 held the folder last open per server; it is dropped on the next save.
    const auto s = parse_gui_state(R"({"lastRemote":"Main","browsePaths":{"Box.Guest":"movies","*":"Main"}})");
    CHECK(s.last_remote == "Main");
    CHECK(gui_state_to_json(s).find("browsePaths") == std::string::npos);
}

TEST_CASE("the window has one view: an older gui.json's mode is dropped") {
    // Files, Folders or Browse, up to 0.13; the window is Browse only since.
    for (const char* mode : {"file", "folder", "browse"}) {
        const auto s = parse_gui_state(std::string(R"({"lastRemote":"Box","mode":")") + mode + R"("})");
        CHECK(s.last_remote == "Box");
        CHECK(gui_state_to_json(s).find("\"mode\"") == std::string::npos);
    }
}

TEST_CASE("the results' sort is kept when valid, and absent for the default order") {
    CHECK_FALSE(parse_gui_state("{}").sort.has_value());
    CHECK(gui_state_to_json(GuiState{}).find("\"sort\"") == std::string::npos);
    for (const char* key : {"name", "size", "modified"}) {
        for (const char* dir : {"asc", "desc"}) {
            GuiState s;
            s.sort = SortOrder{key, dir};
            CHECK(parse_gui_state(gui_state_to_json(s)).sort == s.sort);
        }
    }
    CHECK(parse_gui_state(R"({"sort":{"key":"size","dir":"asc"}})").sort == SortOrder{"size", "asc"});
    CHECK_FALSE(parse_gui_state(R"({"sort":{"key":"date","dir":"desc"}})").sort.has_value());
    CHECK_FALSE(parse_gui_state(R"({"sort":{"key":"size","dir":"up"}})").sort.has_value());
    CHECK_FALSE(parse_gui_state(R"({"sort":{"key":"size"}})").sort.has_value());
    CHECK_FALSE(parse_gui_state(R"({"sort":"name"})").sort.has_value());
    CHECK_FALSE(parse_gui_state(R"({"sort":null})").sort.has_value());

    // As the page sends it in "prefs".
    const auto msg = json::parse(R"({"type":"prefs","sort":{"key":"modified","dir":"desc"}})");
    REQUIRE(msg.has_value());
    CHECK(sort_from_json(*msg->find("sort")) == SortOrder{"modified", "desc"});
    CHECK_FALSE(sort_from_json(json::Value{}).has_value()); // null: the default order
    CHECK(json::stringify(sort_to_json(SortOrder{"name", "asc"})) == R"({"key":"name","dir":"asc"})");
}

TEST_CASE("a Size sort keeps the sort before it, which orders the folders") {
    const auto then = R"({"sort":{"key":"size","dir":"desc","then":{"key":"modified","dir":"asc"}}})";
    CHECK(parse_gui_state(then).sort == SortOrder{"size", "desc", "modified", "asc"});
    GuiState s;
    s.sort = SortOrder{"size", "asc", "name", "desc"};
    CHECK(parse_gui_state(gui_state_to_json(s)).sort == s.sort);
    CHECK(json::stringify(sort_to_json(SortOrder{"size", "desc", "name", "asc"})) ==
          R"({"key":"size","dir":"desc","then":{"key":"name","dir":"asc"}})");
    // A `then` that isn't a Name or Modified sort is dropped; the Size sort stays.
    CHECK(parse_gui_state(R"({"sort":{"key":"size","dir":"desc","then":{"key":"size","dir":"asc"}}})").sort ==
          SortOrder{"size", "desc"});
    CHECK(parse_gui_state(R"({"sort":{"key":"size","dir":"desc","then":{"key":"name","dir":"up"}}})").sort ==
          SortOrder{"size", "desc"});
    CHECK(parse_gui_state(R"({"sort":{"key":"size","dir":"desc","then":"name"}})").sort == SortOrder{"size", "desc"});
    CHECK(parse_gui_state(R"({"sort":{"key":"size","dir":"desc","then":null}})").sort == SortOrder{"size", "desc"});
    // Only a Size sort has one.
    CHECK(parse_gui_state(R"({"sort":{"key":"name","dir":"asc","then":{"key":"modified","dir":"asc"}}})").sort ==
          SortOrder{"name", "asc"});
}

TEST_CASE("the Downloads splitter's share is kept within 0.15..0.85, and absent for the default") {
    // gui.json from grab 0.21 and older: no split, no layout, no downloads view.
    const auto old = parse_gui_state(R"({"window":{"x":1,"y":2,"width":1100,"height":720},"lastRemote":"Main"})");
    CHECK_FALSE(old.split.has_value());
    CHECK(old.layout == 0);
    CHECK(old.downloads == DownloadsView{});
    const auto text = gui_state_to_json(GuiState{});
    CHECK(text.find("\"split\"") == std::string::npos);
    CHECK(text.find("\"layout\"") == std::string::npos);
    CHECK(text.find("\"downloads\"") == std::string::npos);

    CHECK(parse_gui_state(R"({"split":0.45})").split == 0.45);
    CHECK(parse_gui_state(R"({"split":0.15})").split == split_min);
    CHECK(parse_gui_state(R"({"split":0.85})").split == split_max);
    CHECK(parse_gui_state(R"({"split":0.05})").split == split_min); // clamped
    CHECK(parse_gui_state(R"({"split":-3})").split == split_min);
    CHECK(parse_gui_state(R"({"split":1})").split == split_max);
    CHECK(parse_gui_state(R"({"split":1e300})").split == split_max);
    CHECK_FALSE(parse_gui_state(R"({"split":"0.5"})").split.has_value()); // not a number: the default
    CHECK_FALSE(parse_gui_state(R"({"split":null})").split.has_value());
    CHECK_FALSE(parse_gui_state(R"({"split":[0.5]})").split.has_value());
    GuiState s;
    s.split = 0.6180339887498949; // as the page computes it, kept exactly
    CHECK(parse_gui_state(gui_state_to_json(s)).split == s.split);

    // As the page sends it in "prefs".
    const auto msg = json::parse(R"({"type":"prefs","split":0.9})");
    REQUIRE(msg.has_value());
    CHECK(split_from_json(*msg->find("split")) == split_max);
    CHECK_FALSE(split_from_json(json::Value{}).has_value()); // null: back to the default
}

TEST_CASE("the window layout is a small whole number; anything else is an old file's") {
    CHECK(parse_gui_state(R"({"layout":2})").layout == 2);
    CHECK(parse_gui_state(R"({"layout":7})").layout == 7); // a later grab's: kept, never grown again
    CHECK(parse_gui_state(R"({"layout":"2"})").layout == 0);
    CHECK(parse_gui_state(R"({"layout":2.5})").layout == 0);
    CHECK(parse_gui_state(R"({"layout":-1})").layout == 0);
    CHECK(parse_gui_state(R"({"layout":1e300})").layout == 0);
    GuiState s;
    s.layout = 2;
    CHECK(gui_state_to_json(s).find(R"("layout":2)") != std::string::npos);
    CHECK(parse_gui_state(gui_state_to_json(s)).layout == 2);
}

TEST_CASE("the Downloads table's sort and column widths are kept when valid") {
    CHECK(downloads_view_from_json(json::Value{}) == DownloadsView{});
    const auto view = [](const char* text) {
        const auto doc = json::parse(text);
        REQUIRE(doc.has_value());
        return downloads_view_from_json(*doc);
    };
    for (const auto column : download_columns) {
        for (const char* dir : {"asc", "desc"}) {
            DownloadsView v;
            v.sort = SortOrder{std::string(column), dir};
            v.widths = {{std::string(column), 150}};
            CHECK(downloads_view_from_json(downloads_view_to_json(v)) == v);
        }
    }
    CHECK(view(R"({"sort":{"key":"eta","dir":"asc"}})").sort == SortOrder{"eta", "asc"});
    CHECK_FALSE(view(R"({"sort":{"key":"modified","dir":"asc"}})").sort.has_value()); // Browse's, not here
    CHECK_FALSE(view(R"({"sort":{"key":"actions","dir":"asc"}})").sort.has_value());
    CHECK_FALSE(view(R"({"sort":{"key":"size","dir":"up"}})").sort.has_value());
    CHECK_FALSE(view(R"({"sort":null})").sort.has_value());
    CHECK_FALSE(view(R"({"sort":"size"})").sort.has_value());
    // No `then` here: files and downloads both have sizes.
    CHECK(view(R"({"sort":{"key":"size","dir":"desc","then":{"key":"name","dir":"asc"}}})").sort ==
          SortOrder{"size", "desc"});
    // Unknown columns and non-numbers are dropped; widths are whole px within 24..4000.
    CHECK(view(R"({"widths":{"name":320.4,"status":5,"size":99999,"speed":"80","handle":44,"actions":120}})").widths ==
          std::map<std::string, int>{{"name", 320}, {"size", max_column_px}, {"status", min_column_px}});
    CHECK(view(R"({"widths":{"eta":-1e300}})").widths == std::map<std::string, int>{{"eta", min_column_px}});
    CHECK(view(R"({"widths":[1,2]})").widths.empty());
    CHECK(view("[]") == DownloadsView{});

    // In gui.json: written only when set, with "sort":null for the default order.
    GuiState s;
    s.downloads.widths = {{"progress", 112}};
    const auto text = gui_state_to_json(s);
    CHECK(text.find(R"("downloads":{"sort":null,"widths":{"progress":112}})") != std::string::npos);
    CHECK(parse_gui_state(text).downloads == s.downloads);
    CHECK(parse_gui_state(R"({"downloads":"wide"})").downloads == DownloadsView{});
}

TEST_CASE("the Downloads table's view as the page sends it in prefs, whole each time") {
    const auto from = [](const char* text) {
        const auto msg = json::parse(text);
        REQUIRE(msg.has_value());
        const auto* view = msg->find("downloads");
        REQUIRE(view != nullptr);
        return downloads_view_from_json(*view);
    };
    // A sort clicked and two widths dragged (a column's edge trades with the next one's).
    const auto dragged = from(R"({"type":"prefs","downloads":{"sort":{"key":"status","dir":"asc"},)"
                              R"("widths":{"status":210,"progress":82}}})");
    CHECK(dragged.sort == SortOrder{"status", "asc"});
    CHECK(dragged.widths == std::map<std::string, int>{{"progress", 82}, {"status", 210}});
    // Back to the queue order and the default widths: both are dropped, and gui.json loses the key.
    const auto reset = from(R"({"type":"prefs","downloads":{"sort":null,"widths":{}}})");
    CHECK(reset == DownloadsView{});
    GuiState s;
    s.downloads = reset;
    CHECK(gui_state_to_json(s).find("\"downloads\"") == std::string::npos);
    // The page keeps each column's own least width (Status 120): smaller ones from a hand-edited
    // file stay here, within min_column_px, for the page to raise.
    CHECK(from(R"({"downloads":{"sort":null,"widths":{"status":30}}})").widths ==
          std::map<std::string, int>{{"status", 30}});
}

TEST_CASE("queue order: move an item before another, or to the end") {
    std::vector<int> ids{1, 2, 3, 4};
    CHECK(move_before(ids, 4, 1)); // to the top
    CHECK(ids == std::vector<int>{4, 1, 2, 3});
    CHECK(move_before(ids, 4, 0)); // to the end
    CHECK(ids == std::vector<int>{1, 2, 3, 4});
    CHECK(move_before(ids, 1, 3)); // down, before 3
    CHECK(ids == std::vector<int>{2, 1, 3, 4});
    CHECK_FALSE(move_before(ids, 1, 3)); // already there
    CHECK_FALSE(move_before(ids, 2, 2));
    CHECK_FALSE(move_before(ids, 9, 1));
    CHECK_FALSE(move_before(ids, 1, 9));
    CHECK(ids == std::vector<int>{2, 1, 3, 4});
}

TEST_CASE("recent searches are sealed on disk and come back") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-recent";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "recent";
    CHECK(load_recent(file).items.empty()); // none yet
    auto items = json::parse(R"([{"q":"lioness s03","remote":"Main","path":"downloads/tv","exact":false,"kinds":["video"],"min":1073741824},)"
                             R"({"q":"winrar","remote":"*"},"not an entry",7])");
    REQUIRE(items.has_value());
    REQUIRE(save_recent(file, *items));
    const auto text = util::read_file(file);
    REQUIRE(text.has_value());
    CHECK(text->find("lioness") == std::string::npos); // sealed: not readable as text
    const auto back = load_recent(file);
    REQUIRE(back.items.size() == 2); // the objects only
    CHECK(back.items[0].string_of("q") == "lioness s03");
    CHECK(back.items[1].string_of("remote") == "*");

    json::Value many = json::Value::make_array();
    for (int i = 0; i < 30; ++i) {
        json::Value e = json::Value::make_object();
        e.set("q", json::Value::make_string("search " + std::to_string(i)));
        many.push(std::move(e));
    }
    REQUIRE(save_recent(file, many));
    CHECK(load_recent(file).items.size() == recent_max);
    CHECK(load_recent(file).items[0].string_of("q") == "search 0"); // the newest are kept

    REQUIRE(save_recent(file, json::Value::make_array())); // Clear history
    CHECK_FALSE(std::filesystem::exists(file));
    REQUIRE(util::write_file_atomic(file, R"([{"q":"plain"}])")); // not sealed: not used...
    CHECK(load_recent(file).items.empty());
    // ...and set aside, so the next search's save doesn't replace it (G215).
    CHECK_FALSE(std::filesystem::exists(file));
    bool kept = false;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        if (util::path_to_utf8(e.path().filename()).starts_with("recent.bad-")) {
            kept = util::read_file(e.path()).value_or("") == R"([{"q":"plain"}])";
        }
    }
    CHECK(kept);
    std::filesystem::remove_all(dir);
}

TEST_CASE("the download queue round-trips and skips incomplete entries") {
    std::vector<SavedDownload> q{{"hetzner", "file", "/home/x/a.mkv", "a.mkv", "E:\\TV", 123456789012ULL, {}, "high"},
                                 {"arch_guest", "folder", "/home/music/Album", "Album", "D:\\Music", 0, {}, "low"}};
    CHECK(parse_queue(queue_to_json(q)) == q);
    q[0].resume = true; // saved for an update's restart
    CHECK(parse_queue(queue_to_json(q)) == q);
    CHECK_FALSE(parse_queue(queue_to_json(q))[1].resume);
    q[1].space_ok = true; // "Download anyway", or Resume after the free-space check paused it
    CHECK(parse_queue(queue_to_json(q)) == q);
    CHECK_FALSE(parse_queue(queue_to_json(q))[0].space_ok);
    q[0].existing = "both"; // the answer to "already there", and the file's second-copy name
    q[0].local_name = "a (2).mkv";
    CHECK(parse_queue(queue_to_json(q)) == q);
    // The names it started with (SETTINGS.md decision 4): a replacement character, a space too,
    // kept only when set; one grab can't take reads as the look-alikes.
    q[1].name_replace = "_";
    CHECK(parse_queue(queue_to_json(q)) == q);
    CHECK(queue_to_json(q).find(R"("nameReplace":"_")") != std::string::npos);
    q[1].name_replace = " ";
    CHECK(parse_queue(queue_to_json(q)) == q);
    CHECK(parse_queue(queue_to_json(q))[0].name_replace.empty());
    for (const char* bad : {"?", "ab", ".", "\t"}) {
        CAPTURE(bad);
        auto one = q;
        one[1].name_replace = bad;
        CHECK(parse_queue(queue_to_json(one))[1].name_replace.empty());
    }
    q[1].name_replace.clear();
    CHECK(parse_queue(R"([{"remote":"a","path":"/x","dest":"C:\\d","existing":"maybe"}])")[0].existing.empty());
    CHECK(parse_queue(R"([{"remote":"a","path":"/x","dest":"C:\\d","priority":"urgent"}])")[0].priority == "normal");
    CHECK(parse_queue("nope").empty());
    const auto partial = parse_queue(R"([{"remote":"a","path":"/x","dest":"C:\\d"},{"remote":"b"},7])");
    REQUIRE(partial.size() == 1);
    CHECK(partial[0].name == "/x");
    CHECK(partial[0].mode == "file");
}

TEST_CASE("unfinished uploads and what they left on servers round-trip through uploads.json; queue.json never holds one") {
    SavedFile done{.path = "sub/a.jpg", .size = 3, .modtime = "2026-11-21T10:00:00.123456789Z", .state = "done", .fetched = true,
                   .verified = true, .local = "", .error = "", .priority = "normal", .resend = false, .choice = ""};
    // Its own existing-file choice (the dialog's for it): kept, so a retry or a restart follows it (chunk 5).
    SavedFile failed{.path = "b.jpg", .size = 4, .modtime = "", .state = "failed", .fetched = false, .verified = false,
                     .local = "", .error = "Main doesn't let this account write in /srv/x", .priority = "high", .resend = false,
                     .choice = "newer"};
    // Its server copy differed (verify): its retry replaces that copy, after a restart too (review, chunk 3).
    SavedFile differs{.path = "c.jpg", .size = 5, .modtime = "", .state = "failed", .fetched = false, .verified = false,
                      .local = "", .error = "the server's copy differs (MD5)", .priority = "normal", .resend = true,
                      .choice = "both"};
    SavedUploads u;
    u.uploads.push_back(SavedUpload{.pos = 1,
                                    .server = "Main",
                                    .kind = "folder",
                                    .source = "E:\\Pictures\\holiday \xE1\x83\x90",
                                    .into = "/srv/tv",
                                    .path = "/srv/tv/holiday \xE1\x83\x90",
                                    .name = "holiday \xE1\x83\x90",
                                    .total = 7,
                                    .priority = "low",
                                    .existing = "skip",
                                    .resume = true,
                                    .expanded = false,
                                    .files = {done, failed, differs},
                                    .folders = {"empty", "sub"},
                                    .made = {"", "sub"},
                                    .temps = {"/srv/tv/holiday \xE1\x83\x90/.b.jpg.0a1b2c.grabpart"},
                                    .resend = false});
    u.uploads.push_back(SavedUpload{.pos = 3,
                                    .server = "Box",
                                    .kind = "file",
                                    .source = "C:\\x.mkv",
                                    .into = "",
                                    .path = "x.mkv",
                                    .name = "x.mkv",
                                    .total = 123456789012ULL,
                                    .priority = "normal",
                                    .existing = {},
                                    .resume = false,
                                    .expanded = {},
                                    .files = {},
                                    .folders = {},
                                    .made = {},
                                    .temps = {},
                                    .resend = true});
    u.leftovers = {SavedLeftover{.server = "Main", .kind = "temp", .path = "/srv/.a.0a1b2c.grabpart"},
                   SavedLeftover{.server = "Main", .kind = "partial", .path = "/srv/big.bin"},
                   SavedLeftover{.server = "Box", .kind = "folder", .path = "grab-up-x"}};
    CHECK(uploads_to_json(u).find("changed") == std::string::npos); // none: no key
    // The folders uploads changed, which Browse lists live after a restart (live check G, chunk 3).
    u.changed = {SavedChanged{.server = "Main", .path = "/srv/tv", .below = false, .ended = 1'763'800'000},
                 SavedChanged{.server = "Main", .path = "/srv/tv/holiday \xE1\x83\x90", .below = true, .ended = 1'763'800'001}};
    const auto text = uploads_to_json(u);
    CHECK(text.starts_with(R"({"version":1,"uploads":[)"));
    CHECK(parse_uploads(text) == u);
    // A file's own choice only when it has one; Ask, or a word grab doesn't know, is none.
    CHECK(text.find(R"("path":"b.jpg","size":4,"modtime":"","state":"failed","error":"Main doesn't let this account write in /srv/x",)"
                    R"("priority":"high","choice":"newer"})") != std::string::npos);
    CHECK(text.find(R"("path":"sub/a.jpg","size":3,"modtime":"2026-11-21T10:00:00.123456789Z","state":"done","fetched":true,)"
                    R"("verified":true})") != std::string::npos);
    const auto choices = parse_uploads(R"({"version":1,"uploads":[{"server":"A","source":"C:\\a","path":"/a","kind":"folder",)"
                                       R"("files":[{"path":"x","choice":"ask"},{"path":"y","choice":"overwrite"},{"path":"z","choice":"replace"}]}]})");
    REQUIRE(choices.uploads.size() == 1);
    REQUIRE(choices.uploads[0].files.size() == 3);
    CHECK(choices.uploads[0].files[0].choice.empty());
    CHECK(choices.uploads[0].files[1].choice.empty());
    CHECK(choices.uploads[0].files[2].choice == "replace");

    // Bad entries are skipped; a leftover of another kind is never acted on.
    const auto partial = parse_uploads(R"({"version":1,"uploads":[{"server":"A","source":"C:\\a","path":"/a"},{"server":"B"},7],)"
                                       R"("leftovers":[{"server":"A","kind":"anything","path":"/x"},{"server":"A","kind":"temp"}]})");
    REQUIRE(partial.uploads.size() == 1);
    CHECK(partial.uploads[0].kind == "file");
    CHECK(partial.uploads[0].name == "/a");
    CHECK(partial.leftovers.empty());
    CHECK(parse_uploads("[]") == SavedUploads{});

    // On disk: none, damaged, another version's (never read as this one's, nor replaced unseen).
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-uploads-json";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "uploads.json";
    const auto none = read_uploads(file);
    CHECK((none.has_value() && !none->has_value()));
    REQUIRE(util::write_file_atomic(file, text));
    const auto back = read_uploads(file);
    REQUIRE(back.has_value());
    CHECK(back->value_or(SavedUploads{}) == u);
    for (const char* bad : {R"({"version":1,"uploads":[{"server")", "[]", R"({"uploads":[]})", R"({"version":2,"uploads":[]})"}) {
        CAPTURE(bad);
        REQUIRE(util::write_file_atomic(file, bad));
        CHECK_FALSE(read_uploads(file).has_value());
    }
    std::filesystem::remove_all(dir);

    // queue.json stays what an older grab reads: downloads only, its keys as before.
    const std::vector<SavedDownload> downloads{SavedDownload{.remote = "Main",
                                                             .mode = "file",
                                                             .path = "/a.mkv",
                                                             .name = "a.mkv",
                                                             .dest = "E:\\TV",
                                                             .total = 5,
                                                             .files = {},
                                                             .priority = "normal",
                                                             .resume = false,
                                                             .space_ok = false,
                                                             .existing = {},
                                                             .local_name = {},
                                                             .expanded = {},
                                                             .name_replace = {},
                                                             .dir_is_dest = false,
                                                             .rule = {},
                                                             .unpack = false,
                                                             .fetched = false,
                                                             .servers = false,
                                                             .verified = false,
                                                             .done = false,
                                                             .unpack_sets = {},
                                                             .open = false,
                                                             .show = false,
                                                             .move_to = {},
                                                             .after = {},
                                                             .after_existing = {},
                                                             .after_result = {},
                                                             .after_resume = false,
                                                             .move_temp = {}}};
    CHECK(queue_to_json(downloads) ==
          R"([{"remote":"Main","mode":"file","path":"/a.mkv","name":"a.mkv","dest":"E:\\TV","total":5,"priority":"normal"}])");
}

TEST_CASE("queue.json keeps a save-to rule's own folder (dirIsDest) and its rule, each only when set; an older entry reads as before") {
    // A rule's own folder downloaded: its contents go into the rule's target (SAVETO.md 3.3), and
    // the rule that chose a row's folder is kept for showing.
    const SavedDownload own{.remote = "Main",
                            .mode = "folder",
                            .path = "downloads/tv",
                            .name = "tv",
                            .dest = "E:\\Series",
                            .total = 0,
                            .files = {},
                            .priority = "normal",
                            .resume = false,
                            .space_ok = false,
                            .existing = {},
                            .local_name = {},
                            .expanded = {},
                            .name_replace = {},
                            .dir_is_dest = true,
                            .rule = "downloads/tv",
                            .unpack = false,
                            .fetched = false,
                            .servers = false,
                            .verified = false,
                            .done = false,
                            .unpack_sets = {},
                            .open = false,
                            .show = false,
                            .move_to = {},
                            .after = {},
                            .after_existing = {},
                            .after_result = {},
                            .after_resume = false,
                            .move_temp = {}};
    auto ep = own;
    ep.mode = "file";
    ep.path = "downloads/tv/S03/ep08.mkv";
    ep.name = "ep08.mkv";
    ep.dest = "E:\\Series\\S03";
    ep.total = 9;
    ep.dir_is_dest = false;
    auto plain = ep;
    plain.remote = "Main2";
    plain.path = "x.mkv";
    plain.name = "x.mkv";
    plain.dest = "C:\\Downloads";
    plain.total = 3;
    plain.rule.clear();
    std::vector<SavedDownload> q{own, ep, plain};
    const auto text = queue_to_json(q);
    CHECK(parse_queue(text) == q);
    CHECK(text.find(R"("dirIsDest":true)") != std::string::npos);
    CHECK(text.find(R"("rule":"downloads/tv")") != std::string::npos);
    // Only when set: Save to's row has neither key, as an older grab wrote it.
    const auto third = parse_queue(text)[2];
    CHECK_FALSE(third.dir_is_dest);
    CHECK(third.rule.empty());
    CHECK(queue_to_json({q[2]}) ==
          R"([{"remote":"Main2","mode":"file","path":"x.mkv","name":"x.mkv","dest":"C:\\Downloads","total":3,"priority":"normal"}])");
    // An entry from before 0.30 reads as it did; a file's dirIsDest means nothing (it lands in
    // dest under its name anyway), and a key of another kind is ignored.
    const auto old = parse_queue(R"([{"remote":"a","mode":"folder","path":"/x","dest":"C:\\d"}])");
    REQUIRE(old.size() == 1);
    CHECK_FALSE(old[0].dir_is_dest);
    CHECK(old[0].rule.empty());
    CHECK_FALSE(parse_queue(R"([{"remote":"a","path":"/x","dest":"C:\\d","dirIsDest":true}])")[0].dir_is_dest);
    CHECK_FALSE(parse_queue(R"([{"remote":"a","mode":"folder","path":"/x","dest":"C:\\d","dirIsDest":"yes","rule":7}])")[0].dir_is_dest);
    CHECK(parse_queue(R"([{"remote":"a","mode":"folder","path":"/x","dest":"C:\\d","dirIsDest":"yes","rule":7}])")[0].rule.empty());
}

TEST_CASE("queue.json keeps a row's unpacking (AFTER-DOWNLOAD.md 3.9), each key only when set; an older entry reads as before") {
    SavedDownload file{.remote = "Main",
                       .mode = "file",
                       .path = "/tv/show.r00",
                       .name = "show.r00",
                       .dest = "E:\\TV",
                       .total = 5,
                       .files = {},
                       .priority = "normal",
                       .resume = false,
                       .space_ok = false,
                       .existing = {},
                       .local_name = {},
                       .expanded = {},
                       .name_replace = {},
                       .dir_is_dest = false,
                       .rule = {},
                       .unpack = true,
                       .fetched = true,
                       .servers = true,
                       .verified = false,
                       .done = true,
                       .unpack_sets = {SavedDownload::UnpackSet{.first = "show.rar", .state = "waiting", .error = {}, .existing = {}, .archives = {}, .asked = false, .resume = false}},
                       .open = false,
                       .show = false,
                       .move_to = {},
                       .after = {},
                       .after_existing = {},
                       .after_result = {},
                       .after_resume = false,
                       .move_temp = {}};
    auto folder = file;
    folder.mode = "folder";
    folder.path = "/tv/Show.S01";
    folder.name = "Show.S01";
    folder.fetched = false;
    folder.files = {SavedFile{.path = "e01/e01.rar",
                              .size = 5,
                              .modtime = "",
                              .state = "done",
                              .fetched = true,
                              .verified = false,
                              .local = {},
                              .error = {},
                              .priority = "normal",
                              .resend = false,
                              .choice = {}}};
    folder.servers = false;
    folder.unpack_sets = {SavedDownload::UnpackSet{.first = "e01/e01.rar", .state = "done", .error = "Unpacked e01.", .existing = {}, .archives = "gone", .asked = false, .resume = false},
                          SavedDownload::UnpackSet{.first = "e02/e02.rar", .state = "paused", .error = "2 files are already there.", .existing = "both", .archives = {}, .asked = true, .resume = false},
                          SavedDownload::UnpackSet{.first = "e06/e06.rar", .state = "waiting", .error = {}, .existing = {}, .archives = {}, .asked = false, .resume = true},
                          SavedDownload::UnpackSet{.first = "e03/e03.rar", .state = "failed", .error = "Unpack failed: e03.r01 is missing.", .existing = {}, .archives = {}, .asked = false, .resume = false},
                          SavedDownload::UnpackSet{.first = "e04/e04.rar", .state = "cannot", .error = {}, .existing = {}, .archives = {}, .asked = false, .resume = false},
                          SavedDownload::UnpackSet{.first = "e05/e05.rar", .state = "cancelled", .error = {}, .existing = {}, .archives = {}, .asked = false, .resume = false}};
    const std::vector<SavedDownload> q{file, folder};
    const auto text = queue_to_json(q);
    CHECK(parse_queue(text) == q);
    CHECK(text.find(R"("unpack":true,"fetched":true,"servers":true,"done":true,"unpackSets":[{"first":"show.rar","state":"waiting"}])") !=
          std::string::npos);
    CHECK(text.find(R"({"first":"e02/e02.rar","state":"paused","error":"2 files are already there.","existing":"both","asked":true})") !=
          std::string::npos);
    CHECK(text.find(R"({"first":"e01/e01.rar","state":"done","error":"Unpacked e01.","archives":"gone"})") != std::string::npos);
    CHECK(text.find(R"({"first":"e06/e06.rar","state":"waiting","resume":true})") != std::string::npos);
    // A file row's Verify mark.
    auto checked = file;
    checked.verified = true;
    CHECK(parse_queue(queue_to_json({checked})) == std::vector{checked});
    CHECK(queue_to_json({checked}).find(R"("servers":true,"verified":true,"done":true)") != std::string::npos);
    // Only when set: a row that doesn't unpack has none of them, as an older grab wrote it.
    auto plain = file;
    plain.unpack = false;
    plain.fetched = false;
    plain.servers = false;
    plain.done = false;
    plain.unpack_sets.clear();
    CHECK(queue_to_json({plain}) ==
          R"([{"remote":"Main","mode":"file","path":"/tv/show.r00","name":"show.r00","dest":"E:\\TV","total":5,"priority":"normal"}])");
    // A folder's own `fetched` means nothing (its files have theirs); wrong kinds, an unknown state, a
    // set without its first part and an unknown answer are left out.
    const auto odd = parse_queue(
        R"([{"remote":"a","mode":"folder","path":"/x","dest":"C:\\d","unpack":"yes","fetched":true,"servers":true,"verified":true,"done":1,)"
        R"("unpackSets":[{"first":"a.rar","state":"unpacking"},{"state":"done"},{"first":"","state":"done"},)"
        R"({"first":"b.rar","state":"paused","existing":"ask","archives":"some","asked":"yes","resume":1},7]}])");
    REQUIRE(odd.size() == 1);
    CHECK_FALSE(odd[0].unpack);
    CHECK_FALSE(odd[0].fetched);
    CHECK_FALSE(odd[0].servers);
    CHECK_FALSE(odd[0].verified);
    CHECK_FALSE(odd[0].done);
    REQUIRE(odd[0].unpack_sets.size() == 1);
    CHECK(odd[0].unpack_sets[0] == SavedDownload::UnpackSet{.first = "b.rar", .state = "paused", .error = {}, .existing = {}, .archives = {}, .asked = false, .resume = false});
    // An entry from before 0.31 reads as it did: nothing unpacks by itself after the update.
    const auto old = parse_queue(R"([{"remote":"a","mode":"file","path":"/x.rar","dest":"C:\\d"}])");
    REQUIRE(old.size() == 1);
    CHECK_FALSE(old[0].unpack);
    CHECK_FALSE(old[0].fetched);
    CHECK_FALSE(old[0].done);
    CHECK(old[0].unpack_sets.empty());
}

TEST_CASE("queue.json keeps a row's When done (AFTER-DOWNLOAD.md 9), each key only when set; an older entry reads as before") {
    SavedDownload row{.remote = "Main",
                      .mode = "file",
                      .path = "/tv/show.rar",
                      .name = "show.rar",
                      .dest = "E:\\TV",
                      .total = 5,
                      .files = {},
                      .priority = "normal",
                      .resume = false,
                      .space_ok = false,
                      .existing = {},
                      .local_name = {},
                      .expanded = {},
                      .name_replace = {},
                      .dir_is_dest = false,
                      .rule = {},
                      .unpack = false,
                      .fetched = false,
                      .servers = false,
                      .verified = false,
                      .done = false,
                      .unpack_sets = {},
                      .open = true,
                      .show = true,
                      .move_to = "E:\\Series",
                      .after = {},
                      .after_existing = {},
                      .after_result = {},
                      .after_resume = false,
                      .move_temp = {}};
    auto moving = row;
    moving.done = true;
    moving.after = "waiting";
    moving.after_existing = "both";
    moving.after_result = "E:\\TV\\show.mkv";
    moving.after_resume = true;
    moving.move_temp = "E:\\Series\\show.rar.0badf00d.grabmove";
    auto paused = moving;
    paused.after = "paused";
    paused.after_existing.clear();
    paused.after_result.clear();
    paused.after_resume = false;
    paused.move_temp.clear();
    const std::vector<SavedDownload> q{row, moving, paused};
    const auto text = queue_to_json(q);
    CHECK(parse_queue(text) == q);
    CHECK(text.find(R"("priority":"normal","open":true,"show":true,"moveTo":"E:\\Series"})") != std::string::npos);
    CHECK(text.find(R"("done":true,"open":true,"show":true,"moveTo":"E:\\Series","after":"waiting","afterExisting":"both",)"
                    R"("afterResult":"E:\\TV\\show.mkv","afterResume":true,"moveTemp":"E:\\Series\\show.rar.0badf00d.grabmove"})") !=
          std::string::npos);
    CHECK(text.find(R"("after":"paused"})") != std::string::npos);
    // Only when set: a row with no choice has none of the keys, as an older grab wrote it.
    auto plain = row;
    plain.open = false;
    plain.show = false;
    plain.move_to.clear();
    CHECK(queue_to_json({plain}) ==
          R"([{"remote":"Main","mode":"file","path":"/tv/show.rar","name":"show.rar","dest":"E:\\TV","total":5,"priority":"normal"}])");
    // Wrong kinds, an unknown state and an unknown answer are left out.
    const auto odd = parse_queue(R"([{"remote":"a","path":"/x","dest":"C:\\d","open":"yes","show":1,"moveTo":7,)"
                                 R"("after":"moving","afterExisting":"ask","afterResult":[],"afterResume":"yes","moveTemp":false}])");
    REQUIRE(odd.size() == 1);
    CHECK_FALSE(odd[0].open);
    CHECK_FALSE(odd[0].show);
    CHECK(odd[0].move_to.empty());
    CHECK(odd[0].after.empty());
    CHECK(odd[0].after_existing.empty());
    CHECK(odd[0].after_result.empty());
    CHECK_FALSE(odd[0].after_resume);
    CHECK(odd[0].move_temp.empty());
}

TEST_CASE("the tray: a download moving to its folder keeps grab-gui working with its window closed (AFTER-DOWNLOAD.md 9)") {
    const TrayStatus one{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 0, .moving = 1, .change = {}};
    CHECK(keeps_running(one));
    CHECK(tray_tip(one) == "grab: 1 moving");
    CHECK(quit_question(one) == "A download is still moving.\n\nStop it and quit?");
    CHECK(tray_notice(one).title == "grab is still moving");
    CHECK(tray_notice(one).text ==
          "A download is moving in the background, and grab closes when it is done. Click the grab icon to open it again.");
    const TrayStatus two{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 0, .moving = 2, .change = {}};
    CHECK(quit_question(two) == "2 downloads are still moving.\n\nStop them and quit?");
    const TrayStatus both{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 1, .retrying = 0, .moving = 1, .change = {}};
    CHECK(tray_tip(both) == "grab: 1 unpacking, 1 moving");
    CHECK(quit_question(both) == "An archive is unpacking and a download is moving.\n\nStop them and quit?");
    CHECK(tray_notice(both).title == "grab is still unpacking");
    const TrayStatus with{.running = 1, .queued = 0, .paused = 0, .bytes = 1, .total = 4, .unpacking = 0, .retrying = 0, .moving = 1, .change = {}};
    CHECK(tray_tip(with) == "grab: 1 downloading, 25%, 1 moving");
    CHECK(quit_question(with) == "Downloads are still running or queued, and a download is moving.\n\nStop them and quit?");
    const TrayStatus retry{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 1, .moving = 1, .change = {}};
    CHECK(quit_question(retry) == "A failed download waits to be tried again, and a download is moving.\n\nStop them and quit?");
    CHECK(tray_notice(retry).text.find(", a download is moving,") != std::string::npos);
}

TEST_CASE("gui.json: Unpack archives and After unpacking are kept when not the default, anything else the default") {
    // Off and Keep (decisions 3 and 4) unless chosen; the defaults aren't written.
    const GuiState none = parse_gui_state("{}");
    CHECK_FALSE(none.unpack);
    CHECK(none.after_unpack == "keep");
    const auto plain = gui_state_to_json(GuiState{});
    CHECK(plain.find("\"unpack\"") == std::string::npos);
    CHECK(plain.find("\"afterUnpack\"") == std::string::npos);
    GuiState s;
    s.unpack = true;
    s.after_unpack = "recycle";
    const auto text = gui_state_to_json(s);
    CHECK(text.find(R"("unpack":true)") != std::string::npos);
    CHECK(text.find(R"("afterUnpack":"recycle")") != std::string::npos);
    CHECK(parse_gui_state(text) == s);
    s.after_unpack = "delete";
    CHECK(parse_gui_state(gui_state_to_json(s)).after_unpack == "delete");
    // Never set so, but never written either.
    GuiState odd;
    odd.after_unpack = "shred";
    CHECK(gui_state_to_json(odd).find("afterUnpack") == std::string::npos);
    for (const char* bad : {R"({"unpack":"yes"})", R"({"unpack":1})", R"({"afterUnpack":"Recycle"})", R"({"afterUnpack":"bin"})",
                            R"({"afterUnpack":true})"}) {
        CAPTURE(bad);
        const auto g = parse_gui_state(bad);
        CHECK_FALSE(g.unpack);
        CHECK(g.after_unpack == "keep");
    }
}

TEST_CASE("the tray: an archive unpacking keeps grab-gui working with its window closed, and Quit asks first (AFTER-DOWNLOAD.md 3.8)") {
    const TrayStatus one{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 1, .retrying = 0, .moving = 0, .change = {}};
    CHECK(keeps_running(one));
    CHECK(tray_tip(one) == "grab: 1 unpacking");
    CHECK(quit_question(one) == "An archive is still unpacking.\n\nStop it and quit?");
    CHECK(tray_notice(one).title == "grab is still unpacking");
    CHECK(tray_notice(one).text ==
          "An archive is unpacking in the background, and grab closes when it is done. Click the grab icon to open it again.");
    const TrayStatus two{.running = 0, .queued = 0, .paused = 2, .bytes = 0, .total = 0, .unpacking = 2, .retrying = 0, .moving = 0, .change = {}};
    CHECK(tray_tip(two) == "grab: 2 paused, 2 unpacking");
    CHECK(quit_question(two) == "2 archives are still unpacking.\n\nStop them and quit?");
    const TrayStatus with{.running = 1, .queued = 0, .paused = 0, .bytes = 1, .total = 4, .unpacking = 1, .retrying = 0, .moving = 0, .change = {}};
    CHECK(tray_tip(with) == "grab: 1 downloading, 25%, 1 unpacking");
    CHECK(quit_question(with) == "Downloads are still running or queued, and an archive is unpacking.\n\nStop them and quit?");
    CHECK(tray_notice(with).title == "grab is still downloading");
    const TrayStatus all{.running = 1, .queued = 0, .paused = 0, .bytes = 1, .total = 4, .unpacking = 3, .retrying = 0, .moving = 0, .change = "Copying holiday"};
    CHECK(quit_question(all) ==
          "Downloads are still running or queued, copying holiday is still going, and 3 archives are unpacking.\n\nStop them and quit?");
    const TrayStatus change{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 1, .retrying = 0, .moving = 0, .change = "Copying holiday"};
    CHECK(quit_question(change) == "Copying holiday is still going, and an archive is unpacking.\n\nStop them and quit?");
    CHECK(tray_tip(change) == "grab: 1 unpacking; copying holiday");
}

TEST_CASE("the tray: a failed transfer waiting to be tried again keeps grab-gui working with its window closed (AFTER-DOWNLOAD.md 3.20)") {
    // The tray's leaving went by the transfers and unpacks alone, so a retry waiting was dropped when
    // another row ended in the tray.
    const TrayStatus one{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 1, .moving = 0, .change = {}};
    CHECK(keeps_running(one));
    CHECK(tray_tip(one) == "grab: 1 waiting to try again");
    CHECK(quit_question(one) == "A failed download waits to be tried again by itself.\n\nQuit anyway?");
    CHECK(tray_notice(one).title == "grab waits to try again");
    CHECK(tray_notice(one).text ==
          "A failed download is tried again in the background, and grab closes when it is done. Click the grab icon to open it again.");
    const TrayStatus two{.running = 0, .queued = 0, .paused = 1, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 2, .moving = 0, .change = {}};
    CHECK(tray_tip(two) == "grab: 1 paused, 2 waiting to try again");
    CHECK(quit_question(two) == "2 failed downloads wait to be tried again by themselves.\n\nQuit anyway?");
    CHECK(tray_notice(two).text.starts_with("2 failed downloads are tried again in the background"));
    // With others running: the downloads' words, which count it among them.
    const TrayStatus with{.running = 1, .queued = 0, .paused = 0, .bytes = 1, .total = 4, .unpacking = 0, .retrying = 1, .moving = 0, .change = {}};
    CHECK(keeps_running(with));
    CHECK(tray_tip(with) == "grab: 1 downloading, 25%, 1 waiting to try again");
    CHECK(quit_question(with) == "Downloads are still running or queued.\n\nCancel them and quit?");
    CHECK(tray_notice(with).title == "grab is still downloading");
    // Beside an unpack or a change, with none running or queued: the retry's own words.
    const TrayStatus unpacking{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 1, .retrying = 1, .moving = 0, .change = {}};
    CHECK(quit_question(unpacking) == "A failed download waits to be tried again, and an archive is unpacking.\n\nStop them and quit?");
    CHECK(tray_notice(unpacking).text ==
          "A failed download is tried again in the background, an archive is unpacking, and grab closes when it is done. Click "
          "the grab icon to open it again.");
    const TrayStatus changing{.running = 0, .queued = 0, .paused = 0, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 2, .moving = 0,
                              .change = "Copying holiday"};
    CHECK(quit_question(changing) == "2 failed downloads wait to be tried again, and copying holiday is still going.\n\nStop them and quit?");
    CHECK(tray_notice(changing).title == "grab waits to try again");
    CHECK(tray_notice(changing).text.starts_with("2 failed downloads are tried again in the background, copying holiday is still going, "));
    // Running beside the retry and a change: the downloads' words.
    const TrayStatus busy{.running = 1, .queued = 0, .paused = 0, .bytes = 1, .total = 4, .unpacking = 1, .retrying = 1, .moving = 0,
                          .change = "Copying holiday"};
    CHECK(quit_question(busy) ==
          "Downloads are still running or queued, copying holiday is still going, and an archive is unpacking.\n\nStop them and quit?");
    CHECK(tray_notice(busy).title == "grab is still downloading");
    // Paused rows still keep nothing going.
    CHECK_FALSE(keeps_running(TrayStatus{.running = 0, .queued = 0, .paused = 4, .bytes = 0, .total = 0, .unpacking = 0, .retrying = 0, .moving = 0,
                                         .change = {}}));
}

TEST_CASE("gui.json: Keep the PC awake is on unless saved off (AFTER-DOWNLOAD.md decision 8)") {
    CHECK(parse_gui_state("{}").keep_awake);
    CHECK(GuiState{}.keep_awake);
    CHECK(gui_state_to_json(GuiState{}).find("keepAwake") == std::string::npos);
    GuiState s;
    s.keep_awake = false;
    const auto text = gui_state_to_json(s);
    CHECK(text.find(R"("keepAwake":false)") != std::string::npos);
    CHECK(parse_gui_state(text) == s);
    CHECK(parse_gui_state(R"({"keepAwake":true})").keep_awake);
    for (const char* odd : {R"({"keepAwake":"no"})", R"({"keepAwake":0})", R"({"keepAwake":null})"}) {
        CAPTURE(odd);
        CHECK(parse_gui_state(odd).keep_awake);
    }
}

TEST_CASE("gui.json keeps All servers' Save to under '*' beside each server's (SAVETO.md 3.10)") {
    GuiState s;
    s.destinations = {{"*", "D:\\All"}, {"Main", "E:\\Main"}, {"Main2", "F:\\Main2"}};
    CHECK(parse_gui_state(gui_state_to_json(s)).destinations == s.destinations);
}

TEST_CASE("downloads and uploads come back in their order: uploads at their places, downloads between") {
    const auto at = [](std::vector<std::size_t> pos) {
        std::vector<SavedUpload> ups;
        for (const auto p : pos) {
            SavedUpload u;
            u.pos = p;
            ups.push_back(u);
        }
        return ups;
    };
    using Order = std::vector<std::pair<bool, std::size_t>>;
    // D0 U0 D1 U1: as saved.
    CHECK(combined_order(2, at({1, 3})) == Order{{false, 0}, {true, 0}, {false, 1}, {true, 1}});
    // Saved out of order: by their places.
    CHECK(combined_order(2, at({3, 1})) == Order{{false, 0}, {true, 1}, {false, 1}, {true, 0}});
    // An older grab dropped downloads meanwhile: the uploads follow the ones left.
    CHECK(combined_order(0, at({2, 5})) == Order{{true, 0}, {true, 1}});
    CHECK(combined_order(1, at({0, 4})) == Order{{true, 0}, {false, 0}, {true, 1}});
    // ... or added some: after the uploads.
    CHECK(combined_order(3, at({0})) == Order{{true, 0}, {false, 0}, {false, 1}, {false, 2}});
    CHECK(combined_order(2, {}) == Order{{false, 0}, {false, 1}});
}

TEST_CASE("saved settings and a saved queue that can't be read are told apart from none (G212, G213)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-damaged-state";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto gui = dir / "gui.json";
    const auto queue = dir / "queue.json";
    const auto none_gui = read_gui_state(gui);
    CHECK((none_gui.has_value() && !none_gui->has_value()));
    const auto none_queue = read_queue(queue);
    CHECK((none_queue.has_value() && !none_queue->has_value()));

    // Cut off, or not what grab saves: errors, so the window sets them aside instead of saving
    // the defaults or an empty queue over them.
    REQUIRE(util::write_file_atomic(gui, R"({"verifyDownloads":true,"updateCh)"));
    CHECK_FALSE(read_gui_state(gui).has_value());
    REQUIRE(util::write_file_atomic(gui, "[1,2]"));
    CHECK_FALSE(read_gui_state(gui).has_value());
    REQUIRE(util::write_file_atomic(gui, R"({"verifyDownloads":true})"));
    const auto good = read_gui_state(gui);
    REQUIRE(good.has_value());
    CHECK(good->value_or(GuiState{}).verify_downloads);

    REQUIRE(util::write_file_atomic(queue, R"([{"remote":"A","path":"/x","dest":"C:\\d"},{"remote":"B","pa)"));
    CHECK_FALSE(read_queue(queue).has_value());
    REQUIRE(util::write_file_atomic(queue, "{}"));
    CHECK_FALSE(read_queue(queue).has_value());
    REQUIRE(util::write_file_atomic(queue, R"([{"remote":"A","path":"/x","dest":"C:\\d"}])"));
    const auto one = read_queue(queue);
    REQUIRE(one.has_value());
    CHECK(one->value_or(std::vector<SavedDownload>{}).size() == 1);
    std::filesystem::remove_all(dir);
}
TEST_CASE("learned connection limits are one file for the window and the command (G195)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-limits";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "limits.json";
    const std::map<std::string, int> before{{"Box", 9}, {"Main", 4}}; // gui.json's, from 0.17
    CHECK(load_learned_limits(file).empty());
    CHECK(load_learned_limits(file, before) == before); // until the file exists
    REQUIRE(save_learned_limit(file, "Box", 8, before)); // the first save carries the others over
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 8}, {"Main", 4}});
    REQUIRE(save_learned_limit(file, "Main", std::nullopt, before)); // dropped, back to the default
    CHECK(load_learned_limits(file, before) == std::map<std::string, int>{{"Box", 8}});
    REQUIRE(util::write_file_atomic(file, R"({"Box":"x","Other":0,"Ok":5})"));
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Ok", 5}});
    // gui.json no longer carries them.
    GuiState s;
    s.server_limits = {{"Box", 3}};
    CHECK(gui_state_to_json(s).find("serverLimits") == std::string::npos);
    std::filesystem::remove_all(dir);
}

namespace {

// The entry, or one no check expects where there is none (a REQUIRE before says which).
budget::Learned or_none(const std::optional<budget::Learned>& l) {
    return l.value_or(budget::Learned{
        .limit = 0, .adopted = false, .under = {}, .since = -1, .full = -1, .probe_after = -1, .probe_every = -1});
}

} // namespace

TEST_CASE("limits.json keeps each learned limit's details beside its number; an old file's numbers are adopted (LIMITS.md 3.5)") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-limit-details";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "limits.json";
    const budget::Under box{.ceiling = 14, .route = "3f9a1c2e"};
    const budget::Learned learned{.limit = 4,
                                  .adopted = false,
                                  .under = box,
                                  .since = 1'764'681'600,
                                  .full = 1'764'684'000,
                                  .probe_after = 1'764'685'200,
                                  .probe_every = 3600};
    auto set = [&](const std::string& server, const std::optional<budget::Learned>& to) {
        return change_limit_entry(file, server, [&](const std::optional<budget::Learned>&) { return to; });
    };
    // Details written beside the plain number, which grab 0.21-0.28 keep reading.
    REQUIRE(set("Box", learned));
    CHECK(load_limit_entry(file, "Box") == learned);
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 4}});
    const auto text = util::read_file(file).value_or(std::string());
    CHECK(text.contains(R"("Box":4)"));
    CHECK(text.contains(R"("limit details":{"Box":{"under":14,"route":"3f9a1c2e","since":1764681600,"full":1764684000,"probe_after":1764685200,"probe_every":3600}})"));
    // "limit details" is never read as a server, nor is a server called that.
    REQUIRE(save_learned_limit(file, "limit details", 3));
    CHECK(load_limit_entries(file).size() == 1);
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 4}});

    // A file the old writer saved (numbers only): adopted, due for a try at once.
    REQUIRE(util::write_file_atomic(file, R"({"Capped":1,"find checks":{}})"));
    const auto old = load_limit_entry(file, "Capped");
    REQUIRE(old);
    CHECK(or_none(old).adopted);
    CHECK(or_none(old).limit == 1);
    CHECK(or_none(old).probe_after == 0);
    // gui.json's old serverLimits the same way, while there is no file.
    std::filesystem::remove(file);
    const auto from_gui = load_limit_entry(file, "Main", {{"Main", 2}});
    REQUIRE(from_gui);
    CHECK(or_none(from_gui).adopted);
    CHECK(or_none(from_gui).limit == 2);
    // ...and the first save keeps them, as before.
    REQUIRE(change_limit_entry(file, "Box", [&](const std::optional<budget::Learned>&) { return learned; }, {{"Main", 2}}));
    CHECK(or_none(load_limit_entry(file, "Main")).adopted);
    CHECK(load_limit_entry(file, "Box") == learned);

    // Damaged details are ignored (the number is adopted); details without a number say nothing.
    REQUIRE(util::write_file_atomic(
        file, R"({"Box":4,"Main":2,"limit details":{"Box":{"under":"14","route":"3f9a1c2e","since":1,"full":0,"probe_after":0,"probe_every":0},"Main":{"under":12,"route":"x","since":1.5,"full":0,"probe_after":0,"probe_every":0},"Gone":{"under":12,"route":"x","since":1,"full":0,"probe_after":0,"probe_every":0}}})"));
    const auto all = load_limit_entries(file);
    CHECK(all.size() == 2);
    CHECK(all.at("Box").adopted);
    CHECK(all.at("Main").adopted);
    CHECK_FALSE(all.contains("Gone"));

    // Forget drops both the number and its details.
    REQUIRE(set("Box", learned));
    REQUIRE(save_learned_limit(file, "Box", std::nullopt));
    CHECK_FALSE(load_limit_entry(file, "Box"));
    CHECK_FALSE(util::read_file(file).value_or(std::string()).contains("3f9a1c2e"));
    // A plain number set by hand (the window's carry-over from gui.json) has no details.
    REQUIRE(set("Box", learned));
    REQUIRE(save_learned_limit(file, "Box", 6));
    CHECK(or_none(load_limit_entry(file, "Box")).adopted);
    std::filesystem::remove_all(dir);
}

TEST_CASE("limits.json: a change is made under the lock from the file as it is then, written only when it changes, beside the find checks") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-limit-merge";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "limits.json";
    const budget::Under under{.ceiling = 12, .route = "8fe38440"};
    constexpr std::int64_t now = 1'800'000'000;
    // Nothing to write: no file made.
    auto same = change_limit_entry(file, "Main", [](const std::optional<budget::Learned>& e) { return e; });
    REQUIRE(same);
    CHECK_FALSE(*same);
    CHECK_FALSE(std::filesystem::exists(file));
    // A command that read 4 an hour ago and learned 3 since saves over the window's 2: the lower stays.
    const SavedFindCheck works{.works = true, .answer = "GNU find", .checked = 1'800'000'000};
    REQUIRE(save_find_check(file, "dragon@65.21.224.123:39909", works, 0));
    REQUIRE(change_limit_entry(file, "Main", [&](const std::optional<budget::Learned>& e) {
        return budget::lowered(e, 2, under, now);
    }));
    const auto kept = change_limit_entry(file, "Main", [&](const std::optional<budget::Learned>& e) {
        return budget::lowered(e, 3, under, now + 60);
    });
    REQUIRE(kept);
    REQUIRE(*kept);
    CHECK(or_none(*kept).limit == 2);
    CHECK(or_none(load_limit_entry(file, "Main")).limit == 2);
    // The find checks stay beside, and their own saves keep the details.
    CHECK(load_find_check(file, "dragon@65.21.224.123:39909") == works);
    REQUIRE(save_find_check(file, "u1@u1.example:23", works, 0));
    CHECK(load_limit_entry(file, "Main") == *kept);
    // A try's verdict after a Forget is dropped.
    REQUIRE(save_learned_limit(file, "Main", std::nullopt));
    REQUIRE(change_limit_entry(file, "Main", [&](const std::optional<budget::Learned>& e) {
        return budget::probe_worked(e, 2, under, now);
    }));
    CHECK_FALSE(load_limit_entry(file, "Main"));
    std::filesystem::remove_all(dir);
}

TEST_CASE("find checks are kept in limits.json per login, beside the limits, old ones dropped") {
    const auto dir = std::filesystem::temp_directory_path() / "grab-test-find-checks";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "limits.json";
    const std::string main = "dragon@65.21.224.123:39909";
    CHECK_FALSE(load_find_check(file, main)); // no file
    // Dropping what isn't there writes nothing.
    REQUIRE(save_find_check(file, main, std::nullopt, 0));
    CHECK_FALSE(std::filesystem::exists(file));

    const SavedFindCheck works{.works = true, .answer = "GNU find", .checked = 1'800'000'000};
    REQUIRE(save_learned_limit(file, "Main", 4));
    REQUIRE(save_find_check(file, main, works, 0));
    CHECK(load_find_check(file, main) == works);
    CHECK_FALSE(load_find_check(file, "dragon@65.21.224.123:22")); // another login
    // Both writers keep what the other wrote.
    REQUIRE(save_learned_limit(file, "Box", 8));
    CHECK(load_find_check(file, main) == works);
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 8}, {"Main", 4}});
    const SavedFindCheck walks{.works = false, .answer = "\"Command not found\", exit 1", .checked = 1'800'000'100};
    REQUIRE(save_find_check(file, "u1@u1.example:23", walks, 0));
    CHECK(load_find_check(file, "u1@u1.example:23") == walks);
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 8}, {"Main", 4}});
    // The limits' reader takes no find check for a server, nor a server called "find checks".
    REQUIRE(save_learned_limit(file, "find checks", 3));
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 8}, {"Main", 4}});
    CHECK(load_find_check(file, main) == works);

    // Dropped; and answers checked before the given time go with any save.
    REQUIRE(save_find_check(file, main, std::nullopt, 0));
    CHECK_FALSE(load_find_check(file, main));
    CHECK(load_find_check(file, "u1@u1.example:23") == walks);
    const SavedFindCheck later{.works = true, .answer = "GNU find", .checked = 1'800'000'200};
    REQUIRE(save_find_check(file, main, later, 1'800'000'150));
    CHECK_FALSE(load_find_check(file, "u1@u1.example:23"));
    CHECK(load_find_check(file, main) == later);
    CHECK(load_learned_limits(file) == std::map<std::string, int>{{"Box", 8}, {"Main", 4}});

    // Damaged entries are left out; a damaged file is none.
    REQUIRE(util::write_file_atomic(
        file, R"({"Main":4,"find checks":{"a@b:22":{"works":"yes","answer":"x","checked":1},"c@d:22":{"works":false,"answer":"x","checked":5}}})"));
    CHECK_FALSE(load_find_check(file, "a@b:22"));
    CHECK(load_find_check(file, "c@d:22") == SavedFindCheck{.works = false, .answer = "x", .checked = 5});
    REQUIRE(util::write_file_atomic(file, "not json"));
    CHECK_FALSE(load_find_check(file, "c@d:22"));

    // The first answer saved makes the file with gui.json's old limits (grab 0.17), as a limit
    // would (review G195).
    std::filesystem::remove(file);
    const std::map<std::string, int> before{{"Box", 3}};
    REQUIRE(save_find_check(file, main, works, 0, before));
    CHECK(load_learned_limits(file) == before);
    CHECK(load_find_check(file, main) == works);
    std::filesystem::remove_all(dir);
}