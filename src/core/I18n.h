#pragma once
// English-only UI formatting, pluralization, numbers, and dates (en-US).
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace st::i18n {

struct Language {
    const char* code;
    const wchar_t* name;
    const wchar_t* locale;
};

std::span<const Language> languages();
const Language& resolve(std::string_view code);
void init(std::string_view code = "en");
const Language& current();
inline const char* code() { return current().code; }
inline const wchar_t* localeName() { return current().locale; }
inline bool isSource() { return true; }

// Replaces each "{}" in `pattern` with the next argument, in order.
std::wstring format(std::wstring_view pattern, std::initializer_list<std::wstring_view> args);
std::wstring format(std::wstring_view pattern, long long n);

// Selects `one` when |n| == 1 and `other` otherwise, then formats with `number(n)` or `args`.
std::wstring plural(const wchar_t* one, const wchar_t* other, long long n);
std::wstring plural(const wchar_t* one, const wchar_t* other, long long n, std::initializer_list<std::wstring_view> args);

// Locale data (en-US).
std::wstring monthAbbrev(int month);     // 1..12: "Jan" .. "Dec"
std::wstring monthName(int month);       // 1..12: "January" .. "December"
std::wstring weekdayName(int weekday);   // 0 = Sunday .. 6: "Sunday" .. "Saturday"
std::wstring number(int64_t n);          // digit grouping: "1,234,567"
wchar_t decimalSeparator();              // '.'
std::wstring dayAbbrev(int weekday);     // 0 = Sunday .. 6: "Sun" .. "Sat"

std::wstring monthDayPattern();          // "MMMM d"
std::wstring formatDate(std::wstring_view picture, int year, int month, int day);
std::wstring longDate(int year, int month, int day);   // "Thursday, September 3, 2026"

} // namespace st::i18n
