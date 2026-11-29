#pragma once

// Windows' regional format for dates and times (Settings → Interface's "Like Windows", SETTINGS.md
// 3.6): the current user's own patterns and names, which grab-gui sends to its page at init and
// again when Windows says they changed (WM_SETTINGCHANGE "intl"). The page's one formatter turns a
// time into text with them: its own Intl can't see a format the user customised. The grab command
// never uses them: it keeps ISO dates.

#include "json.hpp"

#include <array>
#include <string>

namespace grab::regional {

struct Patterns {
    std::string short_date; // LOCALE_SSHORTDATE: "dd.MM.yyyy", "M/d/yyyy"
    std::string short_time; // LOCALE_SSHORTTIME: "HH:mm", "h:mm tt"
    std::string long_time;  // LOCALE_STIMEFORMAT: "HH:mm:ss", for the seconds (tooltips, Properties)
    std::array<std::string, 12> months{};          // January..December (LOCALE_SMONTHNAME1..12)
    std::array<std::string, 12> months_genitive{}; // the same as a date with its day says them ("1 января")
    std::array<std::string, 12> months_short{};    // LOCALE_SABBREVMONTHNAME1..12
    std::array<std::string, 7> days{};             // Sunday..Saturday, as JavaScript's getDay() counts
    std::array<std::string, 7> days_short{};
    std::string am; // LOCALE_S1159
    std::string pm; // LOCALE_S2359
    std::string era; // a pattern's g or gg as Windows writes it for a Gregorian date: "A.D."
    bool operator==(const Patterns&) const = default;
};

// The current user's, read now (GetLocaleInfoEx with LOCALE_NAME_USER_DEFAULT), so a change in
// Region settings shows at the next read. One Windows doesn't give is empty; all are, elsewhere.
[[nodiscard]] Patterns user_patterns();
#ifdef _WIN32
// A locale's own, as Windows has them for `locale` (L"de-DE"), without the user's changes: what
// the tests can count on.
[[nodiscard]] Patterns patterns_of(const wchar_t* locale);
#endif

// As the page takes them: {"shortDate", "shortTime", "longTime", "months", "monthsGenitive",
// "monthsShort", "days", "daysShort", "am", "pm", "era"}, the names as arrays.
[[nodiscard]] json::Value to_json(const Patterns& p);

} // namespace grab::regional
