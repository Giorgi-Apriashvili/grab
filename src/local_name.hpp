#pragma once

// File names from the server as Windows file names. A Linux name can hold characters that mean
// something else on Windows: `..\x` climbs out of the download folder, `C:\x` and `\\host\share\x`
// are absolute, `a:b` writes an NTFS stream, `CON` is a device, a trailing dot or space is dropped.
// Every remote name becomes a local one here, the way rclone writes it on Windows (the Windows
// encoding of the name's Standard decoding, rclone_encoding.hpp), so grab's files have the names
// 0.20's rclone fallback gave them. Checked against rclone 1.75.1's real output over SFTP (review
// G24, 2026-10-22: "AC／DC", "del␡", "．"). Except:
//   - device names get "_" (rclone writes them through \\?\ paths few programs can open);
//   - names shaped like 8.3 short names get "_": on a volume that makes short names, "REPORT~1.DOC"
//     is also the name of an existing "Report for the board.docx" (review G167);
//   - bidi controls are dropped: "invoice<U+202E>fdp.exe" shows as "invoiceexe.pdf" (review G51).
// Or, when the user chose one (SETTINGS.md decision 4, [grab] name_replace), one character in
// place of each character Windows can't have in a name (Mapping).

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace grab::local {

// How name() makes what Windows can't take: grab's look-alikes (the default), or one character
// the user chose ([grab] name_replace, Settings → Transfers) in place of each of the nine
// characters Windows reserves (\ / : * ? " < > |) and each control character (U+0000-U+001F).
// Everything else keeps the look-alikes' rules: ． or ␠ for a last period or space, ． and ．．
// for "." and "..", ‛ and the hex of a byte that isn't UTF-8, "_" after a device or 8.3-shaped
// name, bidi controls dropped. A download keeps the mapping it was added with (its partial file
// is found by its name), so a change applies to downloads added after it.
struct Mapping {
    std::string replace; // one character (UTF-8), as replace_problem allows; empty: the look-alikes
    bool operator==(const Mapping&) const = default;
};

// Why `c` can't take the place of the characters Windows can't use; "" when it can (an empty `c`
// is the look-alikes). It must be one character that Windows can have in a name and that shows:
// not one of the nine, a control character (C0, DEL, C1), a period (a:exe would become a.exe, a
// program), a bidi control or another invisible one (soft hyphen, zero-width ones, the BOM). A
// space is allowed: one that would end a name becomes ␠, as a server's last space does.
[[nodiscard]] std::string replace_problem(std::string_view c);

// One name (no '/'), safe on Windows:
//   \ : * ? " < > |  ->  ＼ ： ＊ ？ ＂ ＜ ＞ ｜ (fullwidth); control characters -> ␀..␟;
//   the last character, when a space or a period -> ␠ or ．; "." and ".." -> ． and ．．;
//   rclone's own replacements in the name (／ ␡ ␀..␟) as the characters they stand for, the
//   Windows ones with ‛ before them (‛ itself: ‛‛); bytes that aren't UTF-8 -> ‛ and their hex;
//   a device name (CON, PRN, AUX, NUL, COM0-9, LPT0-9, before any extension) or one shaped like
//   an 8.3 short name -> "_" after it: CON_, nul_.txt, REPORT~1_.DOC; bidi controls dropped.
// With a replacement character (`m`), the server's own name (grab's form read back) with that
// character for each of the nine and each control character: a:b -> a_b, tab<TAB>x -> tab_x; the
// rest as above, without rclone's ‛ before look-alikes already in the name (they don't stand for
// anything then): a：b stays a：b. Two names can then meet (a:b and a?b): a folder's files are
// told apart by settle_names, a command's picks by pick_targets.
[[nodiscard]] std::string name(std::string_view remote_name, const Mapping& m = {});

// Whether a name (as name() makes it) is a Windows device name.
[[nodiscard]] bool is_device(std::string_view local_name);
// Whether a name (as name() makes it) could be a file's 8.3 short name ("REPORT~1.DOC").
[[nodiscard]] bool is_short_name(std::string_view local_name);
// `text` with each bidi control shown as "⟨U+202E⟩", so a server's name can't read backwards on screen, and
// so the characters that only make a name look like another (U+200B, U+2060, U+FEFF, the soft hyphen). The
// window does the same (app.js).
[[nodiscard]] std::string bidi_visible(std::string_view text);
// `text` for a line of grab's log (log.hpp), and for a message of the command that may hold a server's
// name: as bidi_visible shows it, and the same for the C1 controls (U+0080 to U+009F, NEL among them) and
// the line and paragraph separators (U+2028, U+2029), which many readers break a line at; a byte that isn't
// UTF-8 as \xNN, so the file stays UTF-8 whatever a server's name holds.
[[nodiscard]] std::string log_visible(std::string_view text);
// `text` as a message may quote it when it comes from outside grab: what a server said before its
// hello, an agent's comment, a prompt (ADD-SERVER.md 5.6). Printable characters only: control
// characters, line breaks, bytes that aren't UTF-8, bidi controls and characters that show nothing
// become one space between what is left (none at the ends), so it can't start a line in grab.log,
// drive the console or read backwards. At most `most` characters.
[[nodiscard]] std::string outside_text(std::string_view text, std::size_t most);
// The first character of `typed` (a name, a host, a user) that can't be told from what is around it, as
// "U+200B": one that shows nothing, a bidi control, a space that isn't the plain one. "" for none.
[[nodiscard]] std::string hidden_character(std::string_view typed);
// A saved server's name or user as grab prints it: each character hidden_character finds shown as
// "⟨U+200B⟩", control characters and line separators too, so two names that look the same can be told apart.
[[nodiscard]] std::string shown(std::string_view text);

// A local path as Windows compares names (ignoring case), for sets of paths.
[[nodiscard]] std::filesystem::path::string_type key(const std::filesystem::path& p);

// A relative remote path (a/b/c) as a local one, each part through name(); empty parts dropped.
// Every part is a plain name (no separator, drive, "." or ".."), so `dest / relative(x)` stays
// below dest for any x, with either mapping.
[[nodiscard]] std::filesystem::path relative(std::string_view remote_rel, const Mapping& m = {});

} // namespace grab::local
