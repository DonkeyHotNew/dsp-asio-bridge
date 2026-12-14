#include <windows.h>
#include <initguid.h>
#include "cable_audio.h"
#include "vac_audio.h"
#include <functiondiscoverykeys_devpkey.h>

namespace bridge::wasapi {
namespace {
std::wstring readTextProperty(IPropertyStore &properties, const PROPERTYKEY &key) {
    struct PropertyValue {
        PROPVARIANT value{};
        ~PropertyValue() { PropVariantClear(&value); }
    } property;
    const auto result = properties.GetValue(key, &property.value);
    return SUCCEEDED(result) && property.value.vt == VT_LPWSTR && property.value.pwszVal
               ? std::wstring{property.value.pwszVal} : std::wstring{};
}
} // namespace

ComPtr<IMMDeviceEnumerator> enumerateDevices() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&enumerator)),
          "CoCreateInstance");
    return enumerator;
}

ComPtr<IMMDevice> findCable(EDataFlow flow) {
    const auto enumerator = enumerateDevices();
    ComPtr<IMMDeviceCollection> devices;
    check(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices), "EnumAudioEndpoints");
    UINT count = 0;
    check(devices->GetCount(&count), "GetCount");
    ComPtr<IMMDevice> cable;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        check(devices->Item(index, &device), "Item");
        ComPtr<IPropertyStore> properties;
        check(device->OpenPropertyStore(STGM_READ, &properties), "OpenPropertyStore");
        const auto adapter = readTextProperty(*properties.Get(), PKEY_DeviceInterface_FriendlyName);
        if (_wcsicmp(adapter.c_str(), L"VB-Audio Hi-Fi Cable") != 0 || vac::isVacEndpoint(*properties.Get())) {
            continue;
        }
        if (cable) {
            throw Failure{"Multiple Hi-Fi Cable endpoints for the same direction", E_FAIL};
        }
        cable = device;
    }
    if (!cable) {
        throw Failure{"Hi-Fi Cable endpoint was not found", HRESULT_FROM_WIN32(ERROR_NOT_FOUND)};
    }
    return cable;
}

std::wstring endpointName(IPropertyStore &properties) {
    auto name = readTextProperty(properties, PKEY_Device_DeviceDesc);
    if (name.empty()) {
        name = readTextProperty(properties, PKEY_Device_FriendlyName);
    }
    return name;
}

ComPtr<IAudioClient> activate(IMMDevice *endpoint) {
    ComPtr<IAudioClient> client;
    check(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                             reinterpret_cast<void **>(client.GetAddressOf())),
          "Activate");
    return client;
}

WAVEFORMATEXTENSIBLE pcm(DWORD rate, WORD container, WORD valid, bool extended, bool floatingPoint) {
    const WORD tag = floatingPoint ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    const GUID subtype{tag, 0, 0x0010, {0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71}};
    WAVEFORMATEXTENSIBLE format{};
    format.Format.wFormatTag = extended ? WAVE_FORMAT_EXTENSIBLE : tag;
    format.Format.nChannels = 2;
    format.Format.nSamplesPerSec = rate;
    format.Format.wBitsPerSample = container;
    format.Format.nBlockAlign = static_cast<WORD>(2 * container / 8);
    format.Format.nAvgBytesPerSec = rate * format.Format.nBlockAlign;
    format.Format.cbSize = extended ? sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) : 0;
    format.Samples.wValidBitsPerSample = valid;
    format.dwChannelMask = 3; // Front left and front right.
    format.SubFormat = subtype;
    return format;
}

ExclusiveStream::ExclusiveStream(IMMDevice *device, WAVEFORMATEX *format, HRESULT &formatSupport)
    : event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    if (!event_) {
        throw Failure{"CreateEvent", HRESULT_FROM_WIN32(GetLastError())};
    }
    client = activate(device);
    formatSupport = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, format, nullptr);
    REFERENCE_TIME period = 0;
    check(client->GetDevicePeriod(&period, nullptr), "GetDevicePeriod");
    const auto initialize = [&] {
        return client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                                  period, format, nullptr);
    };
    HRESULT result = initialize();
    if (result == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        check(client->GetBufferSize(&frames), "GetBufferSize(alignment)");
        period = (10000000LL * frames + format->nSamplesPerSec / 2) / format->nSamplesPerSec;
        client.Reset();
        client = activate(device);
        result = initialize();
    }
    check(result, "Initialize");
    check(client->GetBufferSize(&frames), "GetBufferSize");
    check(client->SetEventHandle(eventHandle()), "SetEventHandle");
}

void checkWait(DWORD wait) {
    if (wait == WAIT_FAILED) {
        throw Failure{"Wait for WASAPI event", HRESULT_FROM_WIN32(GetLastError())};
    }
    if (wait == WAIT_TIMEOUT) {
        throw Failure{"Wait for WASAPI event", HRESULT_FROM_WIN32(ERROR_TIMEOUT)};
    }
}

std::wstring endpointId(IMMDevice *device) {
    LPWSTR raw = nullptr;
    check(device->GetId(&raw), "Get endpoint ID");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> id(raw, CoTaskMemFree);
    return std::wstring(id.get());
}

void writeSilence(IAudioRenderClient *render, UINT32 frames) {
    BYTE *data = nullptr;
    check(render->GetBuffer(frames, &data), "Get render buffer");
    check(render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT), "Release silent render buffer");
}

} // namespace bridge::wasapi
