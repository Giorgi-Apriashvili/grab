// Finding archive sets among a tree's files (src/unpack_set.cpp; AFTER-DOWNLOAD.md 3.3): table
// tests of scene releases and other layouts. Each set is written as one line:
//   <folder>|<naming>|<parts in order, a missing one as !name>|<its .sfv files>|<problem>

#include "unpack_set.hpp"

#include <doctest/doctest.h>

#include <cstddef>
#include <format>
#include <initializer_list>
#include <ostream> // IWYU pragma: keep (doctest prints std::string through it)
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace grab;

namespace {

std::string line_of(const unpack_set::Set& set) {
    std::string parts;
    for (const auto& p : set.parts) {
        if (!parts.empty()) parts += ',';
        parts += (p.on_disk ? "" : "!") + p.name;
    }
    std::string sfv;
    for (const auto& s : set.sfv) sfv += (sfv.empty() ? "" : ",") + s;
    return std::format("{}|{}|{}|{}|{}", set.folder, unpack_set::naming_name(set.naming), parts, sfv, unpack_set::problem(set));
}

// The sets among `paths`; `sfv` gives an .sfv's names by its path.
std::vector<std::string> sets_of(std::initializer_list<std::string_view> paths,
                                 const std::vector<std::pair<std::string, std::vector<std::string>>>& sfv = {}) {
    std::vector<unpack_set::Listed> files;
    for (const auto p : paths) {
        unpack_set::Listed file{.path = std::string(p), .sfv_names = {}};
        for (const auto& [path, names] : sfv) {
            if (path == p) file.sfv_names = names;
        }
        files.push_back(std::move(file));
    }
    std::vector<std::string> lines;
    for (const auto& set : unpack_set::find(files)) lines.push_back(line_of(set));
    return lines;
}

// "show.r00" to "show.rNN", as the old naming has them.
std::vector<std::string> old_names(std::string_view base, std::size_t count) {
    std::vector<std::string> names{std::format("{}.rar", base)};
    for (std::size_t i = 0; i + 1 < count; ++i) names.push_back(std::format("{}.{}{:02}", base, static_cast<char>('r' + i / 100), i % 100));
    return names;
}

std::string joined(const std::vector<std::string>& names, std::string_view folder = {}) {
    std::string out;
    for (const auto& n : names) out += (out.empty() ? "" : ",") + (folder.empty() ? n : std::string(folder) + n);
    return out;
}

} // namespace

TEST_CASE("unpack_set: a scene release: .rar and .r00-.r14 with its .sfv, an .nfo, Sample\\ and Subs\\ with its own rar") {
    const std::string top = "Show.S01E01.720p.HDTV.x264-GRP/";
    const auto parts = old_names("show.s01e01.720p.hdtv.x264-grp", 16);
    std::vector<std::string> paths;
    for (const auto& p : parts) paths.push_back(top + p);
    paths.push_back(top + "show.s01e01.720p.hdtv.x264-grp.sfv");
    paths.push_back(top + "show.s01e01.720p.hdtv.x264-grp.nfo");
    paths.push_back(top + "Sample/show.s01e01.720p.hdtv.x264-grp.sample.mkv");
    paths.push_back(top + "Subs/show.s01e01.720p.hdtv.x264-grp.subs.rar");
    paths.push_back(top + "Subs/show.s01e01.720p.hdtv.x264-grp.subs.sfv");
    paths.push_back(top + "Proof/show.s01e01.720p.hdtv.x264-grp.proof.jpg");
    std::vector<unpack_set::Listed> files;
    for (const auto& p : paths) {
        unpack_set::Listed file{.path = p, .sfv_names = {}};
        if (p.ends_with("grp.sfv")) file.sfv_names = parts;
        if (p.ends_with("subs.sfv")) file.sfv_names = {"show.s01e01.720p.hdtv.x264-grp.subs.rar"};
        files.push_back(std::move(file));
    }
    std::vector<std::string> lines;
    for (const auto& set : unpack_set::find(files)) lines.push_back(line_of(set));
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "Show.S01E01.720p.HDTV.x264-GRP|rar|" + joined(parts) + "|show.s01e01.720p.hdtv.x264-grp.sfv|");
    CHECK(lines[1] ==
          "Show.S01E01.720p.HDTV.x264-GRP/Subs|rar|show.s01e01.720p.hdtv.x264-grp.subs.rar|show.s01e01.720p.hdtv.x264-grp.subs.sfv|");
    const auto sets = unpack_set::find(files);
    CHECK(sets[0].base == "show.s01e01.720p.hdtv.x264-grp");
    CHECK(unpack_set::path_of(sets[0], sets[0].parts[3]) == top + "show.s01e01.720p.hdtv.x264-grp.r02");
    CHECK(unpack_set::path_of(unpack_set::Set{.folder = "", .naming = unpack_set::Naming::zip, .base = "a", .parts = {}, .sfv = {}, .more_missing = 0},
                              unpack_set::Part{.name = "a.zip", .on_disk = true}) == "a.zip");
}

TEST_CASE("unpack_set: names in upper or mixed case group as Windows compares them; a gap is named in their case") {
    CHECK(sets_of({"Rel/SHOW.RAR", "Rel/SHOW.R00", "rel/show.r01", "REL/Show.R02"}) ==
          std::vector<std::string>{"Rel|rar|SHOW.RAR,SHOW.R00,show.r01,Show.R02||"});
    CHECK(sets_of({"SHOW.RAR", "SHOW.R00", "SHOW.R02"}) == std::vector<std::string>{"|rar|SHOW.RAR,SHOW.R00,!SHOW.R01,SHOW.R02||SHOW.R01 is missing"});
    CHECK(sets_of({"Film.Part01.RAR", "Film.Part03.RAR"}) ==
          std::vector<std::string>{"|rar-part|Film.Part01.RAR,!Film.Part02.RAR,Film.Part03.RAR||Film.Part02.RAR is missing"});
    // The same file listed twice but for case (a server's listing can): one part, the first.
    CHECK(sets_of({"x.rar", "x.r00", "X.R00"}) == std::vector<std::string>{"|rar|x.rar,x.r00||"});
}

TEST_CASE("unpack_set: x.partN.rar in widths 1, 2 and 3, and UnRAR's own step from part9 to part10") {
    CHECK(sets_of({"a.part2.rar", "a.part1.rar", "a.part3.rar"}) == std::vector<std::string>{"|rar-part|a.part1.rar,a.part2.rar,a.part3.rar||"});
    CHECK(sets_of({"b.part01.rar", "b.part02.rar", "b.part10.rar", "b.part11.rar", "b.part03.rar", "b.part04.rar", "b.part05.rar",
                   "b.part06.rar", "b.part07.rar", "b.part08.rar", "b.part09.rar"}) ==
          std::vector<std::string>{"|rar-part|b.part01.rar,b.part02.rar,b.part03.rar,b.part04.rar,b.part05.rar,b.part06.rar,b.part07.rar,"
                                   "b.part08.rar,b.part09.rar,b.part10.rar,b.part11.rar||"});
    CHECK(sets_of({"c.part001.rar", "c.part002.rar", "c.part003.rar"}) ==
          std::vector<std::string>{"|rar-part|c.part001.rar,c.part002.rar,c.part003.rar||"});
    // part1 to part9 go on as part10, part11: one set, as UnRAR names the next part.
    CHECK(sets_of({"d.part1.rar", "d.part2.rar", "d.part3.rar", "d.part4.rar", "d.part5.rar", "d.part6.rar", "d.part7.rar",
                   "d.part8.rar", "d.part9.rar", "d.part10.rar", "d.part11.rar"}) ==
          std::vector<std::string>{"|rar-part|d.part1.rar,d.part2.rar,d.part3.rar,d.part4.rar,d.part5.rar,d.part6.rar,d.part7.rar,"
                                   "d.part8.rar,d.part9.rar,d.part10.rar,d.part11.rar||"});
}

TEST_CASE("unpack_set: the mixed-width traps: two sets of one name in two widths stay apart, and a part in another width is no part") {
    // An old download (part1, part2) beside a new one (part01 to part03): two sets.
    CHECK(sets_of({"x.part1.rar", "x.part2.rar", "x.part01.rar", "x.part02.rar", "x.part03.rar"}) ==
          std::vector<std::string>{"|rar-part|x.part01.rar,x.part02.rar,x.part03.rar||", "|rar-part|x.part1.rar,x.part2.rar||"});
    // part3 in width 1 beside part01, part02: not the third part of that set, and a set without its first.
    CHECK(sets_of({"z.part01.rar", "z.part02.rar", "z.part3.rar"}) ==
          std::vector<std::string>{"|rar-part|z.part01.rar,z.part02.rar||",
                                   "|rar-part|!z.part1.rar,z.part3.rar||the set's first part is missing: z.part1.rar"});
    // part010 has a leading 0, so width 3 alone: not part 10 of a width-2 set.
    CHECK(sets_of({"w.part01.rar", "w.part02.rar", "w.part010.rar"}) ==
          std::vector<std::string>{"|rar-part|!w.part001.rar,w.part010.rar||the set's first part is missing: w.part001.rar",
                                   "|rar-part|w.part01.rar,w.part02.rar||"});
}

TEST_CASE("unpack_set: two sets in one folder, numbers in base names, and .s00 after .r99") {
    CHECK(sets_of({"Rel/b.part2.rar", "Rel/a.rar", "Rel/b.part1.rar", "Rel/a.r00", "Rel/a.nfo"}) ==
          std::vector<std::string>{"Rel|rar|a.rar,a.r00||", "Rel|rar-part|b.part1.rar,b.part2.rar||"});
    CHECK(sets_of({"2001.A.Space.Odyssey.part1.rar", "2001.A.Space.Odyssey.part2.rar"}) ==
          std::vector<std::string>{"|rar-part|2001.A.Space.Odyssey.part1.rar,2001.A.Space.Odyssey.part2.rar||"});
    CHECK(unpack_set::find(std::vector<unpack_set::Listed>{{.path = "2001.A.Space.Odyssey.part1.rar", .sfv_names = {}}}).front().base ==
          "2001.A.Space.Odyssey");
    CHECK(sets_of({"Movie.2001.rar", "Movie.2001.r00", "Show.S01E02.part01.rar", "Show.S01E02.part02.rar", "x.party.rar", "y.part0.rar"}) ==
          std::vector<std::string>{"|rar|Movie.2001.rar,Movie.2001.r00||", "|rar-part|Show.S01E02.part01.rar,Show.S01E02.part02.rar||",
                                   "|rar|x.party.rar||", "|rar|y.part0.rar||"});
    // 103 parts: show.rar, .r00 to .r99, .s00, .s01; listed backwards.
    const auto names = old_names("show", 103);
    REQUIRE(names[101] == "show.s00");
    std::vector<unpack_set::Listed> files;
    for (auto it = names.rbegin(); it != names.rend(); ++it) files.push_back(unpack_set::Listed{.path = *it, .sfv_names = {}});
    const auto sets = unpack_set::find(files);
    REQUIRE(sets.size() == 1);
    CHECK(line_of(sets[0]) == "|rar|" + joined(names) + "||");
}

TEST_CASE("unpack_set: a lone .rar, .zip and .7z, a .7z.001 set, and what isn't a set") {
    CHECK(sets_of({"film.rar", "photos.zip", "docs.7z", "big.7z.002", "big.7z.001", "big.7z.003"}) ==
          std::vector<std::string>{"|7z-split|big.7z.001,big.7z.002,big.7z.003||", "|7z|docs.7z||", "|rar|film.rar||", "|zip|photos.zip||"});
    // 7-Zip goes from .999 to .1000; .0001 isn't its naming.
    CHECK(sets_of({"v.7z.999", "v.7z.1000", "v.7z.0001"}) ==
          std::vector<std::string>{"|7z-split|!v.7z.001,v.7z.999,v.7z.1000||the set's first part is missing: v.7z.001"});
    CHECK(sets_of({"a.nfo", "a.mkv", "a.cbr", "a.cbz", "a.exe", "a.rar.001", "a.r0", "a.7z.01", "a.sfv", "a.part.rar.txt", "Sample/a.mkv"}).empty());
    // A name that isn't UTF-8 is no part.
    CHECK(sets_of({"bad\xff.rar", "good.rar"}) == std::vector<std::string>{"|rar|good.rar||"});
    // Folders given with backslashes, and spelled in two cases: one folder.
    CHECK(sets_of({"Rel\\Sub\\x.rar", "rel/sub/x.r00"}) == std::vector<std::string>{"Rel/Sub|rar|x.rar,x.r00||"});
}

TEST_CASE("unpack_set: a set without its first part is never one to read: part2 without part1, .r00 without .rar, .7z.002 without .001") {
    CHECK(sets_of({"show.part2.rar", "show.part3.rar"}) ==
          std::vector<std::string>{"|rar-part|!show.part1.rar,show.part2.rar,show.part3.rar||the set's first part is missing: show.part1.rar"});
    // Only the first part and the parts there are: the gap after the first missing part isn't named.
    CHECK(sets_of({"show.part5.rar", "show.part9.rar"}) ==
          std::vector<std::string>{"|rar-part|!show.part1.rar,show.part5.rar,show.part9.rar||the set's first part is missing: show.part1.rar"});
    CHECK(sets_of({"show.part02.rar"}) == std::vector<std::string>{"|rar-part|!show.part01.rar,show.part02.rar||the set's first part is missing: show.part01.rar"});
    CHECK(sets_of({"show.r00", "show.r01"}) == std::vector<std::string>{"|rar|!show.rar,show.r00,show.r01||the set's first part is missing: show.rar"});
    CHECK(sets_of({"x.7z.002"}) == std::vector<std::string>{"|7z-split|!x.7z.001,x.7z.002||the set's first part is missing: x.7z.001"});
}

TEST_CASE("unpack_set: split zips are refused, in both namings") {
    CHECK(sets_of({"arc.z01", "arc.zip", "arc.z02"}) ==
          std::vector<std::string>{"|split-zip|arc.z01,arc.z02,arc.zip||split zip archives aren't supported"});
    // A .z01 alone isn't known to be a split zip's piece; with the .zip its .sfv names, it is.
    CHECK(sets_of({"arc.z01"}).empty());
    CHECK(sets_of({"arc.z01", "arc.sfv"}, {{"arc.sfv", {"arc.z01", "arc.zip"}}}) ==
          std::vector<std::string>{"|split-zip|arc.z01,!arc.zip|arc.sfv|split zip archives aren't supported"});
    CHECK(sets_of({"arc.zip.002", "arc.zip.001"}) == std::vector<std::string>{"|split-zip|arc.zip.001,arc.zip.002||split zip archives aren't supported"});
    // A lone zip beside another zip's pieces is still a zip.
    CHECK(sets_of({"one.zip", "two.z01", "two.zip"}) ==
          std::vector<std::string>{"|zip|one.zip||", "|split-zip|two.z01,two.zip||split zip archives aren't supported"});
}

TEST_CASE("unpack_set: names that only look like pieces make no set: game.z64, game.v64, disk.x64, fw.s19, a lone .r05") {
    CHECK(sets_of({"game.z64", "game.v64", "disk.x64", "tape.t64", "fw.s19", "tool.x86", "old.r05", "old.r06"}).empty());
    // The same names beside the archive they would be pieces of are its parts.
    CHECK(sets_of({"game.zip", "game.z64"}) == std::vector<std::string>{"|split-zip|game.z64,game.zip||split zip archives aren't supported"});
    CHECK(sets_of({"old.r01", "old.r02"}) == std::vector<std::string>{"|rar|!old.rar,old.r01,old.r02||the set's first part is missing: old.rar"});
    // An .sfv that names the .rar makes the pieces a set whose first part is missing.
    CHECK(sets_of({"old.r05", "old.sfv"}, {{"old.sfv", {"old.rar", "old.r05"}}}) ==
          std::vector<std::string>{"|rar|!old.rar,old.r05|old.sfv|the set's first part is missing: old.rar"});
}

TEST_CASE("unpack_set: the old naming whose base ends in .partN (movie.part1.rar with movie.part1.r00) is one set per .rar") {
    CHECK(sets_of({"M.Part1.rar", "M.Part1.r00", "M.Part1.r01"}) == std::vector<std::string>{"|rar|M.Part1.rar,M.Part1.r00,M.Part1.r01||"});
    CHECK(sets_of({"CDs/movie.part1.rar", "CDs/movie.part1.r00", "CDs/movie.part1.r01", "CDs/movie.part2.rar", "CDs/movie.part2.r00",
                   "CDs/movie.sfv"},
                  {{"CDs/movie.sfv",
                    {"movie.part1.rar", "movie.part1.r00", "movie.part1.r01", "movie.part2.rar", "movie.part2.r00", "movie.part2.r01"}}}) ==
          std::vector<std::string>{"CDs|rar|movie.part1.rar,movie.part1.r00,movie.part1.r01|movie.sfv|",
                                   "CDs|rar|movie.part2.rar,movie.part2.r00,!movie.part2.r01|movie.sfv|movie.part2.r01 is missing"});
    // Without an .r00 beside it, x.part1.rar is the new naming's first part.
    CHECK(sets_of({"m.part1.rar", "m.part2.rar", "m.part2.r00"}) ==
          std::vector<std::string>{"|rar-part|m.part1.rar||", "|rar|m.part2.rar,m.part2.r00||"});
}

TEST_CASE("unpack_set: a hostile listing can't make huge sets: a gap names at most 100 parts, and the rest are counted") {
    std::vector<unpack_set::Listed> files;
    for (int i = 0; i < 1000; ++i) files.push_back(unpack_set::Listed{.path = std::format("a{}.part9999.rar", i), .sfv_names = {}});
    files.push_back(unpack_set::Listed{.path = "b.part1.rar", .sfv_names = {}});
    files.push_back(unpack_set::Listed{.path = "b.part9999.rar", .sfv_names = {}});
    files.push_back(unpack_set::Listed{.path = "c.rar", .sfv_names = {}});
    files.push_back(unpack_set::Listed{.path = "c.y99", .sfv_names = {}});
    const auto sets = unpack_set::find(files);
    REQUIRE(sets.size() == 1002);
    std::size_t parts = 0;
    for (const auto& set : sets) parts += set.parts.size();
    CHECK(parts == 1000 * 2 + 102 + 102);
    const auto& b = sets[1000];
    REQUIRE(b.base == "b");
    CHECK(b.parts.size() == 102);
    CHECK(b.parts[100].name == "b.part101.rar");
    CHECK(b.parts[101].name == "b.part9999.rar");
    CHECK(b.more_missing == 9997 - 100);
    CHECK(unpack_set::problem(b) == "b.part2.rar and 9996 more parts are missing");
    CHECK(unpack_set::problem(sets[1001]) == "c.r00 and 798 more parts are missing");
    CHECK(sets[0].parts.size() == 2);
    CHECK(unpack_set::problem(sets[0]) == "the set's first part is missing: a0.part0001.rar");
}

TEST_CASE("unpack_set: a gap in the numbers is known before anything is read") {
    CHECK(sets_of({"show.part01.rar", "show.part02.rar", "show.part04.rar", "show.part05.rar"}) ==
          std::vector<std::string>{"|rar-part|show.part01.rar,show.part02.rar,!show.part03.rar,show.part04.rar,show.part05.rar||"
                                   "show.part03.rar is missing"});
    CHECK(sets_of({"show.rar", "show.r01", "show.r03"}).front().ends_with("||show.r00 and show.r02 are missing"));
    CHECK(sets_of({"show.part01.rar", "show.part21.rar"}).front().ends_with("||show.part02.rar and 18 more parts are missing"));
    CHECK(sets_of({"big.7z.001", "big.7z.003"}) == std::vector<std::string>{"|7z-split|big.7z.001,!big.7z.002,big.7z.003||big.7z.002 is missing"});
}

TEST_CASE("unpack_set: an .sfv joins the sets of its folder whose parts it names, and names the parts that aren't there") {
    SUBCASE("a missing last part, which the names alone can't tell") {
        CHECK(sets_of({"Rel/show.rar", "Rel/show.r00", "Rel/show.r01", "Rel/show.sfv", "Rel/show.nfo"},
                      {{"Rel/show.sfv", {"show.rar", "show.r00", "show.r01", "show.r02", "show.nfo"}}}) ==
              std::vector<std::string>{"Rel|rar|show.rar,show.r00,show.r01,!show.r02|show.sfv|show.r02 is missing"});
    }
    SUBCASE("one .sfv for two sets, matched as Windows compares names; another folder's .sfv joins nothing here") {
        CHECK(sets_of({"Rel/a.rar", "Rel/a.r00", "Rel/b.part1.rar", "Rel/b.part2.rar", "Rel/all.sfv", "Other/a.sfv"},
                      {{"Rel/all.sfv", {"A.RAR", "a.r00", "b.part1.rar", "B.PART2.RAR"}}, {"Other/a.sfv", {"a.rar", "a.r00"}}}) ==
              std::vector<std::string>{"Rel|rar|a.rar,a.r00|all.sfv|", "Rel|rar-part|b.part1.rar,b.part2.rar|all.sfv|"});
    }
    // The key comparison is what keeps these names out: a separator or a drive stays in the name's
    // base, so it never equals a part's. plain_name() is a second guard that no test can reach.
    SUBCASE("names with a path, a drive, a stream or a NUL in them are never anyone's part") {
        CHECK(sets_of({"Rel/show.rar", "Rel/hostile.sfv"},
                      {{"Rel/hostile.sfv",
                        {"../show.r00", "..\\show.r00", "Rel/show.r00", "C:show.r00", "show.rar:stream", std::string("show.r00\0x", 10), ".", "..",
                         "show.r00/"}}}) == std::vector<std::string>{"Rel|rar|show.rar||"});
    }
    SUBCASE("an .sfv in the width-1 naming joins that set, not the width-2 one beside it") {
        CHECK(sets_of({"x.part1.rar", "x.part01.rar", "x.sfv"}, {{"x.sfv", {"x.part1.rar", "x.part2.rar"}}}) ==
              std::vector<std::string>{"|rar-part|x.part01.rar||", "|rar-part|x.part1.rar,!x.part2.rar|x.sfv|x.part2.rar is missing"});
    }
    SUBCASE("an .sfv naming only parts of a set that has none on disk makes no set") {
        CHECK(sets_of({"x.sfv", "x.nfo"}, {{"x.sfv", {"x.rar", "x.r00"}}}).empty());
    }
}

TEST_CASE("unpack_set: twenty releases in a season folder, each with its Subs\\, come out as forty sets in folder order") {
    std::vector<unpack_set::Listed> files;
    for (int e = 20; e >= 1; --e) {
        const std::string folder = std::format("Season.01/Show.S01E{:02}-GRP/", e);
        const std::string base = std::format("show.s01e{:02}-grp", e);
        for (const auto& n : old_names(base, 5)) files.push_back(unpack_set::Listed{.path = folder + n, .sfv_names = {}});
        files.push_back(unpack_set::Listed{.path = folder + base + ".sfv", .sfv_names = old_names(base, 5)});
        files.push_back(unpack_set::Listed{.path = folder + "Subs/" + base + ".subs.rar", .sfv_names = {}});
    }
    const auto sets = unpack_set::find(files);
    REQUIRE(sets.size() == 40);
    for (std::size_t i = 0; i < 20; ++i) {
        CAPTURE(i);
        const std::string folder = std::format("Season.01/Show.S01E{:02}-GRP", i + 1);
        CHECK(sets[2 * i].folder == folder);
        CHECK(sets[2 * i].parts.size() == 5);
        CHECK(sets[2 * i].sfv.size() == 1);
        CHECK(unpack_set::problem(sets[2 * i]).empty());
        CHECK(sets[2 * i + 1].folder == folder + "/Subs");
        CHECK(sets[2 * i + 1].sfv.empty());
    }
}

TEST_CASE("unpack_set: naming names") {
    CHECK(unpack_set::naming_name(unpack_set::Naming::rar) == "rar");
    CHECK(unpack_set::naming_name(unpack_set::Naming::rar_part) == "rar-part");
    CHECK(unpack_set::naming_name(unpack_set::Naming::seven_zip_split) == "7z-split");
    CHECK(unpack_set::naming_name(unpack_set::Naming::seven_zip) == "7z");
    CHECK(unpack_set::naming_name(unpack_set::Naming::zip) == "zip");
    CHECK(unpack_set::naming_name(unpack_set::Naming::split_zip) == "split-zip");
}
