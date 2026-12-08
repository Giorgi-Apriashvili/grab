#include "unpack_set.hpp"

#include "local_name.hpp"
#include "rclone_encoding.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace grab::unpack_set {

namespace {

using Key = std::filesystem::path::string_type;

// The highest part number counted (x.part9999.rar, x.7z.9999): a name past it is no set's part.
constexpr std::uint32_t max_number = 9999;

// The most missing parts a set names in a gap between the parts there are; past it they are only
// counted (Set::more_missing), so one listed x.part9999.rar beside x.part1.rar can't make a set of
// 9998 named parts, nor ten thousand such files a billion.
constexpr std::uint32_t max_named_gap = 100;

// A name as Windows compares names. Only for UTF-8 (std::filesystem throws on anything else).
Key key_of(std::string_view utf8) {
    return local::key(util::path_from_utf8(utf8));
}

bool digits_only(std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

// The number `digits` writes (five digits at most).
std::uint32_t number_of(std::string_view digits) {
    std::uint32_t n = 0;
    for (const char c : digits) n = n * 10 + static_cast<std::uint32_t>(c - '0');
    return n;
}

// Which kind of set a file's name puts it in.
enum class Group {
    rar,
    rar_part,
    seven_zip_split,
    seven_zip,
    zip, // x.zip, and the pieces of a split zip (x.z01, x.zip.001)
};

// Where a zip's own file and the pieces of the two split namings sort: x.z01 to x.z99, then x.zip,
// then x.zip.001 and on.
constexpr std::uint32_t zip_itself = 1000;
constexpr std::uint32_t zip_pieces = 2000;

// What a file's name says.
struct Name {
    Group group = Group::rar;
    std::string base;         // as spelled
    std::uint32_t number = 0; // its place in the set: x.rar 0, x.r00 1, x.s00 101; x.partN.rar and x.7z.N N
    std::size_t digits = 0;   // x.partN.rar: how many digits N has
    bool padded = false;      // x.partN.rar: N starts with a 0 (part01), so the set's width is exactly `digits`
    bool split = false;       // zip: a piece of a split zip, not x.zip
};

std::optional<Name> classify(std::string_view name) {
    const std::string lower = util::to_lower(name); // ASCII only, so its offsets are the name's
    const std::string_view l = lower;
    if (l.ends_with(".rar")) {
        const std::string_view stem = l.substr(0, l.size() - 4);
        if (const auto at = stem.rfind(".part"); at != std::string_view::npos) {
            const std::string_view digits = stem.substr(at + 5);
            if (digits.size() <= 5 && digits_only(digits)) {
                const std::uint32_t n = number_of(digits);
                if (n >= 1 && n <= max_number) {
                    return Name{.group = Group::rar_part,
                                .base = std::string(name.substr(0, at)),
                                .number = n,
                                .digits = digits.size(),
                                .padded = digits.front() == '0',
                                .split = false};
                }
            }
        }
        return Name{.group = Group::rar, .base = std::string(name.substr(0, stem.size())), .number = 0, .digits = 0,
                    .padded = false, .split = false};
    }
    // x.r00 to x.y99 after x.rar, and a split zip's x.z01 and on.
    if (l.size() >= 4 && l[l.size() - 4] == '.' && digits_only(l.substr(l.size() - 2))) {
        const char letter = l[l.size() - 3];
        const std::uint32_t nn = number_of(l.substr(l.size() - 2));
        std::string base(name.substr(0, l.size() - 4));
        if (letter >= 'r' && letter <= 'y') {
            return Name{.group = Group::rar,
                        .base = std::move(base),
                        .number = 1 + (static_cast<std::uint32_t>(letter - 'r') * 100) + nn,
                        .digits = 0,
                        .padded = false,
                        .split = false};
        }
        if (letter == 'z') {
            return Name{.group = Group::zip, .base = std::move(base), .number = nn, .digits = 0, .padded = false, .split = true};
        }
    }
    if (l.ends_with(".zip")) {
        return Name{.group = Group::zip, .base = std::string(name.substr(0, l.size() - 4)), .number = zip_itself,
                    .digits = 0, .padded = false, .split = false};
    }
    if (l.ends_with(".7z")) {
        return Name{.group = Group::seven_zip, .base = std::string(name.substr(0, l.size() - 3)), .number = 0,
                    .digits = 0, .padded = false, .split = false};
    }
    // x.7z.001 and x.zip.001: three digits, or more without a leading 0 (7-Zip goes from .999 to .1000).
    if (const auto dot = l.rfind('.'); dot != std::string_view::npos) {
        const std::string_view digits = l.substr(dot + 1);
        const std::string_view stem = l.substr(0, dot);
        if (digits.size() >= 3 && digits.size() <= 5 && digits_only(digits) && (digits.size() == 3 || digits.front() != '0')) {
            const std::uint32_t n = number_of(digits);
            if (n >= 1 && n <= max_number && stem.ends_with(".7z")) {
                return Name{.group = Group::seven_zip_split, .base = std::string(name.substr(0, dot - 3)), .number = n,
                            .digits = 0, .padded = false, .split = false};
            }
            if (n >= 1 && n <= max_number && stem.ends_with(".zip")) {
                return Name{.group = Group::zip, .base = std::string(name.substr(0, dot - 4)), .number = zip_pieces + n,
                            .digits = 0, .padded = false, .split = true};
            }
        }
    }
    return std::nullopt;
}

// A part as found: on disk, or named by an .sfv.
struct Numbered {
    std::uint32_t number = 0;
    std::string name; // as spelled
    std::size_t digits = 0;
    bool padded = false;
    bool split = false;
    bool on_disk = false;
};

Numbered numbered(const Name& n, std::string spelled, bool on_disk) {
    return Numbered{.number = n.number,
                    .name = std::move(spelled),
                    .digits = n.digits,
                    .padded = n.padded,
                    .split = n.split,
                    .on_disk = on_disk};
}

// A set before it is one.
struct Draft {
    std::size_t folder = 0; // in `folders`
    Group group = Group::rar;
    std::string base;
    std::size_t width = 0;        // x.partN.rar: how many digits N has in this set
    std::vector<Numbered> parts;  // by number, one of each
    std::vector<std::string> sfv;
};

// Adds `part` to `draft` in its place, unless a part of its number is there already: of two names
// alike but for case, the first stays.
void add(Draft& draft, Numbered part) {
    const auto at = std::ranges::lower_bound(draft.parts, part.number, {}, &Numbered::number);
    if (at == draft.parts.end() || at->number != part.number) draft.parts.insert(at, std::move(part));
}

const Numbered* part_numbered(const Draft& draft, std::uint32_t number) {
    const auto at = std::ranges::lower_bound(draft.parts, number, {}, &Numbered::number);
    return at != draft.parts.end() && at->number == number ? &*at : nullptr;
}

// The x.partN.rar set of the drafts (all of one folder and base) a part numbered with `digits`
// digits belongs to: the one of its own width, or for a number without a leading 0, the widest
// narrower one (UnRAR goes on from part9.rar to part10.rar, and from part99 to part100).
Draft* width_home(std::vector<Draft>& drafts, std::size_t digits, bool padded) {
    Draft* best = nullptr;
    for (auto& d : drafts) {
        if (d.width == digits) return &d;
        if (!padded && d.width < digits && (best == nullptr || d.width > best->width)) best = &d;
    }
    return best;
}

// The x.partN.rar sets of one folder and base: one per first part (part1, part01, part001), and
// for parts that fit none, sets whose first part is missing.
std::vector<Draft> by_width(std::vector<Numbered> names, const Draft& like) {
    std::ranges::stable_sort(names, [](const Numbered& a, const Numbered& b) {
        return std::tie(a.digits, a.number) < std::tie(b.digits, b.number);
    });
    std::vector<Draft> drafts;
    const auto new_draft = [&](std::size_t width) -> Draft& {
        drafts.push_back(Draft{.folder = like.folder, .group = like.group, .base = like.base, .width = width, .parts = {}, .sfv = {}});
        return drafts.back();
    };
    for (const auto& n : names) {
        if (n.number == 1 && std::ranges::none_of(drafts, [&](const Draft& d) { return d.width == n.digits; })) {
            new_draft(n.digits);
        }
    }
    for (auto& n : names) {
        Draft* home = width_home(drafts, n.digits, n.padded);
        if (home == nullptr) home = &new_draft(n.digits);
        add(*home, std::move(n));
    }
    return drafts;
}

// The name of part `number` of `draft`, spelled as its part `like` is.
std::string name_for(const Draft& draft, const Numbered& like, std::uint32_t number) {
    const std::string& t = like.name;
    switch (draft.group) {
    case Group::rar: {
        // x.rar and x.r00 both end in four characters; their 'r' says upper or lower case.
        const std::string stem = t.substr(0, t.size() - 4);
        const bool upper = t[t.size() - 3] >= 'A' && t[t.size() - 3] <= 'Z';
        if (number == 0) return stem + (upper ? ".RAR" : ".rar");
        const auto letter = static_cast<char>((upper ? 'R' : 'r') + ((number - 1) / 100));
        return std::format("{}.{}{:02}", stem, letter, (number - 1) % 100);
    }
    case Group::rar_part: {
        const std::size_t end = t.size() - 4; // where ".rar" starts, after the digits
        return t.substr(0, end - like.digits) + std::format("{:0{}}", number, draft.width) + t.substr(end);
    }
    case Group::seven_zip_split: return t.substr(0, t.rfind('.') + 1) + std::format("{:03}", number);
    case Group::seven_zip:
    case Group::zip: break;
    }
    return t; // a lone archive, or a split zip: never a gap
}

Set to_set(const Draft& draft, const std::vector<std::string>& folders) {
    Set set{.folder = folders[draft.folder], .naming = Naming::rar, .base = draft.base, .parts = {}, .sfv = draft.sfv, .more_missing = 0};
    const auto on_disk = std::ranges::find_if(draft.parts, &Numbered::on_disk);
    const Numbered& like = on_disk != draft.parts.end() ? *on_disk : draft.parts.front();
    // The parts from `first` on. A set without its first part is never read, so it names only that
    // part and the parts it has; a set with it names the gaps too, up to max_named_gap of them.
    const auto every_part = [&](std::uint32_t first) {
        const Numbered* head = part_numbered(draft, first);
        const bool gaps = head != nullptr && head->on_disk;
        if (head == nullptr) set.parts.push_back(Part{.name = name_for(draft, like, first), .on_disk = false});
        std::uint32_t next = first;
        std::uint32_t named = 0;
        for (const auto& p : draft.parts) {
            if (gaps) {
                const std::uint32_t gap = p.number - next;
                const std::uint32_t listed = std::min(gap, max_named_gap - named);
                for (std::uint32_t n = next; n < next + listed; ++n) set.parts.push_back(Part{.name = name_for(draft, like, n), .on_disk = false});
                named += listed;
                set.more_missing += gap - listed;
            }
            set.parts.push_back(Part{.name = p.name, .on_disk = p.on_disk});
            next = p.number + 1;
        }
    };
    switch (draft.group) {
    case Group::rar:
        set.naming = Naming::rar;
        every_part(0);
        break;
    case Group::rar_part:
        set.naming = Naming::rar_part;
        every_part(1);
        break;
    case Group::seven_zip_split:
        set.naming = Naming::seven_zip_split;
        every_part(1);
        break;
    case Group::seven_zip:
    case Group::zip: {
        const bool split = std::ranges::any_of(draft.parts, &Numbered::split);
        set.naming = draft.group == Group::seven_zip ? Naming::seven_zip : split ? Naming::split_zip : Naming::zip;
        for (const auto& p : draft.parts) set.parts.push_back(Part{.name = p.name, .on_disk = p.on_disk});
        break;
    }
    }
    return set;
}

// Whether an .sfv's name may be compared with a part's at all: a plain name, nothing that could
// mean another folder, a drive or a stream.
bool plain_name(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of(std::string_view("/\\:\0", 4)) == std::string_view::npos &&
           rclone_enc::valid_utf8(name);
}

} // namespace

std::string_view naming_name(Naming naming) {
    switch (naming) {
    case Naming::rar: return "rar";
    case Naming::rar_part: return "rar-part";
    case Naming::seven_zip_split: return "7z-split";
    case Naming::seven_zip: return "7z";
    case Naming::zip: return "zip";
    case Naming::split_zip: return "split-zip";
    }
    return "rar"; // not reached: every Naming is above
}

std::vector<Set> find(std::span<const Listed> files) {
    std::vector<std::string> folders;
    std::map<Key, std::size_t> folder_index;
    // The parts found, by folder, kind and base; then the .sfv files, by folder.
    std::map<std::tuple<std::size_t, Group, Key>, std::vector<Numbered>> found;
    std::map<std::tuple<std::size_t, Group, Key>, std::string> base_of;
    struct Sfv {
        std::size_t folder = 0;
        std::string name;
        const std::vector<std::string>* names = nullptr;
    };
    std::vector<Sfv> sfvs;
    using GroupKey = std::tuple<std::size_t, Group, Key>;

    for (const auto& file : files) {
        if (!rclone_enc::valid_utf8(file.path)) continue;
        const auto cut = file.path.find_last_of("/\\");
        const std::string_view name = cut == std::string::npos ? std::string_view(file.path) : std::string_view(file.path).substr(cut + 1);
        std::string folder = cut == std::string::npos ? std::string() : file.path.substr(0, cut);
        std::ranges::replace(folder, '\\', '/');
        if (name.empty()) continue;
        const auto [at, added] = folder_index.try_emplace(key_of(folder), folders.size());
        if (added) folders.push_back(std::move(folder));
        const std::size_t f = at->second;
        if (util::to_lower(name).ends_with(".sfv")) {
            sfvs.push_back(Sfv{.folder = f, .name = std::string(name), .names = &file.sfv_names});
            continue;
        }
        const auto n = classify(name);
        if (!n) continue;
        const auto group = std::tuple(f, n->group, key_of(n->base));
        base_of.try_emplace(group, n->base);
        found[group].push_back(numbered(*n, std::string(name), true));
    }

    // The old naming whose base ends in .partN: movie.part1.rar, movie.part1.r00, movie.part1.r01.
    // UnRAR goes on from such a .rar to its .r00 when the archive's own flag says the old naming,
    // which the names can't show; an .r00 beside it says so. So x.partN.rar joins the old-naming
    // set of the base x.partN, as its .rar, when that set has no .rar of its own.
    std::map<std::pair<std::size_t, Key>, GroupKey> part_stems; // x.partN.rar's folder and x.partN
    for (const auto& [group, names] : found) {
        if (std::get<1>(group) != Group::rar_part) continue;
        for (const auto& n : names) part_stems.try_emplace(std::pair(std::get<0>(group), key_of(n.name.substr(0, n.name.size() - 4))), group);
    }
    for (auto& [group, names] : found) {
        if (std::get<1>(group) != Group::rar || std::ranges::any_of(names, [](const Numbered& n) { return n.number == 0; })) continue;
        const auto stem = part_stems.find(std::pair(std::get<0>(group), std::get<2>(group)));
        if (stem == part_stems.end()) continue;
        auto& from = found.at(stem->second);
        for (auto it = from.begin(); it != from.end();) {
            if (key_of(it->name.substr(0, it->name.size() - 4)) != std::get<2>(group)) {
                ++it;
                continue;
            }
            names.push_back(Numbered{.number = 0, .name = std::move(it->name), .digits = 0, .padded = false, .split = false, .on_disk = true});
            it = from.erase(it);
        }
    }
    std::erase_if(found, [](const auto& entry) { return entry.second.empty(); });

    // Drafts: x.partN.rar sets split by width, every other kind one set per folder and base.
    std::map<GroupKey, std::vector<Draft>> drafts;
    for (auto& [group, names] : found) {
        const Draft like{.folder = std::get<0>(group), .group = std::get<1>(group), .base = base_of[group], .width = 0, .parts = {}, .sfv = {}};
        if (std::get<1>(group) == Group::rar_part) {
            drafts[group] = by_width(std::move(names), like);
            continue;
        }
        Draft d = like;
        for (auto& n : names) add(d, std::move(n));
        drafts[group].push_back(std::move(d));
    }

    // Each .sfv joins the sets of its folder whose parts it names; a part it names that isn't on
    // disk joins the set as missing.
    for (const auto& sfv : sfvs) {
        for (const auto& named : *sfv.names) {
            if (!plain_name(named)) continue;
            auto n = classify(named);
            if (!n) continue;
            // x.partN.rar of an old-naming set whose base is x.partN is that set's .rar, as above.
            if (n->group == Group::rar_part) {
                std::string stem = named.substr(0, named.size() - 4);
                if (drafts.contains(GroupKey(sfv.folder, Group::rar, key_of(stem)))) {
                    n = Name{.group = Group::rar, .base = std::move(stem), .number = 0, .digits = 0, .padded = false, .split = false};
                }
            }
            const auto it = drafts.find(std::tuple(sfv.folder, n->group, key_of(n->base)));
            if (it == drafts.end()) continue;
            Draft* home = n->group == Group::rar_part ? width_home(it->second, n->digits, n->padded) : &it->second.front();
            if (home == nullptr) continue;
            add(*home, numbered(*n, named, false));
            if (std::ranges::find(home->sfv, sfv.name) == home->sfv.end()) home->sfv.push_back(sfv.name);
        }
    }

    // Names that only look like pieces are no set: a .zNN is a split zip's only beside its .zip (on
    // disk or in an .sfv), and an old-naming set without its .rar is one only when it starts at .r00
    // or .r01 (game.z64, game.v64, disk.x64 and fw.s19 are other files' names).
    for (auto& [group, list] : drafts) {
        for (auto& d : list) {
            if (d.group == Group::zip && part_numbered(d, zip_itself) == nullptr) {
                std::erase_if(d.parts, [](const Numbered& p) { return p.number < zip_itself; });
            }
            if (d.group == Group::rar && !d.parts.empty() && d.parts.front().number > 2) d.parts.clear();
        }
        std::erase_if(list, [](const Draft& d) { return d.parts.empty(); });
    }

    std::vector<Set> sets;
    for (const auto& [group, list] : drafts) {
        for (const auto& d : list) sets.push_back(to_set(d, folders));
    }
    std::ranges::sort(sets, [](const Set& a, const Set& b) {
        return std::tuple(key_of(a.folder), key_of(a.parts.front().name)) < std::tuple(key_of(b.folder), key_of(b.parts.front().name));
    });
    return sets;
}

std::string problem(const Set& set) {
    if (set.naming == Naming::split_zip) return "split zip archives aren't supported";
    if (set.parts.empty()) return "it has no parts"; // not made by find
    if (!set.parts.front().on_disk) return "the set's first part is missing: " + set.parts.front().name;
    std::vector<std::string_view> missing;
    for (const auto& p : set.parts) {
        if (!p.on_disk) missing.push_back(p.name);
    }
    const std::size_t count = missing.size() + set.more_missing;
    if (missing.empty()) return {};
    if (count == 1) return std::format("{} is missing", missing.front());
    if (count == 2 && missing.size() == 2) return std::format("{} and {} are missing", missing.front(), missing.back());
    return std::format("{} and {} more parts are missing", missing.front(), count - 1);
}

std::string path_of(const Set& set, const Part& part) {
    return set.folder.empty() ? part.name : set.folder + "/" + part.name;
}

} // namespace grab::unpack_set
