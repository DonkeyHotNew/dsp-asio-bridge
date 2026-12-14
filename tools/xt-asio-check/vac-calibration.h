// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "fifo-drift.h"
#include "vac_clock.h"

#include <atomic>
#include <functional>

namespace bridge::asio {
struct ClockReading {
    double median{};
    double p95{};
    unsigned rejected{};
};

class ClockTrial {
  public:
    ClockTrial(unsigned rate, HANDLE completed) noexcept : rate_(rate), completed_(completed) {}

    void sample(FifoDrift::Clock::time_point now, std::uint64_t fill, std::optional<std::uint64_t> position,
                std::uint64_t playback, DWORD flags, std::uint64_t underruns, std::uint64_t overruns) noexcept;
    bool started() const noexcept { return started_.load(std::memory_order_relaxed); }
    std::optional<ClockReading> reading() const noexcept;

  private:
    const unsigned rate_;
    const HANDLE completed_;
    std::atomic<bool> started_{};
    FifoDriftMeter<60> meter_;
    std::optional<FifoDrift::Clock::time_point> nextWindow_;
    std::array<double, 3> windows_{};
    unsigned used_{};
    unsigned rejected_{};
    std::uint64_t underruns_{}, overruns_{};
};

unsigned correctedClock(double drift);
bool agreesWithCalibration(const ClockReading &baseline, const ClockReading &corrected) noexcept;

// Output owns the normal VAC capture and muted ASIO output for a single measurement.
using ClockTrialOutput = std::function<bool(HANDLE, ClockTrial &)>;
bool calibrateVac(const vac::Line &line, const std::filesystem::path &file, const wchar_t *driver,
                  HANDLE stop, const ClockTrialOutput &output);
void verifyClockCalibration();
} // namespace bridge::asio
