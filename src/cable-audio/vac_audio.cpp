#include "vac_wire.h"
#include "vac_clock.h"
#include "stereo_fifo.h"

#include <winioctl.h>
#include <ks.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

namespace bridge::vac {
namespace {
using wasapi::ComPtr;
using Handle = std::unique_ptr<void, wasapi::EventCloser>;

// VAC 4.71 API v7 wire values. See the version and layout checks in README.md.
constexpr unsigned apiVersion = 7;
constexpr DWORD cableInfoRequest = 0x226008;
constexpr DWORD streamListRequest = 0x22604c;
constexpr DWORD setClockRequest = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80b, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr size_t cableInfoBytes = 352;
constexpr size_t streamBytes = 272;
constexpr size_t maxStreams = 1024;
constexpr size_t periodOffset = 4;
constexpr size_t currentOffset = 36;
constexpr size_t recordingOffset = 76;
constexpr size_t playbackOffset = 80;
constexpr size_t clockOffset = 96;
constexpr size_t overflowsOffset = 236;
constexpr size_t underflowsOffset = 240;
constexpr size_t streamFormatOffset = 148;
constexpr GUID propertySet{0x0d13c528, 0xa6fc, 0x47f1, {0x8f, 0xee, 0xc5, 0xdd, 0x46, 0xf1, 0xfb, 0xb1}};
constexpr PROPERTYKEY ksPathKey{{0x233164c8, 0x1b2c, 0x4c7d, {0xbc, 0x68, 0xb6, 0x71, 0x68, 0x7a, 0x25, 0x67}}, 1};
constexpr GUID pcmSubtype{1, 0, 0x0010, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
constexpr std::wstring_view productId = L"#{83ed7f0e-2028-4956-b0b4-39c76fdaef1d}#";
static_assert(sizeof(WAVEFORMATEXTENSIBLE) == 40);

using wire::Endpoint;

Handle openInterface(const wchar_t *path, DWORD &error, DWORD access = GENERIC_READ) {
    const HANDLE handle = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
    error = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    return Handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
}

bool ksGet(HANDLE filter, ULONG propertyId, void *out, DWORD capacity, DWORD &bytes) {
    KSPROPERTY property{propertySet, propertyId, KSPROPERTY_TYPE_GET};
    return DeviceIoControl(filter, IOCTL_KS_PROPERTY, &property, sizeof(property), out, capacity, &bytes, nullptr);
}

std::wstring vacFilterPath(IPropertyStore &properties) {
    PROPVARIANT property{};
    const auto hr = properties.GetValue(ksPathKey, &property);
    std::wstring path = SUCCEEDED(hr) && property.vt == VT_LPWSTR && property.pwszVal ? property.pwszVal : L"";
    PropVariantClear(&property);
    const auto prefix = path.find(L"\\\\?\\");
    if (prefix == std::wstring::npos) {
        return {};
    }
    path.erase(0, prefix);
    std::wstring normalized = path;
    std::ranges::transform(normalized, normalized.begin(),
                           [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (normalized.find(productId) == std::wstring::npos) {
        return {};
    }
    return path;
}

std::optional<Endpoint> identify(IMMDevice &device, EDataFlow flow) {
    ComPtr<IPropertyStore> properties;
    if (FAILED(device.OpenPropertyStore(STGM_READ, &properties))) {
        return {};
    }
    const auto path = vacFilterPath(*properties.Get());
    if (path.empty()) {
        return {};
    }
    DWORD error{};
    const auto filter = openInterface(path.c_str(), error);
    if (!filter) {
        return {};
    }
    std::array<unsigned, 2> details{};
    DWORD bytes{};
    if (!ksGet(filter.get(), 0, details.data(), sizeof(details), bytes) || bytes != sizeof(details) ||
        details[0] >= 256 || details[1] != (flow == eRender ? 2U : 1U)) {
        return {};
    }
    std::array<wchar_t, 512> instance{};
    if (!ksGet(filter.get(), 1, instance.data(), sizeof(instance), bytes) ||
        bytes < 2 * sizeof(wchar_t) || bytes > sizeof(instance) || bytes % sizeof(wchar_t) != 0) {
        return {};
    }
    const std::wstring_view buffer(instance.data(), bytes / sizeof(wchar_t));
    const auto terminator = buffer.find(L'\0');
    if (terminator == std::wstring_view::npos || !buffer.starts_with(L"\\\\?\\")) {
        return {};
    }
    return Endpoint{wasapi::endpointId(&device), std::wstring(buffer.substr(0, terminator)), details[0], flow};
}

bool sameLine(const Endpoint &left, const Endpoint &right) {
    return left.cable == right.cable &&
           CompareStringOrdinal(left.instance.c_str(), -1, right.instance.c_str(), -1, TRUE) == CSTR_EQUAL;
}

template <typename T> T valueAt(std::span<const BYTE> bytes, size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool supported(const WAVEFORMATEXTENSIBLE &format) noexcept {
    const auto &wave = format.Format;
    const auto bits = wave.wBitsPerSample;
    if (wave.nChannels != 2 || wave.nBlockAlign != bits / 4 || wave.nSamplesPerSec == 0) {
        return false;
    }
    if (wave.wFormatTag == WAVE_FORMAT_PCM) {
        return pcm::sampleBytesFor(bits, bits).has_value();
    }
    return wave.wFormatTag == WAVE_FORMAT_EXTENSIBLE && wave.cbSize >= 22 &&
           format.SubFormat == pcmSubtype && pcm::sampleBytesFor(bits, format.Samples.wValidBitsPerSample).has_value();
}

Snapshot failure(Status status, HRESULT error = S_OK) {
    Snapshot result;
    result.status = status;
    result.error = error;
    return result;
}

} // namespace

std::wstring captureFilterPath(IMMDevice &endpoint) {
    ComPtr<IPropertyStore> properties;
    wasapi::check(endpoint.OpenPropertyStore(STGM_READ, &properties), "Read VAC capture endpoint properties");
    const auto path = vacFilterPath(*properties.Get());
    if (path.empty()) {
        throw wasapi::Failure{"Find VAC capture filter", HRESULT_FROM_WIN32(ERROR_NOT_FOUND)};
    }
    return path;
}

Snapshot wire::ioFailure(DWORD error) {
    const auto status = error == ERROR_ACCESS_DENIED ? Status::AccessDenied :
                        error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED ? Status::UnsupportedApi :
                        error == ERROR_INSUFFICIENT_BUFFER || error == ERROR_MORE_DATA ? Status::InvalidResponse :
                        Status::Unavailable;
    return failure(status, HRESULT_FROM_WIN32(error));
}

Snapshot wire::decode(std::span<const BYTE> cable, std::span<const BYTE> records) {
    if (cable.size() != cableInfoBytes || records.size() % streamBytes != 0) {
        return failure(Status::InvalidResponse);
    }
    Snapshot result;
    result.recording = valueAt<unsigned>(cable, recordingOffset);
    result.playback = valueAt<unsigned>(cable, playbackOffset);
    result.counters = {valueAt<unsigned>(cable, periodOffset), valueAt<unsigned>(cable, overflowsOffset),
                       valueAt<unsigned>(cable, underflowsOffset)};
    if (result.recording > maxStreams || result.playback > maxStreams ||
        result.recording + result.playback > maxStreams) {
        return failure(Status::InvalidResponse);
    }
    if (records.size() / streamBytes != result.playback + result.recording) {
        return failure(Status::Changing);
    }
    if (records.empty()) {
        result.status = Status::Idle;
        return result;
    }
    const auto current = valueAt<WAVEFORMATEXTENSIBLE>(cable, currentOffset);
    if (current.Format.wFormatTag != 0) {
        result.current = current;
    }
    unsigned captures = 0;
    result.streams.reserve(records.size() / streamBytes);
    while (!records.empty()) {
        const auto role = (valueAt<unsigned>(records, 0) & 1) ? Role::Recording : Role::Playback;
        const auto id = valueAt<unsigned>(records, 8);
        const auto state = valueAt<unsigned>(records, 188);
        if (state > KSSTATE_RUN ||
            std::ranges::any_of(result.streams, [id](const Stream &stream) { return stream.id == id; })) {
            return failure(Status::InvalidResponse);
        }
        captures += role == Role::Recording;
        result.streams.push_back({id, role, state, valueAt<WAVEFORMATEXTENSIBLE>(records, streamFormatOffset)});
        records = records.subspan(streamBytes);
    }
    if (captures != result.recording) {
        return failure(Status::Changing);
    }
    const bool formatsSupported = (!result.current || supported(*result.current)) && std::ranges::all_of(
        result.streams, [](const Stream &stream) { return supported(stream.format); });
    result.status = formatsSupported ? Status::Active : Status::UnsupportedFormat;
    return result;
}
std::wstring Line::name() const {
    return L"VAC Line " + std::to_wstring(number);
}

bool isVacEndpoint(IPropertyStore &properties) {
    return !vacFilterPath(properties).empty();
}

std::vector<Line> discover(IMMDeviceEnumerator &enumerator) {
    std::vector<Endpoint> endpoints;
    for (const auto flow : {eRender, eCapture}) {
        ComPtr<IMMDeviceCollection> collection;
        wasapi::check(enumerator.EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection), "List audio endpoints");
        UINT count{};
        wasapi::check(collection->GetCount(&count), "Count audio endpoints");
        for (UINT index = 0; index < count; ++index) {
            ComPtr<IMMDevice> device;
            wasapi::check(collection->Item(index, &device), "Read audio endpoint");
            if (auto endpoint = identify(*device.Get(), flow)) {
                endpoints.push_back(std::move(*endpoint));
            }
        }
    }
    return wire::pair(endpoints);
}

std::vector<Line> wire::pair(std::span<const Endpoint> endpoints) {
    std::vector<Line> lines;
    for (const auto &render : endpoints) {
        if (render.flow != eRender) {
            continue;
        }
        const auto matches = [&](const Endpoint &endpoint) { return sameLine(render, endpoint); };
        if (std::ranges::count_if(endpoints, matches) != 2) {
            continue;
        }
        const auto capture = std::ranges::find_if(endpoints, [&](const Endpoint &endpoint) {
            return endpoint.flow == eCapture && matches(endpoint);
        });
        if (capture != endpoints.end()) {
            lines.push_back({render.id, capture->id, render.instance, render.cable + 1});
        }
    }
    return lines;
}

Snapshot read(const Line &line) {
    return Reader(line).read();
}

ClockControl::ClockControl(const Line &line) : path_(line.interfacePath), cable_(line.number) {}

ClockControl::~ClockControl() { restore(); }

HRESULT ClockControl::read(unsigned &factor) noexcept {
    if (cable_ < 1 || cable_ > 256 || path_.empty()) {
        return E_INVALIDARG;
    }
    if (!handle_) {
        DWORD error{};
        handle_ = openInterface(path_.c_str(), error, GENERIC_READ | GENERIC_WRITE);
        if (!handle_) {
            return HRESULT_FROM_WIN32(error);
        }
    }
    std::array<unsigned, 2> request{apiVersion, cable_ - 1};
    std::array<BYTE, cableInfoBytes> response{};
    DWORD bytes{};
    if (!DeviceIoControl(handle_.get(), cableInfoRequest, request.data(), sizeof(request),
                         response.data(), static_cast<DWORD>(response.size()), &bytes, nullptr)) {
        const auto error = GetLastError();
        handle_.reset();
        return HRESULT_FROM_WIN32(error);
    }
    if (bytes != response.size()) {
        return E_UNEXPECTED;
    }
    factor = valueAt<unsigned>(response, clockOffset);
    return factor != 0 ? S_OK : E_UNEXPECTED;
}

HRESULT ClockControl::write(unsigned factor) noexcept {
    std::array<unsigned, 3> request{apiVersion, cable_ - 1, factor};
    DWORD bytes{};
    if (!DeviceIoControl(handle_.get(), setClockRequest, request.data(), sizeof(request), nullptr, 0, &bytes, nullptr)) {
        const auto error = GetLastError();
        handle_.reset();
        return HRESULT_FROM_WIN32(error);
    }
    return S_OK;
}

HRESULT ClockControl::apply(unsigned factor) noexcept {
    if (factor == 0) {
        return E_INVALIDARG;
    }
    unsigned current{};
    if (const auto result = read(current); FAILED(result) || current == factor) {
        return result;
    }
    if (const auto result = write(factor); FAILED(result)) {
        return result;
    }
    if (current != applied_) {
        previous_ = current;
    }
    applied_ = factor;
    const auto result = read(current);
    return FAILED(result) ? result : current == factor ? S_OK : E_FAIL;
}

HRESULT ClockControl::restore() noexcept {
    if (!previous_) {
        return S_FALSE;
    }
    unsigned current{};
    if (const auto result = read(current); FAILED(result)) {
        return result;
    }
    // The panel or another client may have set a new value during the session.
    if (current != applied_) {
        previous_ = applied_ = 0;
        return S_FALSE;
    }
    if (const auto result = write(previous_); FAILED(result)) {
        return result;
    }
    const auto result = read(current);
    if (FAILED(result) || current != previous_) {
        return FAILED(result) ? result : E_FAIL;
    }
    previous_ = applied_ = 0;
    return S_OK;
}

Reader::Reader(Line line) : line_(std::move(line)), records_((maxStreams + 1) * streamBytes) {}

Snapshot Reader::read() {
    if (line_.number < 1 || line_.number > 256 || line_.interfacePath.empty()) {
        return failure(Status::Unavailable, E_INVALIDARG);
    }
    if (!handle_) {
        DWORD error{};
        handle_ = openInterface(line_.interfacePath.c_str(), error);
        if (!handle_) {
            return wire::ioFailure(error);
        }
    }
    std::array<unsigned, 2> request{apiVersion, line_.number - 1};
    auto query = [&](DWORD code, void *data, DWORD capacity, DWORD &bytes) {
        return DeviceIoControl(handle_.get(), code, request.data(), sizeof(request), data, capacity, &bytes, nullptr);
    };
    std::array<BYTE, cableInfoBytes> before{}, after{};
    // An extra record lets the reader detect overflow even if the driver truncates with success.
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        DWORD cableSize{}, streamSize{}, finalSize{};
        if (!query(cableInfoRequest, before.data(), sizeof(before), cableSize) ||
            !query(streamListRequest, records_.data(), static_cast<DWORD>(records_.size()), streamSize) ||
            !query(cableInfoRequest, after.data(), sizeof(after), finalSize)) {
            const auto error = GetLastError();
            handle_.reset();
            return wire::ioFailure(error);
        }
        if (cableSize != before.size() || finalSize != after.size() || streamSize > maxStreams * streamBytes) {
            return failure(Status::InvalidResponse);
        }
        const auto observed = std::span(before).subspan(currentOffset, playbackOffset + sizeof(unsigned) - currentOffset);
        if (!std::ranges::equal(observed, std::span(after).subspan(currentOffset, observed.size()))) {
            continue;
        }
        auto snapshot = wire::decode(before, std::span(records_).first(streamSize));
        if (snapshot.status != Status::Changing) {
            return snapshot;
        }
    }
    return failure(Status::Changing);
}

bool supportsCapture(const WAVEFORMATEXTENSIBLE &format) noexcept {
    constexpr DWORD stereoMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    const auto bytesPerSecond = std::uint64_t{format.Format.nSamplesPerSec} * format.Format.nBlockAlign;
    return supported(format) && format.Format.nAvgBytesPerSec == bytesPerSecond &&
           ((format.Format.wFormatTag == WAVE_FORMAT_PCM && format.Format.cbSize == 0) ||
            (format.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && format.Format.cbSize == 22 &&
             (format.dwChannelMask == stereoMask || format.dwChannelMask == 0)));
}

bool sameFormat(const WAVEFORMATEXTENSIBLE &left, const WAVEFORMATEXTENSIBLE &right) noexcept {
    const auto descriptor = [](const WAVEFORMATEXTENSIBLE &format) {
        const auto &wave = format.Format;
        const bool extended = wave.wFormatTag == WAVE_FORMAT_EXTENSIBLE;
        const auto subtype = extended ? format.SubFormat : GUID{wave.wFormatTag, 0, pcmSubtype.Data3,
            {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
        const auto mask = extended ? format.dwChannelMask : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        return std::tuple{subtype, wave.nSamplesPerSec, wave.nChannels, mask, wave.wBitsPerSample,
                          extended ? format.Samples.wValidBitsPerSample : wave.wBitsPerSample, wave.nBlockAlign};
    };
    return descriptor(left) == descriptor(right);
}

const wchar_t *statusName(Status status) noexcept {
    switch (status) {
    case Status::Active: return L"active";
    case Status::Idle: return L"idle";
    case Status::AccessDenied: return L"access denied";
    case Status::UnsupportedFormat: return L"unsupported format";
    case Status::UnsupportedApi: return L"unsupported API";
    case Status::InvalidResponse: return L"invalid response";
    case Status::Changing: return L"streams changing";
    case Status::Unavailable: return L"unavailable";
    }
    return L"unavailable";
}

std::wstring describe(const Snapshot &snapshot) {
    const auto formatText = [](const WAVEFORMATEXTENSIBLE &format) {
        const auto &wave = format.Format;
        return std::to_wstring(wave.nSamplesPerSec) + L" Hz / " + std::to_wstring(wave.wBitsPerSample) +
               L" bit / " + std::to_wstring(wave.nChannels) + L" ch";
    };
    std::wstring text = statusName(snapshot.status);
    if (snapshot.error != S_OK) {
        wchar_t hex[12]{};
        swprintf_s(hex, L"0x%08lX", static_cast<unsigned long>(snapshot.error));
        text += L" (" + std::wstring(hex) + L")";
    }
    if (snapshot.status == Status::Active || snapshot.status == Status::Idle || snapshot.status == Status::UnsupportedFormat) {
        text += L" | Pb/Rc " + std::to_wstring(snapshot.playback) + L"/" + std::to_wstring(snapshot.recording);
    }
    if (snapshot.current) {
        text += L" | Current format " + formatText(*snapshot.current);
    }
    for (const auto &stream : snapshot.streams) {
        text += stream.role == Role::Playback ? L" | Playback #" : L" | Recording #";
        text += std::to_wstring(stream.id) + L" " + formatText(stream.format);
    }
    return text;
}
} // namespace bridge::vac
