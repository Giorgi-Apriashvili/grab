#include "local_name.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace grab;

TEST_CASE("remote names as rclone writes them on Windows") {
    // Every pair is what rclone 1.75.1 wrote for the same Linux file name (2026-10-19; over SFTP
    // from Main 2026-10-22, review G24: rclone's own replacements in a server name), but the
    // device names, which grab gives a "_".
    const std::vector<std::pair<std::string, std::string>> rclone{
        {"..\\escaped.bin", "..＼escaped.bin"},
        {"..\\..\\AppData\\Roaming\\x.bin", "..＼..＼AppData＼Roaming＼x.bin"},
        {"C:\\Windows\\Temp\\x.bin", "C：＼Windows＼Temp＼x.bin"},
        {"\\\\server\\share\\x.bin", "＼＼server＼share＼x.bin"},
        {"a:b.txt", "a：b.txt"},
        {"x?y*z\"<>|.txt", "x？y＊z＂＜＞｜.txt"},
        {"ctl\x01" "char.txt", "ctl␁char.txt"},
        {"tab\there.txt", "tab␉here.txt"},
        {"trailing.", "trailing．"},
        {"trailing ", "trailing␠"},
        {"two  ", "two ␠"},
        {"twodots..", "twodots.．"},
        {"dotspace. ", "dotspace.␠"},
        {"full＼width.txt", "full‛＼width.txt"},
        {"fullq＂.txt", "fullq‛＂.txt"},
        {"colon：ful.txt", "colon‛：ful.txt"},
        {"quote‛char.txt", "quote‛‛char.txt"},
        {"enddot．", "enddot‛．"},
        {"endspace␠", "endspace‛␠"},
        {"mid．dot.txt", "mid．dot.txt"},
        {"mid␠space.txt", "mid␠space.txt"},
        {"ctlpic␁.txt", "ctlpic␁.txt"},
        {"del\x7F" "char.txt", "del\x7F" "char.txt"},
        {" lead.txt", " lead.txt"},
        {"bad\xFF" "byte.txt", "bad‛FFbyte.txt"},
        {"normal.txt", "normal.txt"},
        {"console.txt", "console.txt"},
        {"AC／DC.txt", "AC／DC.txt"},
        {"del␡.txt", "del\x7F.txt"},
        {"．", "．"},
        {"．．", "．．"},
        {"‛．", "‛．"},
        {"‛．．", "‛‛．‛．"},
        {"q‛／.txt", "q‛／.txt"},
        {"q‛‛.txt", "q‛‛.txt"},
        {"x‛．", "x‛‛‛．"},
        {"a‛＼b.txt", "a‛‛‛＼b.txt"},
        {"ends‛", "ends‛‛"},
        {"‛plain.txt", "‛‛plain.txt"},
        {"lt＜gt＞.txt", "lt‛＜gt‛＞.txt"},
        {"␀zero.txt", "␀zero.txt"},
    };
    for (const auto& [remote, local] : rclone) {
        INFO(remote);
        CHECK(local::name(remote) == local);
    }
    CHECK(local::name(".") == "．");
    CHECK(local::name("..") == "．．");
    CHECK(local::name("\xED\xA0\x80") == "‛ED‛A0‛80"); // a surrogate isn't UTF-8: byte by byte
    CHECK(local::name("cut\xC3") == "cut‛C3");
    CHECK(local::name("Ünïcödé ✓.mkv") == "Ünïcödé ✓.mkv");
}

TEST_CASE("Windows device names get an underscore") {
    CHECK(local::name("CON") == "CON_");
    CHECK(local::name("nul.txt") == "nul_.txt");
    CHECK(local::name("COM1.log") == "COM1_.log");
    CHECK(local::name("lpt9") == "lpt9_");
    CHECK(local::name("Con.tar.gz") == "Con_.tar.gz");
    CHECK(local::name("AUX") == "AUX_");
    CHECK(local::name("prn.") == "prn．"); // its trailing dot is encoded: no device
    CHECK(local::name("COM¹") == "COM¹_");
    CHECK(local::name("CONIN$") == "CONIN$_");
    CHECK(local::name("COM10") == "COM10");
    CHECK(local::name("console.txt") == "console.txt");
    CHECK(local::is_device("con .txt")); // Windows ignores the spaces before the extension
    CHECK_FALSE(local::is_device("conn"));
}

TEST_CASE("names shaped like 8.3 short names get an underscore (G167)") {
    // On a volume that makes short names, "REPORT~1.DOC" also names "Report for the board.docx".
    CHECK(local::name("REPORT~1.DOC") == "REPORT~1_.DOC");
    CHECK(local::name("repor~12.doc") == "repor~12_.doc");
    CHECK(local::name("report~12.doc") == "report~12.doc"); // 9 before the period: never short
    CHECK(local::name("PROGRA~1") == "PROGRA~1_");
    CHECK(local::name("AB12C3~1.TXT") == "AB12C3~1_.TXT");
    CHECK(local::name("a~1") == "a~1_");
    CHECK(local::name("REPORT~1.DOCX") == "REPORT~1.DOCX"); // a short name's extension has 3
    CHECK(local::name("LONGNAME~1.TXT") == "LONGNAME~1.TXT"); // and its name 8
    CHECK(local::name("~1.txt") == "~1.txt");
    CHECK(local::name("a~b.txt") == "a~b.txt");
    CHECK(local::name("a~1.tar.gz") == "a~1.tar.gz");
    CHECK(local::name("Ä~1.txt") == "Ä~1.txt"); // Windows makes them of ASCII
    CHECK(local::is_short_name("x~9"));
}

TEST_CASE("bidi controls are dropped from a saved name and shown as marks (G51)") {
    CHECK(local::name("invoice\u202Efdp.exe") == "invoicefdp.exe");
    CHECK(local::name("a\u2066b\u2069\u200F\u061C.txt") == "ab.txt");
    CHECK(local::name("\u202E") == "_");
    CHECK(local::name("end.\u202E") == "end．"); // what's left is encoded as a whole
    CHECK(local::name("\u202E..") == "．．");
    CHECK(local::name("bad\xFF\u202E") == "bad‛FF");
    CHECK(local::bidi_visible("invoice\u202Efdp.exe") == "invoice⟨U+202E⟩fdp.exe");
    CHECK(local::bidi_visible("a\u200Eb\xFF") == "a⟨U+200E⟩b\xFF");
    CHECK(local::bidi_visible("plain ✓") == "plain ✓");
    CHECK(local::bidi_visible("Bo\u200Bx \uFEFF\u200C") == "Bo\u27E8U+200B\u27E9x \u27E8U+FEFF\u27E9\u200C");
}

TEST_CASE("local paths compared as Windows does") {
    CHECK(local::key(util::path_from_utf8("C:\\dl\\a.bin.GRABPART")) == local::key(util::path_from_utf8("c:\\DL\\A.bin.grabpart")));
    CHECK(local::key(util::path_from_utf8("C:\\dl\\Ünï.txt")) == local::key(util::path_from_utf8("C:\\dl\\üNÏ.TXT")));
    CHECK(local::key(util::path_from_utf8("C:\\dl\\a.bin")) != local::key(util::path_from_utf8("C:\\dl\\a.bin.grabpart")));
}

TEST_CASE("one folder spelled two ways is one place for a download") {
    // The window takes the Save-to folder as typed, normalized (review G44).
    const auto typed = util::path_from_utf8("d:/Media/").lexically_normal();
    const auto picked = util::path_from_utf8("D:\\media");
    CHECK(local::key(typed / "big.bin") == local::key(picked / "BIG.bin"));
    CHECK(local::key(typed / local::relative("Season 1")) == local::key(picked / "season 1"));
}

TEST_CASE("a remote path never leaves the download folder") {
    const std::filesystem::path dest = util::path_from_utf8("C:\\Users\\me\\Downloads");
    // Below dest, and every part a plain name that Windows reads as written.
    auto inside = [&](const std::string& remote) {
        INFO(remote);
        const auto rel = local::relative(remote);
        REQUIRE_FALSE(rel.empty());
        CHECK_FALSE(rel.has_root_name());
        CHECK_FALSE(rel.has_root_directory());
        for (const auto& part : rel) {
            CHECK(part != ".");
            CHECK(part != "..");
            CHECK(util::path_to_utf8(part).find_first_of("\\/:") == std::string::npos);
        }
        const auto r = (dest / rel).lexically_normal().lexically_relative(dest);
        CHECK(r == rel);
    };
    // The user's case, and the absolute, network, stream and drive-relative ones.
    for (const char* remote : {"..\\escaped.bin", "..\\..\\AppData\\Roaming\\x.bin", "C:\\Windows\\Temp\\x.bin",
                               "\\\\server\\share\\x.bin", "\\\\?\\C:\\x.bin", "\\x.bin", "C:x.bin", "notes.txt:hidden",
                               "../../x.bin", "./x", "..\\up/inner.txt", "a/../../b", "...", ". .", "CON", "trailing. "}) {
        inside(remote);
    }
    CHECK(dest / local::relative("..\\escaped.bin") == dest / util::path_from_utf8("..＼escaped.bin"));
    CHECK(local::relative("../x") == util::path_from_utf8("．．") / "x");
    CHECK(local::relative("season 1//e01.mkv") == std::filesystem::path("season 1") / "e01.mkv");
    CHECK(local::relative("/abs/path") == std::filesystem::path("abs") / "path");
    CHECK(local::relative("").empty());
    CHECK(local::relative("///").empty());
    CHECK(local::relative("a:b/CON/c?.txt") == util::path_from_utf8("a：b") / "CON_" / util::path_from_utf8("c？.txt"));
}

TEST_CASE("a replacement character for what Windows can't take (SETTINGS.md decision 4)") {
    const local::Mapping under{.replace = "_"};
    // The nine reserved characters and control characters become it; names given in grab's form
    // (a control character as its symbol, rclone's ／ as the '/' it stands for, ‛／ a real ／).
    const std::vector<std::pair<std::string, std::string>> replaced{
        {"a:b.txt", "a_b.txt"},
        {"x?y*z\"<>|.txt", "x_y_z____.txt"},
        {"..\\escaped.bin", ".._escaped.bin"},
        {R"(C:\Windows\Temp\x.bin)", "C__Windows_Temp_x.bin"},
        {R"(\\server\share\x.bin)", "__server_share_x.bin"},
        {"tab\there.txt", "tab_here.txt"},
        {"ctl\x01" "char.txt", "ctl_char.txt"},
        {"ctl␁sym.txt", "ctl_sym.txt"},
        {"␀zero.txt", "_zero.txt"},
        {"AC／DC.txt", "AC_DC.txt"},
        {"AC‛／DC.txt", "AC／DC.txt"},
        // The rest as the look-alikes make it, without rclone's ‛ before what is already in a name.
        {"colon：ful.txt", "colon：ful.txt"},
        {"quote‛‛char.txt", "quote‛char.txt"},
        {"trailing.", "trailing．"},
        {"trailing ", "trailing␠"},
        {"what?", "what_"},
        {"del\x7F" "char.txt", "del\x7F" "char.txt"},
        {"bad\xFF" "byte.txt", "bad‛FFbyte.txt"},
        {" lead.txt", " lead.txt"},
        {"Ünïcödé ✓.mkv", "Ünïcödé ✓.mkv"},
        {"invoice\u202Efdp.exe", "invoicefdp.exe"},
        {"\u202E", "_"},
        {".", "．"},
        {"..", "．．"},
        // Device and 8.3-shaped names keep their "_", after the replacement too.
        {"CON", "CON_"},
        {"nul.txt", "nul_.txt"},
        {"REPORT~1.DOC", "REPORT~1_.DOC"},
        {"CON:", "CON_"},
    };
    for (const auto& [remote, local] : replaced) {
        INFO(remote);
        CHECK(local::name(remote, under) == local);
    }
    // Another character, a space among them: one that would end a name ends it as ␠ instead.
    CHECK(local::name("a:b?", local::Mapping{.replace = "-"}) == "a-b-");
    CHECK(local::name("a:b", local::Mapping{.replace = " "}) == "a b");
    CHECK(local::name("what?", local::Mapping{.replace = " "}) == "what␠");
    CHECK(local::name("a:b", local::Mapping{.replace = "＿"}) == "a＿b");
    CHECK(local::name("REPORT:1.DOC", local::Mapping{.replace = "~"}) == "REPORT~1_.DOC");
    // Two names can meet: a:b and a?b are both a_b (settle_names and pick_targets number them).
    CHECK(local::name("a:b", under) == local::name("a?b", under));
    CHECK(local::name("a:b") != local::name("a?b"));
    // Paths part by part, never leaving the folder.
    CHECK(local::relative("a:b/CON/c?.txt", under) == std::filesystem::path("a_b") / "CON_" / "c_.txt");
    CHECK(local::relative("..\\up/..", under) == std::filesystem::path(".._up") / util::path_from_utf8("．．"));
    // No replacement is the look-alikes, name for name.
    for (const char* remote : {"a:b.txt", "x?y*z\"<>|.txt", "tab\there.txt", "trailing.", "colon：ful.txt", "CON", "AC／DC.txt"}) {
        INFO(remote);
        CHECK(local::name(remote, local::Mapping{}) == local::name(remote));
    }
}

TEST_CASE("a character typed that can't be told from what is around it is named (ADD-SERVER.md 5.6)") {
    for (const std::string plain : {"", "box.example", "u 1", "\u10E1\u10D4\u10E0", "h\u00F6st", "bad \xFF byte"}) {
        CAPTURE(plain);
        CHECK(local::hidden_character(plain).empty());
    }
    CHECK(local::hidden_character("box\u200B") == "U+200B");
    CHECK(local::hidden_character("b\u00ADox\u200B") == "U+00AD"); // the first
    CHECK(local::hidden_character("b\u00A0ox") == "U+00A0");
    CHECK(local::hidden_character("b\u3000ox") == "U+3000");
    CHECK(local::hidden_character("\u202Ebox") == "U+202E");
    CHECK(local::hidden_character("box\uFEFF") == "U+FEFF");
}

TEST_CASE("a server's name or user as grab says it: what doesn't show, or shows as something else, is marked") {
    for (const std::string plain : {"", "Box", "u 1", "\u10E1\u10D4\u10E0", "h\u00F6st", "\U0001F600"}) {
        CAPTURE(plain);
        CHECK(local::shown(plain) == plain);
    }
    CHECK(local::shown("Bo\u200Bx") == "Bo\u27E8U+200B\u27E9x");
    CHECK(local::shown("a\u00A0b\u202Ec\u200Dd") == "a\u27E8U+00A0\u27E9b\u27E8U+202E\u27E9c\u27E8U+200D\u27E9d");
    CHECK(local::shown("a\r\n\x1b[2J\u0085\u2028") == "a\u27E8U+000D\u27E9\u27E8U+000A\u27E9\u27E8U+001B\u27E9[2J\u27E8U+0085\u27E9\u27E8U+2028\u27E9");
    CHECK(local::shown("bad\xFF") == "bad\\xff");
}

TEST_CASE("grab.log's lines mark the characters that only make a name look like another; what words and emoji are written with stays") {
    CHECK(local::log_visible("Bo\u200Bx \u2060\uFEFF\u00AD") == "Bo\u27E8U+200B\u27E9x \u27E8U+2060\u27E9\u27E8U+FEFF\u27E9\u27E8U+00AD\u27E9");
    CHECK(local::log_visible("\u0645\u06CC\u200C\u062E\u0648\u0627\u0647\u0645 \u2764\uFE0F") == "\u0645\u06CC\u200C\u062E\u0648\u0627\u0647\u0645 \u2764\uFE0F");
}

TEST_CASE("the replacement characters allowed, and why the others aren't") {
    for (const char* c : {"", "_", "-", " ", "~", "#", "^", ";", "'", "‛", "＿", "é", "😀", "\xC2\xA0"}) {
        INFO(c);
        CHECK(local::replace_problem(c).empty());
    }
    for (const char* c : {"\\", "/", ":", "*", "?", "\"", "<", ">", "|"}) {
        INFO(c);
        CHECK(local::replace_problem(c) == "Windows can't use that character in a name either");
    }
    for (const char* c : {"\t", "\x01", "\x1F", "\x7F", "\xC2\x85"}) {
        INFO(c);
        CHECK(local::replace_problem(c) == "a control character can't be seen in a name");
    }
    CHECK(local::replace_problem(".") == "a period would change a file's type (a:exe would become a.exe)");
    // Invisible: zero-width, bidi, soft hyphen, BOM, variation selectors, tags, the combining
    // grapheme joiner, Hangul fillers, Mongolian FVS, Khmer inherent vowels, annotation marks; and
    // combining marks, which merge into the letter before (a:b would be "\u00E1b").
    for (const char* c : {"\u200B", "\u200E", "\u202E", "\u2066", "\u2060", "\u00AD", "\uFEFF", "\u061C", "\uFE00",
                          "\uFE0F", "\U000E0100", "\U000E01EF", "\U000E0000", "\U000E0041", "\U000E007F", "\u034F",
                          "\u115F", "\u1160", "\u3164", "\uFFA0", "\u180B", "\u180D", "\u17B4", "\u17B5", "\uFFF9",
                          "\uFFFB", "\u0301", "\u0300", "\u036F", "\u1AB0", "\u1DC0", "\u20D0", "\u20FF", "\uFE20",
                          "\uFE2F"}) {
        INFO(c);
        CHECK(local::replace_problem(c) == "that character can't be seen in a name");
    }
    CHECK(local::replace_problem("__") == "one character only");
    CHECK(local::replace_problem("e\u0301") == "one character only"); // a letter and its accent are two
    CHECK(local::replace_problem("\xFF") == "not a character grab can read");
    // Whatever is allowed, what it makes is a name Windows takes as written.
    for (const char* c : {"_", " ", "-", "~", "＿"}) {
        const local::Mapping m{.replace = c};
        for (const char* remote : {"a:b", "x?y*z\"<>|", "tab\t", "end?", "end:.", "CON", "..", "?", R"(\\host\x)"}) {
            CAPTURE(c);
            CAPTURE(remote);
            const auto made = local::name(remote, m);
            CHECK_FALSE(made.empty());
            CHECK(made.find_first_of("\\/:*?\"<>|\x01\x09") == std::string::npos);
            CHECK_FALSE(made.ends_with(' '));
            CHECK_FALSE(made.ends_with('.'));
            CHECK_FALSE(local::is_device(made));
        }
    }
}
