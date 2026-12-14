// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "pcm-audit.h"

namespace bridge::asio {
class BypassOutput {
  public:
    BypassOutput(volatile LONG &bypass, unsigned latencyFrames) noexcept : bypass_(bypass), latency_(latencyFrames) {}

    void prepare(size_t frames) {
        dry_.assign(frames + latency_, {});
        left_.resize(frames);
        right_.resize(frames);
        write_ = 0;
        captured_ = false;
    }

    void pushDry(const Sample *left, const Sample *right, size_t frames) noexcept {
        for (size_t index = 0; index < frames; ++index) {
            dry_[write_] = left ? pcm::StereoFrame{left[index], right[index]} : pcm::StereoFrame{};
            if (++write_ == dry_.size()) {
                write_ = 0;
            }
        }
        captured_ = true;
    }

    std::array<const Sample *, 2> select(PcmAudit &audit, const Sample *wetLeft, const Sample *wetRight,
                                        size_t frames) noexcept {
        if (!captured_) {
            pushDry(nullptr, nullptr, frames);
        }
        captured_ = false;
        if (InterlockedCompareExchange(&bypass_, 0, 0) == 0) {
            audit.finalOutput(wetLeft, wetRight, frames, false);
            return {wetLeft, wetRight};
        }

        // The next write position is the oldest frame, one block plus the configured delay back.
        auto read = write_;
        for (size_t index = 0; index < frames; ++index) {
            left_[index] = dry_[read][0];
            right_[index] = dry_[read][1];
            if (++read == dry_.size()) {
                read = 0;
            }
        }
        audit.finalOutput(left_.data(), right_.data(), frames, true);
        return {left_.data(), right_.data()};
    }

  private:
    volatile LONG &bypass_;
    const unsigned latency_;
    std::vector<pcm::StereoFrame> dry_;
    std::vector<Sample> left_, right_;
    size_t write_ = 0;
    bool captured_ = false;
};
} // namespace bridge::asio
