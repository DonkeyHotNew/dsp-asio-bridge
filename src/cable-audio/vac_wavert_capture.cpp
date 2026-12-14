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

WaveRtCapture::WaveRtCapture(HANDLE filter, const WAVEFORMATEXTENSIBLE &format, unsigned overflows)
    : ioEvent_(makeEvent(true)), notifyEvent_(makeEvent(false)), pin_(openPin(filter, format)),
      bytesPerSecond_(format.Format.nSamplesPerSec * format.Format.nBlockAlign),
      blockAlign_(format.Format.nBlockAlign), overflows_(overflows) {
    const ULONG requested = (format.Format.nSamplesPerSec / 50) * blockAlign_;
    KSRTAUDIO_BUFFER_PROPERTY_WITH_NOTIFICATION notify{};
    notify.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION, KSPROPERTY_TYPE_GET};
    notify.RequestedBufferSize = requested;
    notify.NotificationCount = 2;
    KSRTAUDIO_BUFFER ring{};
    DWORD bytes{};
    const bool supportsNotify = SUCCEEDED(property(pin_.get(), ioEvent_.get(), &notify, sizeof(notify),
                                                   &ring, sizeof(ring), bytes));
    if (!supportsNotify) {
        KSRTAUDIO_BUFFER_PROPERTY plain{};
        plain.Property = {KSPROPSETID_RtAudio, KSPROPERTY_RTAUDIO_BUFFER, KSPROPERTY_TYPE_GET};
        plain.RequestedBufferSize = requested;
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

void WaveRtCapture::observeOverflows(unsigned count) noexcept {
    discontinuity_ |= count > overflows_;
    overflows_ = count;
}

bool WaveRtCapture::read(Sink *sink) {
    const auto offset = writeOffset();
    const auto now = std::chrono::steady_clock::now();
    const auto capacity = UINT64{bufferBytes_};
    const auto old = previousOffset_;
    const bool cursorReset = absolute_ && offset < old;
    absolute_ |= offset >= capacity;
    const auto delta = absolute_ ? (cursorReset ? 0 : offset - old) : (offset + capacity - old) % capacity;
    const auto agedOut = !absolute_ &&
        std::chrono::duration<double>(now - lastRead_).count() >= double(bufferBytes_) / bytesPerSecond_;
    previousOffset_ = offset;
    lastRead_ = now;
    if (cursorReset || agedOut || delta >= capacity) {
        position_ += (delta + (agedOut ? capacity : 0)) / blockAlign_;
        discontinuity_ = true;
        return false;
    }
    const auto pendingBytes = static_cast<UINT32>(delta);
    if (!pendingBytes) {
        return false;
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
    return true;
}
} // namespace bridge::capture
