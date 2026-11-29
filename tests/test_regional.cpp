#include "json.hpp"
#include "regional.hpp"

#include <doctest/doctest.h>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (GetLocaleInfoEx)

#include "util.hpp"
#endif

#include <array>
#include <cstddef>
#include <string>

using namespace grab;

#ifdef _WIN32
TEST_CASE("Windows' regional format: a locale's patterns, its names Sunday first, genitive months") {
    // Windows' own data for these locales (the user's changes left out), which the page's formatter
    // turns into dates with tests of its own.
    const auto us = regional::patterns_of(L"en-US");
    CHECK(us.short_date == "M/d/yyyy");
    CHECK(us.short_time == "h:mm tt");
    CHECK(us.long_time == "h:mm:ss tt");
    CHECK(us.am == "AM");
    CHECK(us.pm == "PM");
    CHECK(us.era == "A.D."); // as GetDateFormatEx writes "gg"
    CHECK(us.months[0] == "January");
    CHECK(us.months[11] == "December");
    CHECK(us.months_short[8] == "Sep");
    CHECK(us.months_genitive[4] == "May"); // English has no genitive: the same names
    // JavaScript's getDay() order: Sunday first, though Windows counts from Monday.
    CHECK(us.days[0] == "Sunday");
    CHECK(us.days[1] == "Monday");
    CHECK(us.days[6] == "Saturday");
    CHECK(us.days_short[0] == "Sun");
    CHECK(us.days_short[3] == "Wed");

    const auto de = regional::patterns_of(L"de-DE");
    CHECK(de.short_date == "dd.MM.yyyy");
    CHECK(de.short_time == "HH:mm");
    CHECK(de.long_time == "HH:mm:ss");
    CHECK(de.days[0] == "Sonntag");
    CHECK(de.months[2] == "März");

    // A language whose month names change with a day beside them ("1 января", not "1 январь").
    const auto ru = regional::patterns_of(L"ru-RU");
    CHECK(ru.months[0] != ru.months_genitive[0]);
    CHECK_FALSE(ru.months_genitive[0].empty());
}

TEST_CASE("Windows' regional format: the user's own, as Windows gives them now") {
    // Whatever they are on this PC (a test never changes them): the same as GetLocaleInfoEx says.
    auto info = [](LCTYPE type) {
        std::array<wchar_t, 128> text{};
        const int n = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, type, text.data(), static_cast<int>(text.size()));
        return n > 0 ? util::to_utf8(text.data()) : std::string();
    };
    const auto p = regional::user_patterns();
    CHECK(p.short_date == info(LOCALE_SSHORTDATE));
    CHECK(p.short_time == info(LOCALE_SSHORTTIME));
    CHECK(p.long_time == info(LOCALE_STIMEFORMAT));
    CHECK(p.months[0] == info(LOCALE_SMONTHNAME1));
    CHECK(p.months_short[11] == info(LOCALE_SABBREVMONTHNAME12));
    CHECK(p.days[0] == info(LOCALE_SDAYNAME7));
    CHECK(p.days[1] == info(LOCALE_SDAYNAME1));
    CHECK(p.am == info(LOCALE_S1159));
    const SYSTEMTIME day{.wYear = 2026, .wMonth = 1, .wDayOfWeek = 4, .wDay = 1, .wHour = 0, .wMinute = 0, .wSecond = 0,
                         .wMilliseconds = 0};
    std::array<wchar_t, 64> era{};
    REQUIRE(GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &day, L"gg", era.data(), static_cast<int>(era.size()), nullptr) > 0);
    CHECK(p.era == util::to_utf8(era.data()));
    CHECK_FALSE(p.short_date.empty());
    CHECK_FALSE(p.short_time.empty());
    CHECK_FALSE(p.long_time.empty());
    for (std::size_t m = 0; m < p.months.size(); ++m) {
        CAPTURE(m);
        CHECK_FALSE(p.months[m].empty());
        CHECK_FALSE(p.months_genitive[m].empty());
        CHECK_FALSE(p.months_short[m].empty());
    }
    for (std::size_t d = 0; d < p.days.size(); ++d) {
        CAPTURE(d);
        CHECK_FALSE(p.days[d].empty());
        CHECK_FALSE(p.days_short[d].empty());
    }
}
#endif

TEST_CASE("Windows' regional format as the page takes it") {
    regional::Patterns p;
    p.short_date = "dd.MM.yyyy";
    p.short_time = "HH:mm";
    p.long_time = "HH:mm:ss";
    for (std::size_t m = 0; m < p.months.size(); ++m) {
        p.months[m] = "M" + std::to_string(m + 1);
        p.months_genitive[m] = "G" + std::to_string(m + 1);
        p.months_short[m] = "m" + std::to_string(m + 1);
    }
    for (std::size_t d = 0; d < p.days.size(); ++d) {
        p.days[d] = "D" + std::to_string(d);
        p.days_short[d] = "d" + std::to_string(d);
    }
    p.am = "vorm.";
    p.pm = "nachm.";
    p.era = "n. Chr.";
    CHECK(json::stringify(regional::to_json(p)) ==
          R"({"shortDate":"dd.MM.yyyy","shortTime":"HH:mm","longTime":"HH:mm:ss",)"
          R"("months":["M1","M2","M3","M4","M5","M6","M7","M8","M9","M10","M11","M12"],)"
          R"("monthsGenitive":["G1","G2","G3","G4","G5","G6","G7","G8","G9","G10","G11","G12"],)"
          R"("monthsShort":["m1","m2","m3","m4","m5","m6","m7","m8","m9","m10","m11","m12"],)"
          R"("days":["D0","D1","D2","D3","D4","D5","D6"],"daysShort":["d0","d1","d2","d3","d4","d5","d6"],)"
          R"("am":"vorm.","pm":"nachm.","era":"n. Chr."})");
}
