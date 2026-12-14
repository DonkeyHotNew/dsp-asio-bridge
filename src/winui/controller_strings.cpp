// SPDX-License-Identifier: GPL-3.0-only
#include "pch.h"
#include "controller_strings.h"
#include "ui_language.h"

#include <winrt/Microsoft.Windows.ApplicationModel.Resources.h>
#include <winrt/Microsoft.Windows.Globalization.h>

#include <map>
#include <string>

namespace bridge::i18n {
namespace {
std::map<std::wstring, std::wstring, std::less<>> strings;
}

void initialize() {
    using namespace winrt::Microsoft::Windows::ApplicationModel::Resources;
    winrt::Microsoft::Windows::Globalization::ApplicationLanguages::PrimaryLanguageOverride(languageTag());
    const ResourceManager manager{ResourceLoader::GetDefaultResourceFilePath()};
    const auto context = manager.CreateResourceContext();
    context.QualifierValues().Insert(L"Language", languageTag());
    const auto map = manager.MainResourceMap().GetSubtree(L"Resources");
    // The FIFO worker reads this immutable snapshot without a WinRT apartment.
    for (std::uint32_t index = 0; index < map.ResourceCount(); ++index) {
        const auto entry = map.GetValueByIndex(index, context);
        const auto key = entry.Key();
        const std::wstring_view name{key};
        strings.emplace(name.substr(name.find_last_of(L'/') + 1), entry.Value().ValueAsString());
    }
}

const wchar_t *text(std::wstring_view key) noexcept {
    const auto item = strings.find(key);
    return item == strings.end() ? L"?" : item->second.c_str();
}

wchar_t decimalSeparator() noexcept {
    return isRussian() ? L',' : L'.';
}

wchar_t digitGroupSeparator() noexcept {
    return isRussian() ? L'\u202f' : L',';
}
} // namespace bridge::i18n
