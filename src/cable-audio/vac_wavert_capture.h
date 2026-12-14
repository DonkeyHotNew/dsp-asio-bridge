#pragma once

#include "vac_audio.h"

#include <chrono>

namespace bridge::capture {
class Sink;

using KsHandle = std::unique_ptr<void, wasapi::EventCloser>;

KsHandle openVacWaveRtFilter(IMMDevice &endpoint);

struct WaveRtBuffer {
    UINT32 requestedBytes;
    UINT32 actualBytes;
    UINT32 frames;
    bool notified;
};

enum class WaveRtGap { None, CursorReset, AgedOut, DeltaOverflow, VacOverflow };

struct WaveRtPosition {
    UINT64 deltaBytes;
    bool absolute;
    WaveRtGap gap;
};

constexpr WaveRtPosition classifyWaveRtPosition(UINT64 previous, UINT64 offset, UINT64 capacity,
                                                bool absolute, bool aged, bool vacOverflow) noexcept {
    if (absolute && offset < previous) {
        return {0, true, WaveRtGap::CursorReset};
    }
    absolute |= offset >= capacity;
    const auto delta = absolute ? offset - previous : (offset + capacity - previous) % capacity;
    if (!absolute && aged) {
        return {delta, false, WaveRtGap::AgedOut};
    }
    if (delta >= capacity) {
        return {delta, absolute, WaveRtGap::DeltaOverflow};
    }
    return {delta, absolute, vacOverflow ? WaveRtGap::VacOverflow : WaveRtGap::None};
}

struct WaveRtDiscontinuity {
    WaveRtGap reason;
    UINT64 deltaFrames;
    UINT32 capacityFrames;
    std::chrono::milliseconds elapsed;
    vac::CableCounterDelta counters;
};

struct WaveRtRead {
    bool packet{};
    std::optional<WaveRtDiscontinuity> discontinuity;
};

class WaveRtCapture {
  public:
    WaveRtCapture(HANDLE filter, const WAVEFORMATEXTENSIBLE &format, vac::CableCounters counters,
                  unsigned bufferMs = 128);
    ~WaveRtCapture();
    WaveRtCapture(const WaveRtCapture &) = delete;
    WaveRtCapture &operator=(const WaveRtCapture &) = delete;

    void start();
    WaveRtBuffer bufferInfo() const noexcept {
        return {requestedBytes_, bufferBytes_, bufferBytes_ / blockAlign_, notified_};
    }
    HANDLE event() const noexcept { return notified_ ? notifyEvent_.get() : nullptr; }
    bool readDue(std::chrono::steady_clock::time_point now) const noexcept {
        // VAC notifies at half a ring, independently of its packet interval.
        return now - lastRead_ >= std::chrono::milliseconds(8);
    }
    vac::CableCounterDelta observeCounters(const vac::CableCounters &counters) noexcept;
    WaveRtRead read(Sink *sink);

  private:
    UINT64 writeOffset();

    KsHandle ioEvent_, notifyEvent_, pin_;
    std::vector<BYTE> scratch_;
    const BYTE *buffer_{};
    UINT32 bufferBytes_{};
    const UINT32 bytesPerSecond_, blockAlign_, requestedBytes_;
    vac::CableCounters counters_;
    vac::CableCounterDelta pendingCounters_;
    std::chrono::steady_clock::time_point lastRead_{};
    UINT64 previousOffset_{}, position_{};
    bool notified_{}, barrier_{}, absolute_{}, discontinuity_{};
};
} // namespace bridge::capture
