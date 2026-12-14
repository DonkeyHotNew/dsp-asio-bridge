#pragma once

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <memory>
#include <string>

namespace bridge::wasapi {
using Microsoft::WRL::ComPtr;

struct Apartment {
    explicit Apartment(COINIT threading = COINIT_MULTITHREADED)
        : result(CoInitializeEx(nullptr, threading)) {}
    ~Apartment() {
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }

    const HRESULT result;
};

struct EventCloser {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};

struct Failure {
    const char *operation = nullptr;
    HRESULT result = E_FAIL;
};

inline void check(HRESULT result, const char *operation) {
    if (FAILED(result)) {
        throw Failure{operation, result};
    }
}

ComPtr<IMMDeviceEnumerator> enumerateDevices();
ComPtr<IMMDevice> findCable(EDataFlow flow = eRender);
ComPtr<IAudioClient> activate(IMMDevice *endpoint);
std::wstring endpointId(IMMDevice *device);
std::wstring endpointName(IPropertyStore &properties);
WAVEFORMATEXTENSIBLE pcm(DWORD rate, WORD container, WORD valid, bool extended = true,
                         bool floatingPoint = false);

class ExclusiveStream {
    std::unique_ptr<void, EventCloser> event_;

  public:
    ComPtr<IAudioClient> client;
    UINT32 frames = 0;

    ExclusiveStream(IMMDevice *device, WAVEFORMATEX *format, HRESULT &formatSupport);
    HANDLE eventHandle() const noexcept { return event_.get(); }
};

void checkWait(DWORD wait);
void writeSilence(IAudioRenderClient *render, UINT32 frames);
} // namespace bridge::wasapi
