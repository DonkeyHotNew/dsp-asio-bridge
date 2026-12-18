#pragma once

#include "format_capture.h"

#include <utility>

namespace bridge::capture {
class ExclusiveCapture {
  public:
    ExclusiveCapture(IMMDevice *device, WAVEFORMATEXTENSIBLE format)
        : format_(format), stream_(device, &format_.Format, support_) {
        wasapi::check(stream_.client->GetService(IID_PPV_ARGS(&reader_)), "Get capture service");
    }
    ~ExclusiveCapture() { stop(); }

    void start() {
        wasapi::check(stream_.client->Start(), "Start capture");
        started_ = true;
    }
    HRESULT stop() noexcept {
        return std::exchange(started_, false) ? stream_.client->Stop() : S_OK;
    }
    HANDLE event() const noexcept { return stream_.eventHandle(); }

    bool read(Sink *sink, UINT32 &frames, DWORD &flags) {
        BYTE *data = nullptr;
        UINT64 position{};
        const auto result = reader_->GetBuffer(&data, &frames, &flags, &position, nullptr);
        const auto acquired = std::chrono::steady_clock::now();
        wasapi::check(result, "Capture GetBuffer");
        if (result == AUDCLNT_S_BUFFER_EMPTY) {
            return false;
        }
        const auto release = [&] {
            const auto status = reader_->ReleaseBuffer(frames);
            if (sink) {
                sink->captureReleased(std::chrono::steady_clock::now() - acquired);
            }
            return status;
        };
        if (sink) {
            try {
                sink->packet((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : data, frames, flags,
                             (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) ? std::nullopt : std::optional{position});
            } catch (...) {
                release();
                throw;
            }
        }
        wasapi::check(release(), "Capture ReleaseBuffer");
        if (sink) {
            sink->packetReleased();
        }
        return true;
    }

  private:
    WAVEFORMATEXTENSIBLE format_;
    HRESULT support_ = E_PENDING;
    wasapi::ExclusiveStream stream_;
    wasapi::ComPtr<IAudioCaptureClient> reader_;
    bool started_{};
};
} // namespace bridge::capture
