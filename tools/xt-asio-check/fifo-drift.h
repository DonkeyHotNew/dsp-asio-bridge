// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bridge::asio {
template <std::size_t WindowCount> class FifoDriftMeter {
  public:
    using Clock = std::chrono::steady_clock;

    void reset() noexcept {
        originTime_.reset();
        window_ = {};
        used_ = next_ = 0;
    }

    void sample(Clock::time_point now, std::uint64_t fill, std::uint64_t capturePosition,
                std::uint64_t playbackPosition) noexcept {
        if (originTime_ && (now < lastTime_ || now - lastTime_ >= std::chrono::seconds{1} ||
                            capturePosition <= lastCapture_ || playbackPosition < lastPlayback_)) {
            reset();
        }
        if (!originTime_) {
            originTime_ = now;
            originCapture_ = capturePosition;
            originPlayback_ = playbackPosition;
            second_ = 0;
        }
        lastTime_ = now;
        lastCapture_ = capturePosition;
        lastPlayback_ = playbackPosition;

        const auto elapsed = now - *originTime_;
        const auto second = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
        if (second != second_) {
            if (second_ >= 2 && window_.count != 0) {
                const auto count = static_cast<double>(window_.count);
                means_[next_] = {window_.time / count, window_.fill / count, window_.positionDelta / count};
                next_ = (next_ + 1) % means_.size();
                used_ = (std::min)(used_ + 1, means_.size());
            }
            window_ = {};
            second_ = second;
        }
        ++window_.count;
        window_.time += std::chrono::duration<double>(elapsed).count();
        window_.fill += static_cast<double>(fill);
        window_.positionDelta += static_cast<double>(capturePosition - originCapture_) -
                                 static_cast<double>(playbackPosition - originPlayback_);
    }

    std::optional<double> ppm(unsigned rate, std::size_t minimumWindows = 8) const noexcept {
        if (used_ < minimumWindows || rate == 0) {
            return {};
        }
        double time = 0, fill = 0, delta = 0, timeSquared = 0, timeFill = 0, timeDelta = 0;
        // Subtract a local time origin so long-running sessions retain precision.
        const auto origin = means_[0].time;
        for (std::size_t i = 0; i < used_; ++i) {
            const auto &mean = means_[i];
            const auto t = mean.time - origin;
            time += t;
            fill += mean.fill;
            delta += mean.positionDelta;
            timeSquared += t * t;
            timeFill += t * mean.fill;
            timeDelta += t * mean.positionDelta;
        }
        const auto count = static_cast<double>(used_);
        const auto denominator = count * timeSquared - time * time;
        if (denominator <= 0) {
            return {};
        }
        const auto scale = 1'000'000.0 / (rate * denominator);
        const auto fifoPpm = (count * timeFill - time * fill) * scale;
        const auto clockPpm = (count * timeDelta - time * delta) * scale;
        const auto tolerance = (std::max)(50.0, std::abs(fifoPpm) * 0.25);
        return std::abs(fifoPpm - clockPpm) <= tolerance ? std::optional{fifoPpm} : std::nullopt;
    }

  private:
    struct Mean {
        double time = 0;
        double fill = 0;
        double positionDelta = 0;
    };
    struct Window : Mean {
        unsigned count = 0;
    };

    std::optional<Clock::time_point> originTime_;
    Clock::time_point lastTime_{};
    std::uint64_t originCapture_{}, originPlayback_{}, lastCapture_{}, lastPlayback_{};
    std::int64_t second_ = 0;
    Window window_;
    std::array<Mean, WindowCount> means_{};
    std::size_t used_ = 0;
    std::size_t next_ = 0;
};
using FifoDrift = FifoDriftMeter<30>;
} // namespace bridge::asio
