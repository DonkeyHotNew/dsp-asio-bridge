// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "vac_audio.h"

#include <filesystem>

namespace bridge::vac {
inline constexpr unsigned nominalClock = 1'000'000'000;

struct ClockProfile {
    unsigned family44100{};
    unsigned family48000{};

    unsigned forRate(unsigned rate) const noexcept {
        if (rate != 0 && rate % 44100 == 0) {
            return family44100;
        }
        if (rate != 0 && rate % 48000 == 0) {
            return family48000;
        }
        return 0;
    }

    bool operator==(const ClockProfile &) const = default;
};

std::optional<ClockProfile> loadClockProfile(const std::filesystem::path &file, const wchar_t *driver);
void saveClockProfile(const std::filesystem::path &file, const wchar_t *driver, ClockProfile profile);

// The v7 setter changes the cable-wide correction. Preserve the previous value while we own it.
class ClockControl {
  public:
    explicit ClockControl(const Line &line);
    ~ClockControl();
    ClockControl(const ClockControl &) = delete;
    ClockControl &operator=(const ClockControl &) = delete;

    HRESULT apply(unsigned factor) noexcept;
    HRESULT restore() noexcept;

  private:
    HRESULT read(unsigned &factor) noexcept;
    HRESULT write(unsigned factor) noexcept;

    std::wstring path_;
    unsigned cable_;
    std::unique_ptr<void, wasapi::EventCloser> handle_;
    unsigned previous_ = 0;
    unsigned applied_ = 0;
};
} // namespace bridge::vac
