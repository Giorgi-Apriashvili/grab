#include "regional.hpp"

#include "json.hpp"

#include <array>
#include <cstddef>
#include <string>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include "util.hpp"
#endif

namespace grab::regional {

namespace {

#ifdef _WIN32
// The patterns and names of `locale` (LOCALE_NAME_USER_DEFAULT: the user's, with their changes);
// "" for one Windows doesn't give.
Patterns read(const wchar_t* locale) {
    const LCTYPE own = locale == LOCALE_NAME_USER_DEFAULT ? 0 : LOCALE_NOUSEROVERRIDE;
    auto info = [&](LCTYPE type) {
        std::array<wchar_t, 128> text{};
        const int n = GetLocaleInfoEx(locale, type | own, text.data(), static_cast<int>(text.size()));
        return n > 0 ? util::to_utf8(text.data()) : std::string();
    };
    Patterns p;
    p.short_date = info(LOCALE_SSHORTDATE);
    p.short_time = info(LOCALE_SSHORTTIME);
    p.long_time = info(LOCALE_STIMEFORMAT);
    for (std::size_t m = 0; m < p.months.size(); ++m) {
        const auto k = static_cast<LCTYPE>(m);
        p.months[m] = info(LOCALE_SMONTHNAME1 + k);
        p.months_genitive[m] = info((LOCALE_SMONTHNAME1 + k) | LOCALE_RETURN_GENITIVE_NAMES);
        p.months_short[m] = info(LOCALE_SABBREVMONTHNAME1 + k);
    }
    // Windows counts from Monday (LOCALE_SDAYNAME1), JavaScript from Sunday (Windows' 7th).
    for (std::size_t d = 0; d < p.days.size(); ++d) {
        const auto k = static_cast<LCTYPE>((d + 6) % 7);
        p.days[d] = info(LOCALE_SDAYNAME1 + k);
        p.days_short[d] = info(LOCALE_SABBREVDAYNAME1 + k);
    }
    p.am = info(LOCALE_S1159);
    p.pm = info(LOCALE_S2359);
    // Windows has no locale value for the era: GetDateFormatEx writes it for a pattern of just "gg"
    // (no flags: it takes no LOCALE_NOUSEROVERRIDE with a pattern of its own).
    const SYSTEMTIME day{.wYear = 2026, .wMonth = 1, .wDayOfWeek = 4, .wDay = 1, .wHour = 0, .wMinute = 0, .wSecond = 0,
                         .wMilliseconds = 0};
    std::array<wchar_t, 64> era{};
    const int n = GetDateFormatEx(locale, 0, &day, L"gg", era.data(), static_cast<int>(era.size()), nullptr);
    p.era = n > 0 ? util::to_utf8(era.data()) : std::string();
    return p;
}
#endif

template <std::size_t N>
json::Value names(const std::array<std::string, N>& list) {
    json::Value out = json::Value::make_array();
    for (const auto& name : list) out.push(json::Value::make_string(name));
    return out;
}

} // namespace

Patterns user_patterns() {
#ifdef _WIN32
    return read(LOCALE_NAME_USER_DEFAULT);
#else
    return {};
#endif
}

#ifdef _WIN32
Patterns patterns_of(const wchar_t* locale) { return read(locale); }
#endif

json::Value to_json(const Patterns& p) {
    using json::Value;
    Value v = Value::make_object();
    v.set("shortDate", Value::make_string(p.short_date));
    v.set("shortTime", Value::make_string(p.short_time));
    v.set("longTime", Value::make_string(p.long_time));
    v.set("months", names(p.months));
    v.set("monthsGenitive", names(p.months_genitive));
    v.set("monthsShort", names(p.months_short));
    v.set("days", names(p.days));
    v.set("daysShort", names(p.days_short));
    v.set("am", Value::make_string(p.am));
    v.set("pm", Value::make_string(p.pm));
    v.set("era", Value::make_string(p.era));
    return v;
}

} // namespace grab::regional
