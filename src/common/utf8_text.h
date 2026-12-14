// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>

#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace bridge {
inline std::string toUtf8(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        throw std::runtime_error("Unicode text is too long");
    }
    const auto length = static_cast<int>(value.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                                         nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(bytes), '\0');
    if (bytes <= 0 || WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), length,
                                         result.data(), bytes, nullptr, nullptr) != bytes) {
        throw std::runtime_error("Invalid Unicode text");
    }
    return result;
}
} // namespace bridge
