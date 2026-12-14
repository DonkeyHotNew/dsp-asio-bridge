// SPDX-License-Identifier: GPL-3.0-only
#include "vac_clock.h"

#include <objbase.h>

#include <array>
#include <cstdint>
#include <cwchar>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace bridge::vac {
namespace {
constexpr wchar_t rate44100Key[] = L"Clock44100";
constexpr wchar_t rate48000Key[] = L"Clock48000";

std::wstring sectionName(const wchar_t *driver) {
    if (!driver || std::wstring_view(driver).size() != 38 || *driver != L'{') {
        return {};
    }
    CLSID clsid{};
    wchar_t text[39]{};
    if (FAILED(CLSIDFromString(driver, &clsid)) || !StringFromGUID2(clsid, text, ARRAYSIZE(text))) {
        return {};
    }
    return text;
}

unsigned readFactor(std::wstring_view value) noexcept {
    if (value.empty() || value.size() > 10 || value.find_first_not_of(L"0123456789") != value.npos) {
        return 0;
    }
    const auto factor = std::accumulate(value.begin(), value.end(), std::uint64_t{0}, [](auto previous, wchar_t digit) {
        return previous * 10 + static_cast<unsigned>(digit - L'0');
    });
    return factor <= (std::numeric_limits<unsigned>::max)() ? static_cast<unsigned>(factor) : 0;
}
} // namespace

std::optional<ClockProfile> loadClockProfile(const std::filesystem::path &file, const wchar_t *driver) {
    const auto section = sectionName(driver);
    if (section.empty() || !file.is_absolute()) {
        return {};
    }
    std::array<wchar_t, 128> fields{};
    const auto size = GetPrivateProfileSectionW(section.c_str(), fields.data(), static_cast<DWORD>(fields.size()),
                                                file.c_str());
    if (size == 0 || size >= fields.size() - 2) {
        return {};
    }
    ClockProfile profile;
    for (auto field = fields.data(); *field; field += std::wcslen(field) + 1) {
        std::wstring_view entry(field);
        const auto equals = entry.find(L'=');
        if (equals == entry.npos) {
            continue;
        }
        const auto matches = [&](const wchar_t *key) {
            return CompareStringOrdinal(field, static_cast<int>(equals), key, -1, TRUE) == CSTR_EQUAL;
        };
        if (matches(rate44100Key)) {
            profile.family44100 = readFactor(entry.substr(equals + 1));
        } else if (matches(rate48000Key)) {
            profile.family48000 = readFactor(entry.substr(equals + 1));
        }
    }
    return profile.family44100 && profile.family48000 ? std::optional{profile} : std::nullopt;
}

void saveClockProfile(const std::filesystem::path &file, const wchar_t *driver, ClockProfile profile) {
    const auto section = sectionName(driver);
    if (section.empty() || !file.is_absolute() || !profile.family44100 || !profile.family48000) {
        throw std::runtime_error("Invalid VAC calibration profile");
    }
    std::filesystem::create_directories(file.parent_path());
    auto fields = std::wstring(rate44100Key) + L'=' + std::to_wstring(profile.family44100);
    fields.push_back(L'\0');
    fields += std::wstring(rate48000Key) + L'=' + std::to_wstring(profile.family48000);
    fields.push_back(L'\0');
    if (!WritePrivateProfileSectionW(section.c_str(), fields.c_str(), file.c_str())) {
        throw wasapi::Failure{"Save VAC calibration profile", HRESULT_FROM_WIN32(GetLastError())};
    }
}
} // namespace bridge::vac
