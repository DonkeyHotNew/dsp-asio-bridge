// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>
#include <memory>
#include <new>
#include <string_view>

namespace bridge::i18n {
constexpr bool isRussianTag(std::wstring_view tag) noexcept {
    return (tag == L"ru" || tag.starts_with(L"ru-"));
}

static_assert(isRussianTag(L"ru-RU") && isRussianTag(L"ru-BY") && isRussianTag(L"ru-KZ"));
static_assert(!isRussianTag(L"en-US") && !isRussianTag(L"ja-JP") && !isRussianTag(L"de-DE"));

inline bool isSystemUiRussian() noexcept {
    const auto language = GetUserDefaultUILanguage();
    if (language != LOCALE_CUSTOM_UI_DEFAULT) {
        return PRIMARYLANGID(language) == LANG_RUSSIAN;
    }
    // Supplemental UI locales can share a custom LANGID; check the BCP 47 name.
    ULONG languageCount{}, length{};
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &languageCount, nullptr, &length)) {
        return false;
    }
    const std::unique_ptr<wchar_t[]> names{new (std::nothrow) wchar_t[length]};
    return length && names && GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &languageCount, names.get(), &length) &&
           isRussianTag(names.get());
}

inline bool isRussian() noexcept {
#ifdef BRIDGE_LOCALE_EN
    return false;
#else
    static const bool russian = isSystemUiRussian();
    return russian;
#endif
}

inline const wchar_t *languageTag() noexcept {
    return isRussian() ? L"ru-RU" : L"en-US";
}
} // namespace bridge::i18n
