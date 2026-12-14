#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace bridge::pcm {
using StereoFrame = std::array<std::int32_t, 2>;

enum class SampleBytes : unsigned { UInt8 = 1, Int16 = 2, PackedInt24 = 3, Int32 = 4, Int24In32 = 5 };

inline constexpr unsigned sampleWidth(SampleBytes layout) noexcept {
    return layout == SampleBytes::Int24In32 ? 4 : static_cast<unsigned>(layout);
}

inline std::optional<SampleBytes> sampleBytesFor(unsigned containerBits, unsigned validBits) noexcept {
    if (containerBits == 32 && validBits == 24) {
        return SampleBytes::Int24In32;
    }
    if (containerBits != validBits) {
        return std::nullopt;
    }
    switch (containerBits) {
    case 8:
        return SampleBytes::UInt8;
    case 16:
        return SampleBytes::Int16;
    case 24:
        return SampleBytes::PackedInt24;
    case 32:
        return SampleBytes::Int32;
    default:
        return std::nullopt;
    }
}

inline std::int32_t expand(const std::uint8_t *data, SampleBytes layout) noexcept {
    if (layout == SampleBytes::UInt8) {
        return (static_cast<std::int32_t>(data[0]) - 128) * (1 << 24);
    }
    if (sampleWidth(layout) == 4) {
        // WAVEFORMATEXTENSIBLE left-aligns valid bits within the PCM container.
        const auto lowByte = layout == SampleBytes::Int32 ? std::uint32_t(data[0]) : 0U;
        const auto word = lowByte | (std::uint32_t(data[1]) << 8) | (std::uint32_t(data[2]) << 16) |
                          (std::uint32_t(data[3]) << 24);
        return std::bit_cast<std::int32_t>(word);
    }
    std::uint32_t word = std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8);
    if (layout == SampleBytes::PackedInt24) {
        word |= std::uint32_t(data[2]) << 16;
    }
    return std::bit_cast<std::int32_t>(word << (layout == SampleBytes::Int16 ? 16 : 8));
}

struct FifoStats {
    std::uint64_t written = 0;
    std::uint64_t read = 0;
    std::uint64_t minFill = 0;
    std::uint64_t maxFill = 0;
    std::uint64_t underruns = 0;
    std::uint64_t overruns = 0;
};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // Keep producer and consumer indices on separate cache lines.
#endif
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
class StereoFifo {
  public:
    explicit StereoFifo(std::size_t capacity) : ring_(capacity), minFill_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("FIFO capacity must be positive");
        }
    }

    // The producer accepts a complete WASAPI packet or reports one overrun.
    void write(const std::uint8_t *pcm, std::size_t frames, SampleBytes layout) noexcept {
        const auto produced = writeIndex_.load(std::memory_order_relaxed);
        const auto consumed = readIndex_.load(std::memory_order_acquire);
        const auto used = static_cast<std::size_t>(produced - consumed);
        if (frames > ring_.size() - used) {
            ++overruns_;
            return;
        }
        copy(pcm, frames, layout, produced);
        maxFill_ = (std::max)(maxFill_, std::uint64_t(used + frames));
        writeIndex_.store(produced + frames, std::memory_order_release);
    }

    // Before publication only the producer touches the ring. Preserve the first frame.
    bool warmup(const std::uint8_t *pcm, std::size_t frames, SampleBytes layout) noexcept {
        if (frames > ring_.size() - warmupFill_) {
            return false;
        }
        copy(pcm, frames, layout, warmupFill_);
        warmupFill_ += frames;
        return true;
    }

    void discardWarmup() noexcept { warmupFill_ = 0; }

    std::size_t warmupFill() const noexcept { return warmupFill_; }

    bool publishWarmup(std::size_t reserve) noexcept {
        if (reserve > ring_.size() - warmupFill_) {
            return false;
        }
        maxFill_ = warmupFill_;
        writeIndex_.store(warmupFill_, std::memory_order_release);
        return true;
    }

    void writeSilence(std::size_t frames) noexcept { write(nullptr, frames, SampleBytes::Int16); }

  private:
    void copy(const std::uint8_t *pcm, std::size_t frames, SampleBytes layout, std::uint64_t start) noexcept {
        auto index = static_cast<std::size_t>(start % ring_.size());
        const auto sampleBytes = sampleWidth(layout);
        for (std::size_t frame = 0; frame < frames; ++frame) {
            ring_[index] = pcm ? StereoFrame{expand(pcm, layout), expand(pcm + sampleBytes, layout)}
                               : StereoFrame{};
            if (pcm) {
                pcm += 2 * sampleBytes;
            }
            if (++index == ring_.size()) {
                index = 0;
            }
        }
    }

  public:
    // A single ASIO consumer copies PCM straight into the planar output buffers.
    void read(std::int32_t *left, std::int32_t *right, std::size_t frames) noexcept {
        const auto consumed = readIndex_.load(std::memory_order_relaxed);
        const auto produced = writeIndex_.load(std::memory_order_acquire);
        const auto used = static_cast<std::size_t>(produced - consumed);
        const auto copied = (std::min)(used, frames);
        auto index = static_cast<std::size_t>(consumed % ring_.size());
        for (std::size_t frame = 0; frame < copied; ++frame) {
            const auto &pair = ring_[index];
            left[frame] = pair[0];
            right[frame] = pair[1];
            if (++index == ring_.size()) {
                index = 0;
            }
        }
        if (copied < frames) {
            underruns_.fetch_add(1, std::memory_order_relaxed);
            std::fill(left + copied, left + frames, 0);
            std::fill(right + copied, right + frames, 0);
        }
        const auto remaining = std::uint64_t(used - copied);
        if (remaining < minFill_.load(std::memory_order_relaxed)) {
            minFill_.store(remaining, std::memory_order_relaxed);
        }
        readIndex_.store(consumed + copied, std::memory_order_release);
    }

    // Called only by the producer.
    std::uint64_t fill() const noexcept {
        return writeIndex_.load(std::memory_order_relaxed) - readIndex_.load(std::memory_order_acquire);
    }

    // Called by the producer, or after both endpoints have stopped.
    FifoStats stats() const noexcept {
        const auto consumed = readIndex_.load(std::memory_order_acquire);
        return {writeIndex_.load(std::memory_order_relaxed),
                consumed,
                consumed ? minFill_.load(std::memory_order_relaxed) : 0,
                maxFill_,
                underruns_.load(std::memory_order_relaxed),
                overruns_};
    }

  private:
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    alignas(64) std::atomic<std::uint64_t> writeIndex_{0};
    std::vector<StereoFrame> ring_;
    std::size_t warmupFill_{};
    std::uint64_t maxFill_ = 0;
    std::uint64_t overruns_ = 0;
    alignas(64) std::atomic<std::uint64_t> readIndex_{0};
    std::atomic<std::uint64_t> minFill_{0};
    std::atomic<std::uint64_t> underruns_{0};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif
} // namespace bridge::pcm
