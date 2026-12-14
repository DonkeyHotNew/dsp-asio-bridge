// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>
#include <audioclient.h>
#include <algorithm>
#include <cstdio>
#include <span>

namespace bridge::asio {
struct SilenceMeasurement {
    unsigned long long frames{}, nonzeroPackets{};
    unsigned timestampErrors{};

    void packet(const BYTE *data, UINT32 count, DWORD flags, size_t bytesPerFrame) {
        frames += count;
        timestampErrors += (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0;
        if (data && std::ranges::any_of(std::span(data, count * bytesPerFrame), [](BYTE byte) { return byte != 0; })) {
            ++nonzeroPackets;
        }
    }

    void report() const {
        std::printf("silence_measurement frames=%llu nonzero_packets=%llu timestamp_errors=%u\n",
                    frames, nonzeroPackets, timestampErrors);
    }
};
} // namespace bridge::asio
