#include "local_name.hpp"

#include "rclone_encoding.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::local {

namespace {

void append_utf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// One piece of a name: a character, or a byte that isn't UTF-8 (as Go's utf8.DecodeRune sees it,
// which rclone uses: an invalid sequence costs one byte).
struct Piece {
    char32_t rune = 0;
    int bad = -1; // the byte, when not UTF-8
};

std::vector<Piece> pieces(std::string_view s) {
    std::vector<Piece> out;
    std::size_t i = 0;
    auto cont = [&](std::size_t k) { return k < s.size() && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80; };
    auto at = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    while (i < s.size()) {
        const unsigned char c = at(i);
        std::size_t n = 0;
        char32_t r = 0;
        if (c < 0x80) {
            n = 1;
            r = c;
        } else if (c >= 0xC2 && c <= 0xDF && cont(i + 1)) {
            n = 2;
            r = (c & 0x1F) << 6 | (at(i + 1) & 0x3F);
        } else if (c >= 0xE0 && c <= 0xEF && cont(i + 1) && cont(i + 2)) {
            const unsigned char d = at(i + 1);
            const bool ok = (c == 0xE0 && d >= 0xA0) || (c == 0xED && d <= 0x9F) || (c != 0xE0 && c != 0xED);
            if (ok) {
                n = 3;
                r = (c & 0x0F) << 12 | (d & 0x3F) << 6 | (at(i + 2) & 0x3F);
            }
        } else if (c >= 0xF0 && c <= 0xF4 && cont(i + 1) && cont(i + 2) && cont(i + 3)) {
            const unsigned char d = at(i + 1);
            const bool ok = (c == 0xF0 && d >= 0x90) || (c == 0xF4 && d <= 0x8F) || (c != 0xF0 && c != 0xF4);
            if (ok) {
                n = 4;
                r = (c & 0x07) << 18 | (d & 0x3F) << 12 | (at(i + 2) & 0x3F) << 6 | (at(i + 3) & 0x3F);
            }
        }
        if (n == 0) {
            out.push_back(Piece{0, c});
            ++i;
        } else {
            out.push_back(Piece{r, -1});
            i += n;
        }
    }
    return out;
}

// Bidi controls: marks, embeddings, overrides and isolates. They make a name read otherwise
// than it is ("invoice<U+202E>fdp.exe" shows as "invoiceexe.pdf"), in grab's window and in
// Explorer alike (review G51).
bool is_bidi(char32_t r) {
    return r == 0x061C || r == 0x200E || r == 0x200F || (r >= 0x202A && r <= 0x202E) || (r >= 0x2066 && r <= 0x2069);
}

std::string without_bidi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const auto& p : pieces(s)) {
        if (p.bad >= 0) out += static_cast<char>(p.bad);
        else if (!is_bidi(p.rune)) append_utf8(out, p.rune);
    }
    return out;
}

char32_t upper(char32_t c) { return c >= U'a' && c <= U'z' ? c - 32 : c; }

// The nine characters Windows reserves in a name.
bool reserved(char32_t r) {
    return r == U'\\' || r == U'/' || r == U':' || r == U'*' || r == U'?' || r == U'"' || r == U'<' || r == U'>' ||
           r == U'|';
}

// Characters a name can hold that show nothing: the soft hyphen, the combining grapheme joiner,
// the Hangul fillers, Khmer's inherent vowels, the Mongolian variation selectors and vowel
// separator, zero-width ones and word joiners, line and paragraph separators, invisible
// operators, variation selectors, the BOM, interlinear annotation marks, tag characters.
bool invisible(char32_t r) {
    return r == 0x00AD || r == 0x034F || r == 0x115F || r == 0x1160 || r == 0x17B4 || r == 0x17B5 ||
           (r >= 0x180B && r <= 0x180E) || (r >= 0x200B && r <= 0x200F) || (r >= 0x2028 && r <= 0x202E) ||
           (r >= 0x2060 && r <= 0x206F) || r == 0x3164 || (r >= 0xFE00 && r <= 0xFE0F) || r == 0xFEFF ||
           r == 0xFFA0 || (r >= 0xFFF9 && r <= 0xFFFB) || (r >= 0xE0000 && r <= 0xE007F) ||
           (r >= 0xE0100 && r <= 0xE01EF);
}

// Those of them no script or emoji needs, so that a name with one only looks like another: the zero-width
// space, the word joiner and the invisible operators, the BOM, the soft hyphen. Not the joiners and variation
// selectors, which Persian and Indic words and emoji are written with. The window marks the same ones (app.js,
// HIDDEN).
bool zero_width(char32_t r) { return r == 0x00AD || r == 0x200B || (r >= 0x2060 && r <= 0x2064) || r == 0xFEFF; }

// Combining marks: one alone merges into the letter before it (a:b with U+0301 would be "áb").
bool combining(char32_t r) {
    return (r >= 0x0300 && r <= 0x036F) || (r >= 0x1AB0 && r <= 0x1AFF) || (r >= 0x1DC0 && r <= 0x1DFF) ||
           (r >= 0x20D0 && r <= 0x20FF) || (r >= 0xFE20 && r <= 0xFE2F);
}

// grab's look-alikes: rclone's mapping (FromStandardName), the name read in grab's form: a byte
// that isn't UTF-8 may come as ‛XX (rclone_enc::grab_path) or raw, and lands the same either way.
std::string looks_alike(std::string_view remote_name) {
    return rclone_enc::encode(rclone_enc::decode(without_bidi(remote_name), rclone_enc::grab_path),
                              rclone_enc::windows);
}

// The server's own name with `m`'s character for each of the nine and each control character; the
// rest as the look-alikes make it.
std::string replaced(std::string_view remote_name, const Mapping& m) {
    const std::string_view with = m.replace;
    const std::string raw = rclone_enc::decode(without_bidi(remote_name), rclone_enc::grab_path);
    if (raw == ".") return "．";
    if (raw == "..") return "．．";
    std::string out;
    out.reserve(raw.size());
    for (const auto& p : pieces(raw)) {
        if (p.bad >= 0) out += std::format("‛{:02X}", p.bad);
        else if (p.rune < 0x20 || reserved(p.rune)) out += with;
        else append_utf8(out, p.rune);
    }
    // Windows drops a last space or period: the look-alikes' ␠ and ． (the replacement too, when
    // it is a space and ends the name).
    if (out.ends_with(' ')) {
        out.pop_back();
        out += "␠";
    } else if (out.ends_with('.')) {
        out.pop_back();
        out += "．";
    }
    return out;
}

} // namespace

std::string replace_problem(std::string_view c) {
    if (c.empty()) return {};
    const auto ps = pieces(c);
    if (ps.size() != 1) return "one character only";
    if (ps.front().bad >= 0) return "not a character grab can read";
    const char32_t r = ps.front().rune;
    if (reserved(r)) return "Windows can't use that character in a name either";
    if (r < 0x20 || (r >= 0x7F && r <= 0x9F)) return "a control character can't be seen in a name";
    if (r == U'.') return "a period would change a file's type (a:exe would become a.exe)";
    if (is_bidi(r) || invisible(r) || combining(r)) return "that character can't be seen in a name";
    return {};
}

bool is_device(std::string_view local_name) {
    // The part before the first period, trailing spaces aside, as Windows compares it.
    auto base = local_name.substr(0, local_name.find('.'));
    while (base.ends_with(' ')) base.remove_suffix(1);
    std::u32string b;
    for (const auto& p : pieces(base)) b += upper(p.rune);
    if (b == U"CON" || b == U"PRN" || b == U"AUX" || b == U"NUL" || b == U"CONIN$" || b == U"CONOUT$") return true;
    if (b.size() == 4 && (b.starts_with(U"COM") || b.starts_with(U"LPT"))) {
        const char32_t d = b[3];
        return (d >= U'0' && d <= U'9') || d == U'¹' || d == U'²' || d == U'³';
    }
    return false;
}

bool is_short_name(std::string_view local_name) {
    // NAME~N or NAME~N.EXT as Windows makes them: up to 8 ASCII characters ending in ~ and a
    // number, up to 3 after a single period. Windows finds them in any case.
    const auto dot = local_name.find('.');
    const auto base = local_name.substr(0, dot);
    if (dot != std::string_view::npos) {
        const auto ext = local_name.substr(dot + 1);
        if (ext.empty() || ext.size() > 3 || ext.find('.') != std::string_view::npos) return false;
    }
    if (base.size() < 3 || base.size() > 8) return false;
    if (!std::ranges::all_of(local_name, [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return false;
    const auto tilde = base.rfind('~');
    if (tilde == std::string_view::npos || tilde == 0 || tilde + 1 == base.size()) return false;
    return std::ranges::all_of(base.substr(tilde + 1), [](char c) { return c >= '0' && c <= '9'; });
}

std::string name(std::string_view remote_name, const Mapping& m) {
    std::string out = m.replace.empty() ? looks_alike(remote_name) : replaced(remote_name, m);
    if (out.empty()) return "_"; // nothing but bidi controls
    if (is_device(out) || is_short_name(out)) out.insert(std::min(out.find('.'), out.size()), "_");
    return out;
}

std::string bidi_visible(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto& p : pieces(text)) {
        if (p.bad >= 0) out += static_cast<char>(p.bad);
        else if (is_bidi(p.rune) || zero_width(p.rune)) out += std::format("⟨U+{:04X}⟩", static_cast<std::uint32_t>(p.rune));
        else append_utf8(out, p.rune);
    }
    return out;
}

std::string log_visible(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto& p : pieces(text)) {
        const auto r = static_cast<std::uint32_t>(p.rune);
        const bool breaks = (r >= 0x80 && r <= 0x9F) || r == 0x2028 || r == 0x2029;
        if (p.bad >= 0) out += std::format("\\x{:02x}", p.bad);
        else if (is_bidi(p.rune) || zero_width(p.rune) || breaks) out += std::format("⟨U+{:04X}⟩", r);
        else append_utf8(out, p.rune);
    }
    return out;
}

std::string outside_text(std::string_view text, std::size_t most) {
    std::string out;
    std::size_t count = 0;
    bool gap = false; // something that doesn't show came since the last character
    for (const auto& p : pieces(text)) {
        const auto r = static_cast<std::uint32_t>(p.rune);
        const bool shows = p.bad < 0 && r > 0x20 && r != 0x7F && !(r >= 0x80 && r <= 0xA0) && !is_bidi(p.rune) &&
                           !invisible(p.rune) && !(r >= 0xE000 && r <= 0xF8FF) && (r & 0xFFFE) != 0xFFFE;
        if (!shows) {
            gap = true;
            continue;
        }
        const bool space = gap && count > 0;
        gap = false;
        if (count + (space ? 2 : 1) > most) break;
        if (space) out += ' ';
        append_utf8(out, p.rune);
        count += space ? 2 : 1;
    }
    return out;
}

namespace {

// Whether `r` can't be told from what is around it: it shows nothing, or is a space that isn't the plain one. The
// window marks the same ones in a server's name (app.js, UNSEEN): change both together.
bool hidden(char32_t r) {
    const bool space = r == 0x00A0 || r == 0x1680 || (r >= 0x2000 && r <= 0x200A) || r == 0x202F || r == 0x205F || r == 0x3000;
    return space || is_bidi(r) || invisible(r);
}

} // namespace

std::string hidden_character(std::string_view typed) {
    for (const auto& p : pieces(typed)) {
        if (p.bad < 0 && hidden(p.rune)) return std::format("U+{:04X}", static_cast<std::uint32_t>(p.rune));
    }
    return {};
}

std::string shown(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto& p : pieces(text)) {
        const auto r = static_cast<std::uint32_t>(p.rune);
        const bool control = r < 0x20 || (r >= 0x7F && r <= 0x9F) || r == 0x2028 || r == 0x2029;
        if (p.bad >= 0) out += std::format("\\x{:02x}", p.bad);
        else if (control || hidden(p.rune)) out += std::format("⟨U+{:04X}⟩", r);
        else append_utf8(out, p.rune);
    }
    return out;
}

std::filesystem::path::string_type key(const std::filesystem::path& p) {
    auto s = p.native();
#ifdef _WIN32
    // As NTFS does: upper case, the same in every locale.
    if (!s.empty()) {
        std::wstring up(s.size(), L'\0');
        const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, s.data(), static_cast<int>(s.size()),
                                    up.data(), static_cast<int>(up.size()), nullptr, nullptr, 0);
        if (n > 0) {
            up.resize(static_cast<std::size_t>(n));
            return up;
        }
    }
#endif
    return s;
}

std::filesystem::path relative(std::string_view remote_rel, const Mapping& m) {
    std::filesystem::path out;
    while (!remote_rel.empty()) {
        const auto slash = remote_rel.find('/');
        if (const auto part = remote_rel.substr(0, slash); !part.empty()) out /= util::path_from_utf8(name(part, m));
        if (slash == std::string_view::npos) break;
        remote_rel.remove_prefix(slash + 1);
    }
    return out;
}

} // namespace grab::local
