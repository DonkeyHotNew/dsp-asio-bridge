#pragma once

#include "cable_audio.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace bridge::vac {

struct Line {
    std::wstring renderId;
    std::wstring captureId;
    std::wstring interfacePath;
    unsigned number{};

    std::wstring name() const;
};

std::wstring captureFilterPath(IMMDevice &endpoint);

enum class Role { Playback, Recording };
enum class Status { Active, Idle, AccessDenied, UnsupportedFormat, UnsupportedApi, InvalidResponse, Changing, Unavailable };

struct Stream {
    unsigned id{};
    Role role{};
    unsigned state{};
    WAVEFORMATEXTENSIBLE format{};
};

struct CableCounters {
    unsigned periodMs{};
    unsigned overflows{};
    unsigned underflows{};
};

struct CableCounterDelta {
    unsigned periodMs{};
    std::uint64_t overflows{};
    std::uint64_t underflows{};

    constexpr void add(const CableCounterDelta &delta) noexcept {
        periodMs = delta.periodMs;
        overflows += delta.overflows;
        underflows += delta.underflows;
    }
};

constexpr CableCounterDelta counterDelta(const CableCounters &before, const CableCounters &after) noexcept {
    // VAC can reset its cable counters independently of the capture pin.
    return {after.periodMs, after.overflows >= before.overflows ? after.overflows - before.overflows : 0U,
            after.underflows >= before.underflows ? after.underflows - before.underflows : 0U};
}

struct Snapshot {
    Status status = Status::Unavailable;
    HRESULT error = S_OK;
    unsigned playback{};
    unsigned recording{};
    std::optional<WAVEFORMATEXTENSIBLE> current;
    std::vector<Stream> streams;
    CableCounters counters;
};

std::vector<Line> discover(IMMDeviceEnumerator &enumerator);
bool isVacEndpoint(IPropertyStore &properties);
Snapshot read(const Line &line);
class Reader {
  public:
    explicit Reader(Line line);
    Snapshot read();

  private:
    const Line line_;
    std::unique_ptr<void, wasapi::EventCloser> handle_;
    std::vector<BYTE> records_;
};

bool supportsCapture(const WAVEFORMATEXTENSIBLE &format) noexcept;
bool sameFormat(const WAVEFORMATEXTENSIBLE &left, const WAVEFORMATEXTENSIBLE &right) noexcept;
const wchar_t *statusName(Status status) noexcept;
std::wstring describe(const Snapshot &snapshot);

} // namespace bridge::vac
