#include "core/I18n.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstdint>
#include <string>

namespace st {
void setCaseLocale(const wchar_t* localeName);   // core/Utf_*.cpp
}

namespace st::i18n {

namespace {

constexpr Language kLanguages[] = {
    {"en", L"English", L"en-US"},
};

#ifndef _WIN32
constexpr const wchar_t* kMonthAbbrev[12] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                             L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
constexpr const wchar_t* kMonthName[12] = {L"January", L"February", L"March",     L"April",   L"May",      L"June",
                                           L"July",    L"August",   L"September", L"October", L"November", L"December"};
constexpr const wchar_t* kWeekdayName[7] = {L"Sunday",   L"Monday", L"Tuesday", L"Wednesday",
                                            L"Thursday", L"Friday", L"Saturday"};
constexpr const wchar_t* kDayAbbrev[7] = {L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"};
constexpr const wchar_t* kMonthDayPattern = L"MMMM d";
constexpr const wchar_t* kLongDatePattern = L"dddd, MMMM d, yyyy";

int64_t civilDays(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

int daysInMonth(int y, int m) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m == 2 && leap ? 29 : kDays[m - 1];
}

std::wstring padded(int n, int width) {
    std::wstring s = std::to_wstring(n);
    while (static_cast<int>(s.size()) < width) s.insert(s.begin(), L'0');
    return s;
}

std::wstring formatPicture(std::wstring_view pic, int y, int m, int d) {
    const int weekday = static_cast<int>(((civilDays(y, static_cast<unsigned>(m), static_cast<unsigned>(d)) % 7) + 11) % 7);
    std::wstring out;
    for (size_t i = 0; i < pic.size();) {
        const wchar_t c = pic[i];
        if (c == L'\'') {
            ++i;
            while (i < pic.size()) {
                if (pic[i] == L'\'') {
                    if (i + 1 < pic.size() && pic[i + 1] == L'\'') {
                        out += L'\'';
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                out += pic[i++];
            }
            continue;
        }
        size_t n = 1;
        while (i + n < pic.size() && pic[i + n] == c) ++n;
        switch (c) {
        case L'd':
            out += n == 1 ? std::to_wstring(d)
                   : n == 2 ? padded(d, 2)
                   : n == 3 ? std::wstring(kDayAbbrev[weekday])
                            : std::wstring(kWeekdayName[weekday]);
            break;
        case L'M':
            out += n == 1 ? std::to_wstring(m)
                   : n == 2 ? padded(m, 2)
                   : n == 3 ? std::wstring(kMonthAbbrev[m - 1])
                            : std::wstring(kMonthName[m - 1]);
            break;
        case L'y': out += n == 1 ? std::to_wstring(y % 100) : n == 2 ? padded(y % 100, 2) : padded(y, 4); break;
        case L'g': break;
        default: out.append(n, c);
        }
        i += n;
    }
    return out;
}
#else
std::wstring localeString(LCTYPE type) {
    wchar_t buf[128];
    const int n = GetLocaleInfoEx(localeName(), type, buf, 128);
    return n > 1 ? std::wstring(buf, static_cast<size_t>(n - 1)) : std::wstring();
}
#endif

} // namespace

std::span<const Language> languages() { return kLanguages; }
const Language& current() { return kLanguages[0]; }
const Language& resolve(std::string_view) { return kLanguages[0]; }

void init(std::string_view) { setCaseLocale(kLanguages[0].locale); }

std::wstring format(std::wstring_view pattern, std::initializer_list<std::wstring_view> args) {
    std::wstring out;
    out.reserve(pattern.size() + 16);
    auto arg = args.begin();
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == L'{' && i + 1 < pattern.size() && pattern[i + 1] == L'}' && arg != args.end()) {
            out += *arg++;
            ++i;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

std::wstring format(std::wstring_view pattern, long long n) {
    const std::wstring s = std::to_wstring(n);
    return format(pattern, {s});
}

std::wstring plural(const wchar_t* one, const wchar_t* other, long long n) {
    const std::wstring shown = number(n);
    return format((n == 1 || n == -1) ? one : other, {shown});
}

std::wstring plural(const wchar_t* one, const wchar_t* other, long long n, std::initializer_list<std::wstring_view> args) {
    return format((n == 1 || n == -1) ? one : other, args);
}

std::wstring monthAbbrev(int month) {
    if (month < 1 || month > 12) return {};
#ifdef _WIN32
    std::wstring s = localeString(LOCALE_SABBREVMONTHNAME1 + static_cast<LCTYPE>(month - 1));
    while (!s.empty() && s.back() == L'.') s.pop_back();
    return s;
#else
    return kMonthAbbrev[month - 1];
#endif
}

std::wstring monthName(int month) {
    if (month < 1 || month > 12) return {};
#ifdef _WIN32
    return localeString(LOCALE_SMONTHNAME1 + static_cast<LCTYPE>(month - 1));
#else
    return kMonthName[month - 1];
#endif
}

std::wstring weekdayName(int weekday) {
    if (weekday < 0 || weekday > 6) return {};
#ifdef _WIN32
    return localeString(LOCALE_SDAYNAME1 + static_cast<LCTYPE>(weekday == 0 ? 6 : weekday - 1));
#else
    return kWeekdayName[weekday];
#endif
}

std::wstring number(int64_t n) {
#ifdef _WIN32
    std::wstring sep = localeString(LOCALE_STHOUSAND);
    if (sep.empty()) sep = L",";
#else
    const std::wstring sep = L",";
#endif
    const uint64_t absVal = n < 0 ? static_cast<uint64_t>(-(n + 1)) + 1ULL : static_cast<uint64_t>(n);
    const std::wstring digits = std::to_wstring(absVal);
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += sep;
        out += digits[i];
    }
    return n < 0 ? L"-" + out : out;
}

wchar_t decimalSeparator() {
#ifdef _WIN32
    const std::wstring s = localeString(LOCALE_SDECIMAL);
    return s.empty() ? L'.' : s[0];
#else
    return L'.';
#endif
}

std::wstring dayAbbrev(int weekday) {
    if (weekday < 0 || weekday > 6) return {};
#ifdef _WIN32
    return localeString(LOCALE_SABBREVDAYNAME1 + static_cast<LCTYPE>(weekday == 0 ? 6 : weekday - 1));
#else
    return kDayAbbrev[weekday];
#endif
}

std::wstring monthDayPattern() {
#ifdef _WIN32
    wchar_t picture[80] = L"MMMM d";
    GetLocaleInfoEx(localeName(), LOCALE_SMONTHDAY, picture, 80);
    return picture;
#else
    return kMonthDayPattern;
#endif
}

std::wstring formatDate(std::wstring_view picture, int year, int month, int day) {
    if (year < 1601 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31) return {};
#ifdef _WIN32
    SYSTEMTIME t{};
    t.wYear = static_cast<WORD>(year);
    t.wMonth = static_cast<WORD>(month);
    t.wDay = static_cast<WORD>(day);
    const std::wstring pic(picture);
    wchar_t buf[128];
    if (GetDateFormatEx(localeName(), 0, &t, pic.c_str(), buf, 128, nullptr) <= 0) return {};
    return buf;
#else
    if (day > daysInMonth(year, month)) return {};
    return formatPicture(picture, year, month, day);
#endif
}

std::wstring longDate(int year, int month, int day) {
    if (year < 1601 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31) return {};
#ifdef _WIN32
    SYSTEMTIME t{};
    t.wYear = static_cast<WORD>(year);
    t.wMonth = static_cast<WORD>(month);
    t.wDay = static_cast<WORD>(day);
    wchar_t buf[128];
    if (GetDateFormatEx(localeName(), DATE_LONGDATE, &t, nullptr, buf, 128, nullptr) <= 0) return {};
    return buf;
#else
    if (day > daysInMonth(year, month)) return {};
    return formatPicture(kLongDatePattern, year, month, day);
#endif
}

} // namespace st::i18n
