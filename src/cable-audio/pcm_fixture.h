#pragma once

#include "stereo_fifo.h"

namespace bridge::pcm::fixture {
struct Format {
    unsigned rate;
    unsigned short bits;

    constexpr std::size_t activeFrames() const { return rate * 3U / 4U; }
    constexpr std::size_t leadingFrames() const { return rate * 2U / 5U; }

    std::int32_t sample(unsigned segment, std::size_t frame, unsigned channel) const {
        auto value =
            static_cast<std::uint32_t>(2 * frame + channel) ^ (std::uint32_t(segment + 1) * 0x9e3779b9U);
        value = (value ^ (value >> 16)) * 0x7feb352dU;
        value = (value ^ (value >> 15)) * 0x846ca68bU;
        value ^= value >> 16;
        const unsigned amplitude = bits == 16 ? 127 : 16383;
        const auto word =
            static_cast<std::int32_t>(value % (2 * amplitude + 1)) - static_cast<std::int32_t>(amplitude);
        return word == 0 ? 1 : word;
    }

    StereoFrame expected(unsigned segment, std::size_t frame) const {
        const auto scale = bits == 16 ? 65536 : 256;
        return {sample(segment, frame, 0) * scale, sample(segment, frame, 1) * scale};
    }

    void pack(std::uint8_t *output, unsigned segment, std::size_t first, std::size_t frames) const noexcept {
        const auto width = bits / 8U;
        for (std::size_t frame = first; frame < first + frames; ++frame) {
            for (unsigned channel = 0; channel < 2; ++channel) {
                const auto word = static_cast<std::uint32_t>(sample(segment, frame, channel));
                for (unsigned byte = 0; byte < width; ++byte) {
                    *output++ = static_cast<std::uint8_t>(word >> (8 * byte));
                }
            }
        }
    }
};

inline constexpr std::array formats{Format{96000, 24}, Format{44100, 16}, Format{96000, 24}};
} // namespace bridge::pcm::fixture
