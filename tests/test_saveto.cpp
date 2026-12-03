// Save-to rules (saveto.hpp; SAVETO.md, chunk 1a): which rule covers a server path (the case table
// tests/saveto-cases.json, which the page's twin reads too), the sealed file in state_dir beside the
// pins and its changes one at a time under the settings lock (the runner's scratch APPDATA,
// test_main.cpp), the checks of a rule's folder and of its target on this PC, the login folder kept
// with a server's rules, and how rules follow grab's own renames and moves. Every path is made up.

#include "json.hpp"
#include "pins.hpp"
#include "saveto.hpp"
#include "server_files.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <cstddef>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace grab;
using saveto::Rule;
using saveto::Rules;
using saveto::Server;

namespace {

constexpr std::string_view sealed_header = "grab-saveto-sealed 1\n";
constexpr std::string_view sealed_purpose = "grab save-to rules";

// A folder of its own for each case, removed afterwards.
struct Dir {
    std::filesystem::path dir;
    std::filesystem::path file;
    explicit Dir(const std::string& name) {
        dir = std::filesystem::temp_directory_path() / name;
        file = dir / "saveto";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir);
    }
    ~Dir() {
        try {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
    // The files moved aside ("saveto.bad-..."), with what they hold.
    [[nodiscard]] std::vector<std::string> aside() const {
        std::vector<std::string> out;
        for (const auto& e : std::filesystem::directory_iterator(dir)) {
            if (util::path_to_utf8(e.path().filename()).starts_with("saveto.bad-")) out.push_back(util::read_file(e.path()).value_or("?"));
        }
        return out;
    }
};

Rule rule(std::string folder, std::string to) { return Rule{.folder = std::move(folder), .to = std::move(to)}; }

// `json` as grab seals the file.
std::string sealed(std::string_view json, std::string_view purpose = sealed_purpose, std::string_view header = sealed_header) {
    const auto data = util::protect_for_user(json, purpose);
    REQUIRE(data.has_value());
    return std::string(header) + data.value_or("");
}

// One change to the file: an add, which must work.
void add_to(const std::filesystem::path& file, const std::string& server, const std::string& folder, const std::string& to,
            const std::string& home = {}) {
    const auto done = saveto::update(file, [&](Rules& r) { return saveto::add(r, server, folder, to, home).transform([] { return true; }); });
    REQUIRE_MESSAGE(done.error.empty(), done.error);
    CHECK(done.changed);
}

std::vector<std::string> folders_of(const Rules& r, const std::string& server) {
    std::vector<std::string> out;
    if (const auto it = r.find(server); it != r.end()) {
        for (const Rule& x : it->second.rules) out.push_back(x.folder);
    }
    return out;
}

} // namespace

TEST_CASE("save-to rules: the case table, which the page's twin reads too (covering, the deepest, the login folder)") {
    const auto text = util::read_file(util::path_from_utf8(GRAB_SOURCE_DIR) / "tests" / "saveto-cases.json");
    REQUIRE(text.has_value());
    const auto doc = json::parse(text.value_or(""));
    REQUIRE(doc.has_value());
    const json::Value* cases = doc ? doc->find("cases") : nullptr;
    REQUIRE(cases != nullptr);
    REQUIRE(cases->items.size() >= 20);
    for (const json::Value& c : cases->items) {
        const std::string what = c.string_of("what").value_or("?");
        CAPTURE(what);
        Server s{.home = c.string_of("kept").value_or(""), .rules = {}};
        const json::Value* folders = c.find("rules");
        REQUIRE(folders != nullptr);
        for (std::size_t i = 0; i < folders->items.size(); ++i) s.rules.push_back(rule(folders->items[i].str, std::format("E:\\T{}", i)));
        const Rules rules{{"Main", s}};
        const std::string path = c.string_of("path").value_or("");
        const auto got = saveto::covering(rules, "Main", path, c.string_of("home").value_or(""));
        const json::Value* wins = c.find("wins");
        REQUIRE(wins != nullptr);
        if (wins->kind == json::Value::Kind::null) {
            CHECK_FALSE(got.has_value());
        } else {
            REQUIRE(got.has_value());
            CHECK(got.value_or(saveto::Covering{}).index == static_cast<std::size_t>(wins->number));
            CHECK(got.value_or(saveto::Covering{}).below == c.string_of("below").value_or("?"));
        }
        // Another server's rules never cover it.
        CHECK_FALSE(saveto::covering(rules, "Box", path, c.string_of("home").value_or("")).has_value());
    }
}

TEST_CASE("save-to rules: the file round-trips with each server's login folder, sealed; with no rule left it goes") {
    const Dir d("grab-test-saveto-file");
    CHECK(saveto::path_for(d.dir / "grab.conf").filename() == "saveto");
    CHECK(saveto::path_for(d.dir / "grab.conf").parent_path() == pins::path_for(d.dir / "grab.conf").parent_path());
    const auto none = saveto::load(d.file);
    CHECK(none.rules.empty());
    CHECK(none.damaged.empty());
    CHECK_FALSE(std::filesystem::exists(d.file));

    add_to(d.file, "Main", "downloads/tv", "E:\\Series", "/home/dragon");
    add_to(d.file, "Main", "/srv/media/film", R"(\\nas\media\Movies)");
    add_to(d.file, "Box", "sp ", "D:\\");
    const auto back = saveto::load(d.file);
    CHECK(back.damaged.empty());
    CHECK_FALSE(back.newer);
    CHECK(back.rules == Rules{{"Main", Server{.home = "/home/dragon", .rules = {rule("downloads/tv", "E:\\Series"), rule("/srv/media/film", "\\\\nas\\media\\Movies")}}},
                              {"Box", Server{.home = "", .rules = {rule("sp ", "D:\\")}}}});
    // Sealed for this Windows user: none of it readable in the file's bytes.
    const auto bytes = util::read_file(d.file).value_or("");
    CHECK(bytes.starts_with(sealed_header));
    for (const char* plain : {"downloads", "Series", "nas", "media", "dragon", "Main", "Box", "folder"}) CHECK(bytes.find(plain) == std::string::npos);

    // Removed one by one: the server's entry (its login folder with it) goes with its last rule,
    // the file with the last of all.
    for (const auto& [server, folder] : std::vector<std::pair<std::string, std::string>>{{"Main", "downloads/tv"}, {"Main", "/srv/media/film"}}) {
        const auto done = saveto::update(d.file, [&](Rules& r) -> std::expected<bool, std::string> { return saveto::remove(r, server, folder); });
        CHECK(done.changed);
    }
    CHECK(saveto::load(d.file).rules == Rules{{"Box", Server{.home = "", .rules = {rule("sp ", "D:\\")}}}});
    CHECK(saveto::update(d.file, [](Rules& r) -> std::expected<bool, std::string> { return saveto::remove(r, "Box", "sp "); }).changed);
    CHECK_FALSE(std::filesystem::exists(d.file));
    CHECK(saveto::load(d.file).rules.empty());
}

TEST_CASE("save-to rules: a file that can't be read is moved aside, and the rules start empty") {
    const Dir d("grab-test-saveto-damaged");
    const std::string good = R"({"version":1,"servers":{"Main":{"rules":[{"folder":"downloads/tv","to":"E:\\Series"}]}}})";
    const std::vector<std::pair<const char*, std::string>> cases{
        {"plain text", good},
        {"cut off", sealed(good).substr(0, 40)},
        {"another account's (another purpose's) seal", sealed(good, "grab pinned folders")},
        {"a pins file", sealed(R"({"version":1,"servers":{"Main":[{"path":"x"}]}})", "grab pinned folders", "grab-pins-sealed 1\n")},
        {"not JSON", sealed(R"({"version":1,"servers":)")},
        {"no version", sealed(R"({"servers":{}})")},
    };
    for (const auto& [what, bytes] : cases) {
        CAPTURE(what);
        REQUIRE(util::write_file_atomic(d.file, bytes));
        const auto loaded = saveto::load(d.file);
        CHECK(loaded.rules.empty());
        CHECK_FALSE(loaded.damaged.empty());
        REQUIRE_FALSE(loaded.aside.empty());
        CHECK(util::path_to_utf8(loaded.aside.filename()).starts_with("saveto.bad-"));
        CHECK_FALSE(std::filesystem::exists(d.file));
        CHECK(util::read_file(loaded.aside).value_or("") == bytes); // kept as it was
        std::filesystem::remove(loaded.aside);
    }
    // A change finds one too: moved aside, the change made from none, and it says so.
    REQUIRE(util::write_file_atomic(d.file, "damaged"));
    const auto done = saveto::update(d.file, [](Rules& r) { return saveto::add(r, "Main", "x", "E:\\X").transform([] { return true; }); });
    CHECK(done.changed);
    CHECK_FALSE(done.unread);
    CHECK(done.damaged == "it isn't a file of grab's save-to rules");
    CHECK(util::path_to_utf8(done.aside.filename()).starts_with("saveto.bad-"));
    CHECK(d.aside() == std::vector<std::string>{"damaged"});
    CHECK(folders_of(saveto::load(d.file).rules, "Main") == std::vector<std::string>{"x"});

    // Held by another program with no sharing: not read at all, left alone, the change refused.
    const auto kept = util::read_file(d.file).value_or("");
    HANDLE h = CreateFileW(d.file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    const auto held = saveto::load(d.file);
    CHECK_FALSE(held.damaged.empty());
    CHECK(held.aside.empty());
    const auto refused = saveto::update(d.file, [](Rules& r) { return saveto::add(r, "Main", "y", "E:\\Y").transform([] { return true; }); });
    CloseHandle(h);
    CHECK_FALSE(refused.changed);
    CHECK(refused.unread);
    CHECK(refused.error.starts_with(saveto::cant_save));
    CHECK(util::read_file(d.file).value_or("") == kept); // never replaced
}

TEST_CASE("save-to rules: a newer grab's file is read as far as it can be and never written over") {
    const Dir d("grab-test-saveto-newer");
    const std::string bytes = sealed(
        R"({"version":2,"servers":{"Main":{"home":"/home/u","colour":"red","rules":[{"folder":"tv","to":"E:\\TV","kind":"x"}]}},"groups":[]})");
    REQUIRE(util::write_file_atomic(d.file, bytes));
    const auto loaded = saveto::load(d.file);
    CHECK(loaded.newer);
    CHECK(loaded.damaged.empty());
    CHECK(loaded.rules == Rules{{"Main", Server{.home = "/home/u", .rules = {rule("tv", "E:\\TV")}}}});
    // A change is refused, plainly, and the file stays byte for byte.
    auto done = saveto::update(d.file, [](Rules& r) { return saveto::add(r, "Main", "b", "E:\\B").transform([] { return true; }); });
    CHECK_FALSE(done.changed);
    CHECK(done.error == saveto::newer_text);
    CHECK(done.rules == loaded.rules);
    done = saveto::update(d.file, [](Rules& r) -> std::expected<bool, std::string> { return saveto::forget_server(r, "Main"); });
    CHECK(done.error == saveto::newer_text);
    CHECK(util::read_file(d.file).value_or("") == bytes);
    // One that changes nothing says nothing.
    done = saveto::update(d.file, [](Rules& r) -> std::expected<bool, std::string> { return saveto::forget_server(r, "Box"); });
    CHECK(done.error.empty());
    CHECK_FALSE(done.changed);
    CHECK(d.aside().empty());
}

TEST_CASE("save-to rules: entries that can't be rules are left out; a server's past 100, a folder twice and a bad login folder too") {
    const Dir d("grab-test-saveto-entries");
    std::string many;
    for (int i = 0; i < 105; ++i) many += std::format(R"({}{{"folder":"d{}","to":"E:\\D{}"}})", i == 0 ? "" : ",", i, i);
    REQUIRE(util::write_file_atomic(
        d.file,
        sealed(std::format(
            R"({{"version":1,"servers":{{"Main":{{"home":"/home/u","rules":[{{"folder":"ok","to":"E:\\Ok"}},{{"folder":"no target"}},)"
            R"({{"to":"E:\\No folder"}},{{"folder":"","to":"E:\\Top"}},{{"folder":"~","to":"E:\\Home"}},{{"folder":"/","to":"E:\\Root"}},)"
            R"({{"folder":"/home/u","to":"E:\\Login"}},{{"folder":"a\u0001b","to":"E:\\C"}},{{"folder":"rel","to":"relative"}},)"
            R"({{"folder":"dev","to":"E:\\CON"}},{{"folder":7,"to":"E:\\7"}},"x",{{"folder":"ok","to":"E:\\Twice"}},)"
            R"({{"folder":"norm","to":"E:/a/./b/../Norm/"}}]}},"":{{"rules":[{{"folder":"x","to":"E:\\X"}}]}},"Empty":{{"rules":[]}},)"
            R"("Home":{{"home":"relative","rules":[{{"folder":"h","to":"E:\\H"}}]}},"Box":{{"rules":[{}]}},"Bad":"x"}}}})",
            many))));
    const auto loaded = saveto::load(d.file);
    CHECK(loaded.damaged.empty());
    // The login folder spelled whole is the whole server once it is known; the target in its one spelling.
    CHECK(loaded.rules.at("Main") == Server{.home = "/home/u", .rules = {rule("ok", "E:\\Ok"), rule("norm", "E:\\a\\Norm")}});
    CHECK(loaded.rules.at("Home") == Server{.home = "", .rules = {rule("h", "E:\\H")}}); // not a server path: not kept
    CHECK(loaded.rules.at("Box").rules.size() == saveto::max_per_server);
    CHECK(loaded.rules.at("Box").rules.back().folder == "d99");
    CHECK(loaded.rules.size() == 3);
}

TEST_CASE("save-to rules: two writers take the lock in turn, each from the file as it is then") {
    const Dir d("grab-test-saveto-writers");
    constexpr int each = 40;
    const auto writer = [&](const std::string& server) {
        for (int i = 0; i < each; ++i) {
            const auto done = saveto::update(d.file, [&](Rules& r) {
                return saveto::add(r, server, std::format("folder {}", i), std::format("E:\\{}\\{}", server, i)).transform([] { return true; });
            });
            CHECK(done.error.empty());
        }
    };
    {
        std::jthread a(writer, "Main");
        std::jthread b(writer, "Box");
    }
    const auto loaded = saveto::load(d.file);
    REQUIRE(loaded.rules.contains("Main"));
    REQUIRE(loaded.rules.contains("Box"));
    // None lost: each change started from the other's.
    CHECK(loaded.rules.at("Main").rules.size() == each);
    CHECK(loaded.rules.at("Box").rules.size() == each);
}

TEST_CASE("save-to rules: add one per folder however spelled, 100 per server, the folder's limits; never the whole server") {
    Rules r;
    REQUIRE(saveto::add(r, "Main", "downloads/tv", "E:\\Series"));
    REQUIRE(saveto::add(r, "Main", "/srv/movies", "E:\\Movies"));
    REQUIRE(saveto::add(r, "Main", "downloads/tv/anime", "E:\\Anime")); // a deeper rule
    CHECK(folders_of(r, "Main") == std::vector<std::string>{"downloads/tv", "/srv/movies", "downloads/tv/anime"});
    // A rule there already: the same spelling, "." and a trailing '/', and with the login folder
    // known the absolute spelling; said by the folder's name and the rule's target.
    CHECK(saveto::add(r, "Main", "downloads/tv", "E:\\Other").error_or("") == "tv already saves to E:\\Series.");
    CHECK(saveto::add(r, "Main", "downloads/./tv/", "E:\\Other").error_or("") == "tv already saves to E:\\Series.");
    CHECK(saveto::add(r, "Main", "/srv//movies", "E:\\Other").error_or("") == "movies already saves to E:\\Movies.");
    CHECK(saveto::add(r, "Main", "/home/u/downloads/tv", "E:\\Other", "/home/u").error_or("") == "tv already saves to E:\\Series.");
    // Without the login folder the two spellings can't be compared: another rule.
    Rules apart = r;
    apart.at("Main").home.clear();
    CHECK(saveto::add(apart, "Main", "/home/u/downloads/tv", "E:\\Other").has_value());
    // Another server's own.
    CHECK(saveto::add(r, "Box", "downloads/tv", "E:\\Box").has_value());
    CHECK(folders_of(r, "Main").size() == 3);

    // 100 per server.
    Rules full;
    for (std::size_t i = 0; i < saveto::max_per_server; ++i) REQUIRE(saveto::add(full, "Main", std::format("d{}", i), "E:\\D"));
    CHECK(saveto::add(full, "Main", "one more", "E:\\D").error_or("") == "A server holds 100 save-to rules: remove one first.");
    CHECK(saveto::add(full, "Box", "one more", "E:\\D").has_value());

    // The whole server: its top, the login folder "~" or spelled whole once known, "/" and spellings
    // of them. Save to is its folder.
    Rules q;
    for (const std::string& top : {std::string(), std::string("~"), std::string("/"), std::string("."), std::string("a/.."),
                                   std::string("/.."), std::string("//")}) {
        CAPTURE(top);
        CHECK(saveto::add(q, "Main", top, "E:\\X").error_or("") == "That's the whole server: Save to in Browse decides for it.");
    }
    CHECK(saveto::add(q, "Main", "/home/u", "E:\\X", "/home/u").error_or("") == "That's the whole server: Save to in Browse decides for it.");
    CHECK(saveto::add(q, "Main", "/home/u/", "E:\\X", "/home/u").error_or("") == "That's the whole server: Save to in Browse decides for it.");
    CHECK(saveto::add(q, "Main", "/home/u", "E:\\X").has_value()); // not known: just a folder
    // A path: at most 4 KiB, no control character or NUL, UTF-8.
    CHECK(saveto::add(q, "Main", std::string(saveto::max_folder_bytes + 1, 'a'), "E:\\X").error_or("") ==
          "That folder's path is too long for a save-to rule (at most 4 KiB).");
    CHECK(saveto::add(q, "Main", std::string(saveto::max_folder_bytes, 'a'), "E:\\X").has_value());
    for (const std::string& bad : {std::string("a\nb"), std::string("a\0b", 3), std::string("a\x7F"), std::string("\x1F")}) {
        CHECK(saveto::add(q, "Main", bad, "E:\\X").error_or("") == "That folder's path holds a control character, so it can't have a save-to rule.");
    }
    CHECK(saveto::add(q, "Main", "caf\xE9", "E:\\X").error_or("") == "That folder's path isn't UTF-8, so it can't have a save-to rule.");
    CHECK(saveto::add(q, "Main", "caf‛E9 ␊", "E:\\X").has_value()); // grab's form of such names
    // A target refused: nothing added.
    CHECK(saveto::add(q, "Main", "fine", "E:\\a?b").error_or("") == "\"E:\\a?b\" can't be a folder on this PC: a name can't hold ?");
    CHECK(saveto::find(q, "Main", "fine") == std::nullopt);
    CHECK(folders_of(q, "Main").size() == 3);
}

TEST_CASE("save-to rules: change a rule's target, remove it however spelled; Undo's add puts it back") {
    Rules r;
    REQUIRE(saveto::add(r, "Main", "downloads/tv", "E:\\Series"));
    REQUIRE(saveto::add(r, "Main", "film", "E:\\Movies"));
    // Change: a new target, in its one spelling; the same one or no rule there changes nothing; a
    // bad one is refused and the rule stays.
    CHECK(saveto::change(r, "Main", "downloads/./tv/", "F:/Series/").value_or(false));
    CHECK(r.at("Main").rules[0] == rule("downloads/tv", "F:\\Series"));
    CHECK_FALSE(saveto::change(r, "Main", "downloads/tv", "F:\\Series").value_or(true));
    CHECK_FALSE(saveto::change(r, "Main", "nope", "F:\\X").value_or(true));
    CHECK_FALSE(saveto::change(r, "Box", "downloads/tv", "F:\\X").value_or(true));
    CHECK(saveto::change(r, "Main", "downloads/tv", "F:\\CON\\x").error_or("") ==
          "\"F:\\CON\\x\" can't be a folder on this PC: CON is a name Windows keeps for a device");
    CHECK(r.at("Main").rules[0].to == "F:\\Series");

    // Remove, however spelled; Undo sends the add with the old values.
    const Rule was = r.at("Main").rules[1];
    CHECK(saveto::remove(r, "Main", "./film"));
    CHECK_FALSE(saveto::remove(r, "Main", "film"));
    REQUIRE(saveto::add(r, "Main", was.folder, was.to));
    CHECK(r.at("Main").rules == std::vector<Rule>{rule("downloads/tv", "F:\\Series"), rule("film", "E:\\Movies")});
    // The server's entry goes with its last rule, its login folder with it.
    r.at("Main").home = "/home/u";
    CHECK(saveto::remove(r, "Main", "downloads/tv"));
    CHECK(saveto::remove(r, "Main", "film"));
    CHECK(r.empty());
}

TEST_CASE("save-to rules: a target is a full folder path Windows can make, in one spelling") {
    const auto ok = [](std::string_view typed) { return saveto::target_of(typed).value_or("refused: " + saveto::target_of(typed).error_or("")); };
    // Drives and shares, either slash, "." and ".." taken away, no separator at the end but a root's.
    CHECK(ok("E:\\Series") == "E:\\Series");
    CHECK(ok("  e:/Series/  ") == "e:\\Series");
    CHECK(ok("E:\\a\\.\\b\\..\\\\Series\\") == "E:\\a\\Series");
    CHECK(ok("E:\\") == "E:\\");
    CHECK(ok("E:/") == "E:\\");
    CHECK(ok("E:\\..\\x") == "E:\\x"); // ".." above the root is the root
    CHECK(ok("\\\\nas\\media\\Series") == "\\\\nas\\media\\Series");
    CHECK(ok("//nas/media/") == "\\\\nas\\media");
    CHECK(ok("\\\\nas\\media\\..\\x") == "\\\\nas\\media\\x"); // never above the share
    CHECK(ok("E:\\Séries ☂\\Lioness S03.1080p") == "E:\\Séries ☂\\Lioness S03.1080p");
    CHECK(ok("E:\\a.b c") == "E:\\a.b c");

    const auto why = [](std::string_view typed) { return saveto::target_of(typed).error_or(""); };
    // Not a full path.
    for (const char* not_full : {"", "   ", "Series", "E:", "E:Series", R"(\Series)", "/Series", R"(.\x)", R"(..\x)", R"(\\nas)", R"(\\nas\)",
                                 R"(\\\x)", R"(1:\x)", R"(\\..\x)"}) {
        CAPTURE(not_full);
        CHECK(why(not_full).ends_with("is not a full folder path. Use something like E:\\Series."));
    }
    CHECK(why("Series") == "\"Series\" is not a full folder path. Use something like E:\\Series.");
    // Windows' own forms.
    for (const char* form : {R"(\\?\E:\Series)", R"(\\.\E:\Series)", "//?/E:/Series", R"(\\?\UNC\nas\media)"}) {
        CAPTURE(form);
        CHECK(why(form) == std::format("\"{}\" is a form Windows keeps for itself: use a plain folder path, such as E:\\Series.", form));
    }
    // Characters Windows can't have in a name, a ':' but the drive's.
    for (const char c : std::string_view("<>\"|?*")) {
        const std::string typed = std::format("E:\\Series{}", c);
        CHECK(why(typed) == std::format("\"{}\" can't be a folder on this PC: a name can't hold {}", typed, c));
    }
    CHECK(why("E:\\a\tb") == "\"E:\\a\tb\" can't be a folder on this PC: a name can't hold a control character");
    CHECK(why("E:\\a:b") == "\"E:\\a:b\" can't be a folder on this PC: a name can't hold :");
    CHECK(why("\\\\nas:1\\media") == "\"\\\\nas:1\\media\" can't be a folder on this PC: a name can't hold :");
    // Device names, before any extension and in any case; a last period or space.
    for (const char* dev : {"CON", "nul", "Aux.txt", "COM1", "lpt9.x", "CONIN$", "COM¹"}) {
        const std::string typed = std::format(R"(E:\Media\{}\x)", dev);
        CHECK(why(typed) == std::format("\"{}\" can't be a folder on this PC: {} is a name Windows keeps for a device", typed, dev));
    }
    CHECK(ok("E:\\CONSOLE\\COM10\\nul_") == "E:\\CONSOLE\\COM10\\nul_");
    for (const char* end : {R"(E:\Series.)", R"(E:\Series \x)", R"(E:\a\...)", R"(\\nas\media.\x)", R"(\\nas\media \x)"}) {
        CAPTURE(end);
        CHECK(why(end) == std::format("\"{}\" can't be a folder on this PC: a name can't end in a period or a space", end));
    }
    // Its limits.
    CHECK(why("E:\\" + std::string(saveto::max_target_bytes, 'a')) == "That folder's path on this PC is too long (at most 4 KiB).");
    CHECK(why("E:\\caf\xE9") == "That folder's path on this PC isn't text (UTF-8).");
}

TEST_CASE("save-to rules: a target that is an existing file is refused when the rule is made; a folder, or none yet, is fine") {
    const Dir d("grab-test-saveto-target");
    const auto file = d.dir / "Series.txt";
    std::ofstream(file, std::ios::binary) << "x";
    const std::string file_text = util::path_to_utf8(file);
    CHECK(saveto::check_target(file_text).error_or("") == std::format("{} is a file, not a folder.", file_text));
    CHECK(saveto::check_target(util::path_to_utf8(d.dir)).value_or("") == util::path_to_utf8(d.dir));
    CHECK(saveto::check_target(util::path_to_utf8(d.dir / "not yet" / "made")).has_value());
    // What target_of refuses, check_target refuses first, asking nothing.
    CHECK(saveto::check_target("E:\\a?b").error_or("") == "\"E:\\a?b\" can't be a folder on this PC: a name can't hold ?");
    // target_of alone never asks the disk: the file passes it.
    CHECK(saveto::target_of(file_text).has_value());
}

TEST_CASE("save-to rules: the login folder kept with a server's rules: by an add, replaced by another, dropped by an Edit, gone with the last rule") {
    Rules r;
    // Not known: none kept; the matching by spellings only.
    REQUIRE(saveto::add(r, "Main", "downloads/tv", "E:\\Series"));
    CHECK(r.at("Main").home.empty());
    CHECK(saveto::home_of(r, "Main") == "");
    CHECK_FALSE(saveto::covering(r, "Main", "/home/u/downloads/tv/x").has_value());
    // Learned (Browse asked the account): kept once, then the command and the window without it
    // match by it.
    CHECK(saveto::set_home(r, "Main", "/home/u"));
    CHECK_FALSE(saveto::set_home(r, "Main", "/home/u")); // the same: nothing to write
    CHECK_FALSE(saveto::set_home(r, "Main", ""));
    CHECK(saveto::home_of(r, "Main") == "/home/u");
    CHECK(saveto::home_of(r, "Main", "/home/v") == "/home/v"); // the one known now first
    CHECK(saveto::covering(r, "Main", "/home/u/downloads/tv/x") == saveto::Covering{.index = 0, .below = "x"});
    // Another one learned replaces it.
    CHECK(saveto::set_home(r, "Main", "/home/v"));
    CHECK(r.at("Main").home == "/home/v");
    // Only for a server with rules.
    CHECK_FALSE(saveto::set_home(r, "Box", "/home/b"));
    CHECK_FALSE(r.contains("Box"));
    // An add with the login folder known keeps it with the server.
    REQUIRE(saveto::add(r, "Box", "x", "E:\\X", "/home/b"));
    CHECK(r.at("Box").home == "/home/b");
    // An Edit to another login: dropped, its rules kept.
    CHECK(saveto::forget_home(r, "Main"));
    CHECK_FALSE(saveto::forget_home(r, "Main"));
    CHECK(r.at("Main") == Server{.home = "", .rules = {rule("downloads/tv", "E:\\Series")}});
    // Gone with the server's last rule.
    CHECK(saveto::remove(r, "Box", "x"));
    CHECK_FALSE(r.contains("Box"));
    // A Remove, or an Add of a name left with rules: the server's rules go, the others' stay.
    REQUIRE(saveto::add(r, "Box", "y", "E:\\Y", "/home/b"));
    CHECK(saveto::forget_server(r, "Box"));
    CHECK_FALSE(saveto::forget_server(r, "Box"));
    CHECK(r == Rules{{"Main", Server{.home = "", .rules = {rule("downloads/tv", "E:\\Series")}}}});
}

TEST_CASE("save-to rules: grab's renames and moves carry a rule and the rules below it; a copy leaves them; tv2 isn't below tv") {
    Rules r;
    for (const char* folder : {"downloads/tv", "downloads/tv/Season 1", "downloads/tv2", "other"}) REQUIRE(saveto::add(r, "Main", folder, "E:\\X"));
    REQUIRE(saveto::change(r, "Main", "downloads/tv/Season 1", "E:\\S1"));
    REQUIRE(saveto::add(r, "Box", "downloads/tv", "E:\\Box"));
    const Rules before = r;
    // A rename (filesRename): the folder and the rule below it, each keeping its target; the
    // absolute spelling of `from` with the kept login folder.
    r.at("Main").home = "/home/u";
    CHECK(saveto::follow(r, "Main", "", std::vector<pins::Moved>{{.from = "/home/u/downloads/tv", .to = "downloads/shows"}}));
    CHECK(r.at("Main").rules == std::vector<Rule>{rule("downloads/shows", "E:\\X"), rule("downloads/shows/Season 1", "E:\\S1"),
                                                  rule("downloads/tv2", "E:\\X"), rule("other", "E:\\X")});
    CHECK(r.at("Box") == before.at("Box")); // another server's stay
    // A move's both runs (filesPaste): the first run's place, and Keep both's "tv (2)" from the
    // second, which reaches only the backend.
    const std::vector<server_files::Item> items{{.from = "downloads/shows", .to = "/srv/shows", .choice = {}},
                                                {.from = "other", .to = "/srv/other", .choice = {}}};
    const std::vector<server_files::Item> again{{.from = "other", .to = "/srv/other", .choice = {}}};
    const auto moves = pins::moved_by_paste(false, items, std::vector<std::string>{"/srv/shows", ""}, again,
                                            std::vector<std::string>{"/srv/other (2)"});
    CHECK(saveto::follow(r, "Main", "/home/u", moves));
    CHECK(folders_of(r, "Main") == std::vector<std::string>{"/srv/shows", "/srv/shows/Season 1", "downloads/tv2", "/srv/other (2)"});
    // A copy of the same: nothing to follow.
    const Rules now = r;
    CHECK(pins::moved_by_paste(true, items, std::vector<std::string>{"/srv/x", "/srv/y"}, again, {}).empty());
    CHECK_FALSE(saveto::follow(r, "Main", "/home/u", pins::moved_by_paste(true, items, std::vector<std::string>{"/srv/x", "/srv/y"}, again, {})));
    // Nothing to follow: a rename that changed nothing, a place that didn't go, a folder no rule
    // is at or below ("tv" for "tv2"), the login folder or "/", another server.
    for (const pins::Moved& m : std::vector<pins::Moved>{{.from = "/srv/shows", .to = "/srv/./shows/"},
                                                         {.from = "/srv/shows", .to = ""},
                                                         {.from = "downloads/tv", .to = "downloads/x"},
                                                         {.from = "", .to = "x"},
                                                         {.from = "/home/u", .to = "/home/x"},
                                                         {.from = "/", .to = "/x"}}) {
        CAPTURE(m.from);
        CHECK_FALSE(saveto::follow(r, "Main", "/home/u", std::vector<pins::Moved>{m}));
    }
    CHECK_FALSE(saveto::follow(r, "Gone", "", std::vector<pins::Moved>{{.from = "a", .to = "b"}}));
    CHECK(r == now);
    // Two rules that end at one folder: the earlier stays, with its target.
    Rules two;
    REQUIRE(saveto::add(two, "Main", "in/x", "E:\\In"));
    REQUIRE(saveto::add(two, "Main", "/home/u/x", "E:\\Mine"));
    CHECK(saveto::follow(two, "Main", "/home/u", std::vector<pins::Moved>{{.from = "in/x", .to = "x"}}));
    CHECK(two.at("Main").rules == std::vector<Rule>{rule("x", "E:\\In")});
}

TEST_CASE("save-to rules: where a path is after grab's moves (pins::moved_path, shared with the pins)") {
    const std::vector<pins::Moved> moves{{.from = "a", .to = "z/a/"}, {.from = "a/b", .to = "q"}, {.from = "d", .to = "d"}};
    CHECK(pins::moved_path("a", "", moves) == std::optional<std::string>("z/a"));
    CHECK(pins::moved_path("a/x/y", "", moves) == std::optional<std::string>("z/a/x/y"));
    CHECK(pins::moved_path("a/b/c", "", moves) == std::optional<std::string>("q/c")); // the deepest
    CHECK(pins::moved_path("ab", "", moves) == std::nullopt);
    CHECK(pins::moved_path("d/x", "", moves) == std::nullopt); // stayed where it was
    CHECK(pins::moved_path("/home/u/a/x", "/home/u", moves) == std::optional<std::string>("z/a/x"));
    CHECK(pins::moved_path("/home/u/a/x", "", moves) == std::nullopt);
    // Made ready once for a whole follow: canonical `from`s, `to` without its last '/', and none
    // that stayed, went nowhere, or left the login folder or "/".
    const std::vector<pins::Moved> more{{.from = "/home/u/a/", .to = "z/a/"}, {.from = "d", .to = "./d"}, {.from = "e", .to = ""},
                                        {.from = "", .to = "y"}, {.from = "/", .to = "y"}, {.from = "a//b", .to = "q"}};
    const auto canon = pins::ready(more, "/home/u");
    CHECK(canon == std::vector<pins::Ready>{{.from = "/home/u/a", .to = "z/a"}, {.from = "/home/u/a/b", .to = "q"}});
    CHECK(pins::moved_path("a/b/c", "/home/u", std::span<const pins::Ready>(canon)) == std::optional<std::string>("q/c"));
}
