// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "stream-output.h"

namespace bridge::asio {
class VacOutput final : public StreamOutput {
  public:
    using StreamOutput::StreamOutput;

    void status(const capture::Notice &notice) override {
        constexpr const char *states[]{"waiting", "pb_zero", "recording_stop", "recording_release", "rc_zero",
                                       "first_packet", "blocked", "current_mismatch", "formats_match",
                                       "clock_applied", "clock_error", "pb_paused", "pb_observed",
                                       "recording_open", "recording_close_begin", "unsupported_input_format",
                                       "multiple_playback_streams", "wavert_buffer", "wavert_discontinuity"};
        static_assert(std::size(states) == static_cast<size_t>(capture::State::WaveRtDiscontinuity) + 1);
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(notice.time.time_since_epoch()).count();
        std::printf("vac %s capture=%llu ns=%lld %.*ls\n", states[static_cast<size_t>(notice.state)],
                    static_cast<unsigned long long>(notice.segment), static_cast<long long>(ns),
                    static_cast<int>(notice.detail.size()), notice.detail.empty() ? L"" : notice.detail.data());
        if (notice.state == capture::State::CurrentMismatch) {
            const auto *current = notice.currentFormat;
            const auto *playback = notice.playbackFormat;
            const auto validBits = [](const WAVEFORMATEX *format) -> unsigned {
                if (!format) {
                    return 0;
                }
                return format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22
                           ? reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(format)->Samples.wValidBitsPerSample
                           : format->wBitsPerSample;
            };
            const auto currentValid = validBits(current);
            const auto playbackValid = playback ? validBits(playback) : captureBits();
            std::printf("vac format_warning %lu %u %u %lu %u",
                        current ? current->nSamplesPerSec : 0UL,
                        current ? unsigned(current->wBitsPerSample) : 0U,
                        current ? unsigned(current->nChannels) : 0U,
                        playback ? playback->nSamplesPerSec : captureRate(),
                        playback ? unsigned(playback->wBitsPerSample) : captureBits());
            if ((current && currentValid != current->wBitsPerSample) ||
                (playback && playbackValid != playback->wBitsPerSample)) {
                std::printf(" %u %u", currentValid, playbackValid);
            }
            std::putchar('\n');
        }
        std::fflush(stdout);
    }
};
} // namespace bridge::asio
