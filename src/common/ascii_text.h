// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bridge::ascii {
inline constexpr char hex[] = "0123456789ABCDEF";

inline bool printable(unsigned value) noexcept {
    return value >= 0x20 && value <= 0x7e && value != '%';
}

inline bool isFileText(std::string_view value) noexcept {
    return std::ranges::all_of(value, [](unsigned char ch) {
        return (ch >= ' ' && ch <= '~') || ch == '\t' || ch == '\r' || ch == '\n';
    });
}
// INI values escape UTF-16 code units. Keep ordinary Windows backslashes
// readable and escape '%' itself so an escape-looking filename round-trips.
template <typename Character>
std::string encode(std::basic_string_view<Character> value) {
    static_assert(sizeof(Character) == 1 || sizeof(Character) == 2);
    std::string result;
    result.reserve(value.size());
    for (size_t index = 0; index < value.size(); ++index) {
        const auto unit = static_cast<std::uint16_t>(value[index]) &
                          (sizeof(Character) == 1 ? 0xffu : 0xffffu);
        const bool iniSyntax = sizeof(Character) == 2 &&
                               (unit == '"' || unit == '\'' ||
                                (unit == ' ' && (index == 0 || index + 1 == value.size())));
        if (printable(unit) && !iniSyntax) {
            result += static_cast<char>(unit);
            continue;
        }
        result += '%';
        for (int shift = static_cast<int>(sizeof(Character) * 8) - 4; shift >= 0; shift -= 4) {
            result += hex[(unit >> shift) & 0xf];
        }
    }
    return result;
}

inline std::wstring decode(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (size_t index = 0; index < value.size(); ++index) {
        auto unit = value[index];
        if (unit == '%' && index + 4 < value.size()) {
            unit = 0;
            for (int digit = 0; digit < 4; ++digit) {
                const auto ch = value[++index];
                if (ch < L'0' || (ch > L'9' && (ch < L'A' || ch > L'F'))) {
                    throw std::runtime_error("Invalid ASCII settings escape");
                }
                unit = static_cast<wchar_t>((unit << 4) | (ch <= L'9' ? ch - L'0' : ch - L'A' + 10));
            }
        } else if (!printable(unit)) {
            throw std::runtime_error("Invalid ASCII settings value");
        }
        result += unit;
    }
    return result;
}

inline std::wstring decode(std::string_view value) {
    return decode(std::wstring(value.begin(), value.end()));
}
} // namespace bridge::ascii
