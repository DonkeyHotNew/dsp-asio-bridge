#pragma once

#include "cable_audio.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bridge::vac {
struct CableCounterDelta;
struct ClockProfile;
}

namespace bridge::capture {
enum class Backend { HiFiEtw, Vac };

struct Route {
    Backend backend;
    const wchar_t *captureId;
};

enum class State {
    Waiting,
    PlaybackEnded,
    RecordingStopped,
    RecordingReleased,
    RecordingIdle,
    FirstPacket,
    Blocked,
    CurrentMismatch,
    FormatsMatch,
    ClockApplied,
    ClockError,
    PlaybackPaused,
    PlaybackObserved,
    RecordingOpen,
    RecordingCloseBegin,
    UnsupportedInputFormat,
    MultiplePlaybackStreams,
    WaveRtBuffer,
    WaveRtDiscontinuity,
};

struct Notice {
    State state = State::Waiting;
    std::uint64_t segment{};
    std::wstring_view detail{};
    std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now();
    const WAVEFORMATEX *currentFormat = nullptr;
    const WAVEFORMATEX *playbackFormat = nullptr;
};

struct Result {
    unsigned segments{};
    bool transparent = true;
};

struct Format {
    DWORD rate = 0;
    DWORD channels = 0;
    DWORD bits = 0;
    bool operator==(const Format &) const = default;
};

class Sink {
  public:
    virtual ~Sink() = default;
    virtual void begin(const Format &format) = 0;
    virtual void begin(const Route &, std::uint64_t, const WAVEFORMATEXTENSIBLE &format) {
        begin({format.Format.nSamplesPerSec, format.Format.nChannels, format.Format.wBitsPerSample});
    }
    virtual void packet(const BYTE *data, UINT32 frames, DWORD flags, std::optional<UINT64> position) = 0;
    // Optional, borrowed until end(): arm WASAPI only once the sink can accept PCM.
    // The observer keeps servicing stop and format changes while this is unsignalled.
    virtual HANDLE captureReadyEvent() const noexcept { return nullptr; }
    virtual void packetReleased() {}
    virtual void captureReleased(std::chrono::steady_clock::duration) noexcept {}
    virtual void vacCounters(const vac::CableCounterDelta &) noexcept {}
    virtual void end() noexcept = 0;
    virtual std::chrono::milliseconds finalCaptureTime() const noexcept = 0;
    virtual void ready() {}
    virtual void status(const Notice &) {}
};

int observe(const wchar_t *source, unsigned wanted, Sink *sink = nullptr);
void observeContinuous(const wchar_t *source, const wchar_t *captureId, HANDLE stop, Sink &sink);
Result observeContinuous(Route route, const wchar_t *source, HANDLE stop, Sink &sink);
Result observeVac(Route route, HANDLE stop, Sink &sink, const vac::ClockProfile *clock = nullptr);
unsigned etwStarts() noexcept;
} // namespace bridge::capture
