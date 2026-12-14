// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "asio-driver.h"
#include "stereo_fifo.h"

#include <array>
#include <atomic>
#include <span>
#include <vector>

namespace bridge::asio {
using Sample = std::int32_t;

struct PcmPrefix {
    std::uint64_t hash = 14695981039346656037ULL;
    size_t frames{};
    size_t nonzero{};

    size_t remaining() const noexcept { return 8192 - frames; }

    void add(Sample left, Sample right) noexcept {
        constexpr std::uint64_t prime = 1099511628211ULL;
        for (auto sample : {left, right}) {
            const auto word = std::bit_cast<std::uint32_t>(sample);
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((word >> shift) & 0xffU)) * prime;
            }
        }
        ++frames;
        nonzero += left != 0 || right != 0;
    }
};

struct PcmAuditStats {
    std::uint64_t differentBits = 0;
    std::uint64_t mismatches = 0;
    std::uint64_t activeFrames = 0;
    std::uint32_t maxError = 0;
};

class PcmAudit {
  public:
    explicit PcmAudit(bool gain, bool record) : halfGain_(gain), record_(record) {}

    void prepare(size_t frames) {
        for (auto &block : input_) {
            block.assign(frames, {});
        }
        if (record_) {
            recorded_.assign(frames * 320, {});
            final_.assign(frames, {});
        }
        stats_ = {};
        inputBlocks_ = outputBlocks_ = nativeNonzeroBytes_ = nativeCheckedBytes_ = peak_ = 0;
        recordedFrames_ = 0;
        processedBlocks_ = 0;
        bypassedBlocks_ = 0;
        finalBypass_ = false;
        aligned_ = true;
    }

    void input(const Sample *left, const Sample *right, size_t frames) noexcept {
        auto &current = input_[inputBlocks_ % input_.size()];
        if (frames != current.size()) {
            aligned_ = false;
            return;
        }
        for (size_t frame = 0; frame < frames; ++frame) {
            current[frame] = {left[frame], right[frame]};
        }
        ++inputBlocks_;
    }

    void output(const Sample *left, const Sample *right, size_t frames) noexcept {
        const auto count = outputBlocks_++;
        if (count + 1 != inputBlocks_ || frames != input_[0].size()) {
            aligned_ = false;
            return;
        }
        const auto &current = input_[count % input_.size()];
        const auto &previous = input_[(count + 1) % input_.size()];
        for (size_t frame = 0; frame < frames; ++frame) {
            const pcm::StereoFrame actual{left[frame], right[frame]};
            if (recordedFrames_ < recorded_.size()) {
                recorded_[recordedFrames_++] = actual;
            }
            compare(stats_[0], current[frame], actual);
            compare(stats_[1], count != 0 ? previous[frame] : pcm::StereoFrame{}, actual);
            const auto framePeak = (std::max)(magnitude(actual[0]), magnitude(actual[1]));
            peak_ = (std::max)(peak_, framePeak);
        }
    }

    void checkNative(const void *buffer, size_t length) noexcept {
        // Called before notifying the physical driver. These buffers are never shared with XT.
        const auto *bytes = static_cast<const unsigned char *>(buffer);
        for (size_t offset = 0; offset < length; ++offset) {
            nativeNonzeroBytes_ += bytes[offset] != 0;
        }
        nativeCheckedBytes_ += length;
    }

    void finalOutput(const Sample *left, const Sample *right, size_t frames, bool bypass) noexcept {
        (bypass ? bypassedBlocks_ : processedBlocks_).fetch_add(1, std::memory_order_relaxed);
        finalBypass_ = bypass;
        if (record_) {
            for (size_t frame = 0; frame < frames; ++frame) {
                final_[frame] = {left[frame], right[frame]};
            }
        }
    }

    unsigned latencyPeriods() const noexcept {
        if (stats_[0].mismatches != stats_[1].mismatches) {
            return stats_[0].mismatches < stats_[1].mismatches ? 0U : 1U;
        }
        return stats_[0].differentBits <= stats_[1].differentBits ? 0U : 1U;
    }
    const PcmAuditStats &stats() const noexcept { return stats_[latencyPeriods()]; }
    std::uint64_t blocks() const noexcept { return outputBlocks_; }
    std::uint64_t finalBlocks() const noexcept { return processedBlocks() + bypassedBlocks(); }
    std::uint64_t processedBlocks() const noexcept { return processedBlocks_.load(std::memory_order_relaxed); }
    std::uint64_t bypassedBlocks() const noexcept { return bypassedBlocks_.load(std::memory_order_relaxed); }
    bool finalBypass() const noexcept { return finalBypass_; }
    std::span<const pcm::StereoFrame> finalBlock() const noexcept { return final_; }
    std::uint64_t nativeNonzeroBytes() const noexcept { return nativeNonzeroBytes_; }
    std::uint64_t nativeCheckedBytes() const noexcept { return nativeCheckedBytes_; }
    std::uint64_t peak() const noexcept { return peak_; }
    bool aligned() const noexcept { return aligned_ && outputBlocks_ == inputBlocks_; }
    std::span<const pcm::StereoFrame> recording() const noexcept {
        return std::span(recorded_).first(recordedFrames_);
    }

  private:
    static std::uint64_t magnitude(std::int64_t sample) noexcept {
        return static_cast<std::uint64_t>(sample < 0 ? -sample : sample);
    }

    void compare(PcmAuditStats &comparison, const pcm::StereoFrame &expected,
                 const pcm::StereoFrame &actual) const noexcept {
        comparison.activeFrames += expected[0] != 0 || expected[1] != 0;
        for (size_t channel = 0; channel < actual.size(); ++channel) {
            const auto reference = halfGain_ ? expected[channel] / 2 : expected[channel];
            const auto error = magnitude(std::int64_t(reference) - actual[channel]);
            comparison.differentBits += static_cast<unsigned>(std::popcount(
                std::bit_cast<std::uint32_t>(reference) ^ std::bit_cast<std::uint32_t>(actual[channel])));
            comparison.mismatches += error > (halfGain_ ? 1U : 0U);
            comparison.maxError = (std::max)(comparison.maxError, static_cast<std::uint32_t>(error));
        }
    }

    const bool halfGain_;
    const bool record_;
    std::array<std::vector<pcm::StereoFrame>, 2> input_;
    std::vector<pcm::StereoFrame> recorded_;
    std::vector<pcm::StereoFrame> final_;
    std::array<PcmAuditStats, 2> stats_{};
    size_t recordedFrames_ = 0;
    std::uint64_t inputBlocks_ = 0;
    std::uint64_t outputBlocks_ = 0;
    std::atomic<std::uint64_t> processedBlocks_{0};
    std::atomic<std::uint64_t> bypassedBlocks_{0};
    std::uint64_t nativeNonzeroBytes_ = 0;
    std::uint64_t nativeCheckedBytes_ = 0;
    std::uint64_t peak_ = 0;
    bool aligned_ = true;
    bool finalBypass_ = false;
};
} // namespace bridge::asio
