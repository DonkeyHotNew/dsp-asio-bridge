#include "vac_wavert_capture.h"

#include "format_capture.h"

#include <initguid.h>
#include <winioctl.h>
#include <ks.h>
#include <ksmedia.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace bridge::capture {
namespace {
using wasapi::check;
using wasapi::Failure;

HRESULT property(HANDLE pin, HANDLE event, void *request, DWORD requestBytes,
                 void *data, DWORD dataBytes, DWORD &returned) noexcept {
    OVERLAPPED operation{};
    operation.hEvent = event;
    ResetEvent(event);
    returned = 0;
    if (DeviceIoControl(pin, IOCTL_KS_PROPERTY, request, requestBytes, data, dataBytes, &returned, &operation)) {
        return S_OK;
    }
    const auto error = GetLastError();
    if (error != ERROR_IO_PENDING) {
        return HRESULT_FROM_WIN32(error);
    }
    return GetOverlappedResult(pin, &operation, &returned, TRUE) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

KsHandle makeEvent(bool manual) {
    KsHandle event(CreateEventW(nullptr, manual, FALSE, nullptr));
    if (!event) {
        throw Failure{"Create WaveRT event", HRESULT_FROM_WIN32(GetLastError())};
    }
    return event;
}

KsHandle openPin(HANDLE filter, const WAVEFORMATEXTENSIBLE &format) {
    auto get = [filter](auto &request, auto &result) {
        DWORD bytes{};
        return DeviceIoControl(filter, IOCTL_KS_PROPERTY, &request, sizeof(request), &result, sizeof(result),
                               &bytes, nullptr) && bytes == sizeof(result);
    };
    KSPROPERTY countRequest{KSPROPSETID_Pin, KSPROPERTY_PIN_CTYPES, KSPROPERTY_TYPE_GET};
    ULONG count{};
    if (!get(countRequest, count)) {
        throw Failure{"Query VAC WaveRT pin count", E_FAIL};
    }
    HRESULT failure = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    for (ULONG id = 0; id < count; ++id) {
        KSP_PIN request{{KSPROPSETID_Pin, KSPROPERTY_PIN_DATAFLOW, KSPROPERTY_TYPE_GET}, id, 0};
        KSPIN_DATAFLOW flow{};
        if (!get(request, flow) || flow != KSPIN_DATAFLOW_OUT) {
            continue;
        }
        struct PinRequest {
            KSPIN_CONNECT connect{};
            KSDATAFORMAT_WAVEFORMATEXTENSIBLE data{};
        } pin;
        static_assert(offsetof(PinRequest, data) == sizeof(KSPIN_CONNECT));
        pin.connect.Interface = {KSINTERFACESETID_Standard, KSINTERFACE_STANDARD_LOOPED_STREAMING, 0};
        pin.connect.Medium = {KSMEDIUMSETID_Standard, KSMEDIUM_TYPE_ANYINSTANCE, 0};
        pin.connect.PinId = id;
        pin.connect.Priority = {KSPRIORITY_NORMAL, 1};
        pin.data.DataFormat = {sizeof(pin.data), 0, format.Format.nBlockAlign, 0, KSDATAFORMAT_TYPE_AUDIO,
                               KSDATAFORMAT_SUBTYPE_PCM, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX};
        const auto bits = format.Format.wBitsPerSample;
        const auto validBits = format.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE
                                   ? format.Samples.wValidBitsPerSample
                                   : bits;
        pin.data.WaveFormatExt = wasapi::pcm(format.Format.nSamplesPerSec, bits, validBits);
        if (format.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            pin.data.WaveFormatExt.dwChannelMask = format.dwChannelMask;
        }
        HANDLE raw{};
        const auto error = KsCreatePin(filter, &pin.connect, GENERIC_READ, &raw);
        if (error == ERROR_SUCCESS && raw && raw != INVALID_HANDLE_VALUE) {
            return KsHandle(raw);
        }
        failure = error == ERROR_SUCCESS ? E_HANDLE : HRESULT_FROM_WIN32(error);
    }
    throw Failure{"Create VAC WaveRT capture pin", failure};
}
} // namespace

KsHandle openVacWaveRtFilter(IMMDevice &endpoint) {
    const auto path = vac::captureFilterPath(endpoint);
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw Failure{"Open VAC WaveRT filter", HRESULT_FROM_WIN32(GetLastError())};
    }
    return KsHandle(handle);
}

WaveRtCapture::WaveRtCapture(HANDLE filter, const WAVEFORMATEXTENSIBLE &format, vac::CableCounters counters,
                             unsigned bufferMs)
    : ioEvent_(makeEvent(true)), notifyEvent_(makeEvent(false)), pin_(openPin(filter, format)),
      bytesPerSecond_(format.Format.nSamplesPerSec * format.Format.nBlockAlign),
      blockAlign_(format.Format.nBlockAlign),
      requestedBytes_(static_cast<UINT32>(UINT64{format.Format.nSamplesPerSec} * bufferMs / 1000) * blockAlign_),
      counters_(counters), pendingCounters_{counters.periodMs} {
    KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION notify{};
    notify.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION, KSPROPERTY_TYPE_GET};
    notify.RequestedBufferSize = requestedBytes_;
    notify.NotificationCount = 2;
    KSRTAUDIO_BUFFER ring{};
    DWORD bytes{};
    const bool supportsNotify = SUCCEEDED(property(pin_.get(), ioEvent_.get(), &notify, sizeof(notify),
                                                   &ring, sizeof(ring), bytes));
    if (!supportsNotify) {
        KSRTAUDIO_BUFFER_PROPERTY plain{};
        plain.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER, KSPROPERTY_TYPE_GET};
        plain.RequestedBufferSize = requestedBytes_;
        check(property(pin_.get(), ioEvent_.get(), &plain, sizeof(plain), &ring, sizeof(ring), bytes),
              "Map VAC WaveRT buffer");
    }
    if (bytes != sizeof(ring) || !ring.BufferAddress || ring.ActualBufferSize < 2 * blockAlign_ ||
        ring.ActualBufferSize % blockAlign_) {
        throw Failure{"Validate VAC WaveRT buffer", E_UNEXPECTED};
    }
    buffer_ = static_cast<const BYTE *>(ring.BufferAddress);
    bufferBytes_ = ring.ActualBufferSize;
    barrier_ = ring.CallMemoryBarrier != FALSE;
    scratch_.resize(bufferBytes_);
    if (supportsNotify) {
        KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY request{};
        request.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT, KSPROPERTY_TYPE_SET};
        request.NotificationEvent = notifyEvent_.get();
        notified_ = SUCCEEDED(property(pin_.get(), ioEvent_.get(), &request, sizeof(request), nullptr, 0, bytes));
    }
}

WaveRtCapture::~WaveRtCapture() {
    if (notified_) {
        KSRTAUDIO_NOTIFICATION_EVENT_PROPERTY request{};
        request.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT, KSPROPERTY_TYPE_SET};
        request.NotificationEvent = notifyEvent_.get();
        DWORD bytes{};
        property(pin_.get(), ioEvent_.get(), &request, sizeof(request), nullptr, 0, bytes);
    }
    pin_.reset();
}

void WaveRtCapture::start() {
    KSPROPERTY request{KSPROPSETID_Connection, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET};
    for (auto state : {KSSTATE_ACQUIRE, KSSTATE_PAUSE, KSSTATE_RUN}) {
        DWORD bytes{};
        check(property(pin_.get(), ioEvent_.get(), &request, sizeof(request), &state, sizeof(state), bytes),
              "Set VAC WaveRT capture state");
    }
    previousOffset_ = writeOffset();
    absolute_ = previousOffset_ >= bufferBytes_;
    lastRead_ = std::chrono::steady_clock::now();
}

UINT64 WaveRtCapture::writeOffset() {
    KSPROPERTY request{KSPROPSETID_Audio, KSPROPERTY_AUDIO_POSITION, KSPROPERTY_TYPE_GET};
    KSAUDIO_POSITION offset{};
    DWORD bytes{};
    check(property(pin_.get(), ioEvent_.get(), &request, sizeof(request), &offset, sizeof(offset), bytes),
          "Read VAC WaveRT position");
    if (bytes != sizeof(offset)) {
        throw Failure{"Validate VAC WaveRT position", E_UNEXPECTED};
    }
    return offset.WriteOffset - offset.WriteOffset % blockAlign_;
}

vac::CableCounterDelta WaveRtCapture::observeCounters(const vac::CableCounters &counters) noexcept {
    const auto delta = vac::counterDelta(counters_, counters);
    counters_ = counters;
    pendingCounters_.add(delta);
    return delta;
}

WaveRtRead WaveRtCapture::read(Sink *sink) {
    const auto offset = writeOffset();
    const auto now = std::chrono::steady_clock::now();
    const auto capacity = UINT64{bufferBytes_};
    const auto old = previousOffset_;
    const auto elapsed = now - lastRead_;
    const auto aged = std::chrono::duration<double>(elapsed).count() >= double(bufferBytes_) / bytesPerSecond_;
    const auto counters = std::exchange(pendingCounters_, vac::CableCounterDelta{counters_.periodMs});
    const auto position = classifyWaveRtPosition(old, offset, capacity, absolute_, aged, counters.overflows != 0);
    absolute_ = position.absolute;
    previousOffset_ = offset;
    lastRead_ = now;
    WaveRtRead result;
    if (position.gap != WaveRtGap::None) {
        discontinuity_ = true;
        result.discontinuity.emplace(WaveRtDiscontinuity{
            position.gap, position.deltaBytes / blockAlign_, bufferBytes_ / blockAlign_,
            std::chrono::duration_cast<std::chrono::milliseconds>(elapsed), counters});
        if (position.gap != WaveRtGap::VacOverflow) {
            position_ += (position.deltaBytes + (position.gap == WaveRtGap::AgedOut ? capacity : 0)) / blockAlign_;
            return result;
        }
    }
    const auto pendingBytes = static_cast<UINT32>(position.deltaBytes);
    if (!pendingBytes) {
        return result;
    }
    const auto frames = pendingBytes / blockAlign_;
    const auto start = static_cast<UINT32>(old % capacity);
    if (barrier_) {
        std::atomic_thread_fence(std::memory_order_acquire);
    }
    if (sink) {
        const auto first = (std::min)(pendingBytes, bufferBytes_ - start);
        const BYTE *data = buffer_ + start;
        if (first < pendingBytes) {
            std::memcpy(scratch_.data(), data, first);
            std::memcpy(scratch_.data() + first, buffer_, pendingBytes - first);
            data = scratch_.data();
        }
        const DWORD flags = std::exchange(discontinuity_, false) ? AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY : 0;
        sink->packet(data, frames, flags, position_);
        sink->packetReleased();
    }
    position_ += frames;
    result.packet = true;
    return result;
}
} // namespace bridge::capture
