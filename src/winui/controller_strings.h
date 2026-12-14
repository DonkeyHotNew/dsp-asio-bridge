// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <string_view>

namespace bridge::i18n {
void initialize();
const wchar_t *text(std::wstring_view key) noexcept;
wchar_t decimalSeparator() noexcept;
wchar_t digitGroupSeparator() noexcept;
} // namespace bridge::i18n
