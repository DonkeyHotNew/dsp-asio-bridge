#pragma once

#include "vac_audio.h"

#include <chrono>

namespace bridge::capture {
class Sink;

using KsHandle = std::unique_ptr<void, wasapi::EventCloser>;

KsHandle openVacWaveRtFilter(IMMDevice &endpoint);

class WaveRtCapture {
  public:
    WaveRtCapture(HANDLE filter, const WAVEFORMATEXTENSIBLE &format, unsigned overflows);
    ~WaveRtCapture();
    WaveRtCapture(const WaveRtCapture &) = delete;
    WaveRtCapture &operator=(const WaveRtCapture &) = delete;

    void start();
    HANDLE event() const noexcept { return notified_ ? notifyEvent_.get() : nullptr; }
    void observeOverflows(unsigned count) noexcept;
    bool read(Sink *sink);

  private:
    UINT64 writeOffset();

    KsHandle ioEvent_, notifyEvent_, pin_;
    std::vector<BYTE> scratch_;
    const BYTE *buffer_{};
    UINT32 bufferBytes_{};
    const UINT32 bytesPerSecond_, blockAlign_;
    unsigned overflows_;
    std::chrono::steady_clock::time_point lastRead_{};
    UINT64 previousOffset_{}, position_{};
    bool notified_{}, barrier_{}, absolute_{}, discontinuity_{};
};
} // namespace bridge::capture
