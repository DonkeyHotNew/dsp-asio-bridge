#include "device_controller.h"
#include "host-diagnostics.h"
#include "../common/ascii_text.h"
#include "controller_strings.h"
#include "cable_audio.h"
#include "vac_audio.h"
#include "host-control.h"
#include "../vst3-chain/vst3_chain.h"

#include <propsys.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace bridge::ui {
namespace {
using bridge::wasapi::check;
using bridge::wasapi::ComPtr;
struct CloseHandleOnExit {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
struct CloseKey {
    void operator()(HKEY key) const noexcept { RegCloseKey(key); }
};
struct Unmap {
    void operator()(void *view) const noexcept { UnmapViewOfFile(view); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;
using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, CloseKey>;

struct LaunchError : std::runtime_error {
    LaunchError(const char *detail, host::ErrorOperation operation, DWORD code)
        : std::runtime_error(detail), operation(operation), code(code) {}
    host::ErrorOperation operation;
    DWORD code;
};

void requireWin(bool success, const char *operation,
                host::ErrorOperation diagnostic = host::ErrorOperation::LaunchHandles) {
    if (!success) {
        throw LaunchError(operation, diagnostic, GetLastError());
    }
}

std::filesystem::path executableDirectory() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    requireWin(length > 0 && length < path.size(), "Cannot locate DspAsioBridge.exe");
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path routeFile() {
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!length) {
        return {};
    }
    std::wstring path(length, L'\0');
    const auto written = GetEnvironmentVariableW(L"LOCALAPPDATA", path.data(), length);
    if (!written || written >= length) {
        return {};
    }
    path.resize(written);
    return std::filesystem::path(path) / L"dsp_asio_bridge" / L"devices.ini";
}

std::wstring readRouteSetting(const std::filesystem::path &file, const wchar_t *name) {
    std::wstring value(8192, L'\0');
    value.resize(GetPrivateProfileStringW(L"Route", name, L"", value.data(),
                                          static_cast<DWORD>(value.size()), file.c_str()));
    return ascii::decode(std::wstring_view(value));
}

std::wstring quote(const std::wstring &value) {
    std::wstring result(1, L'"');
    size_t slashes = 0;
    for (const auto character : value) {
        if (character == L'\\') {
            ++slashes;
        } else {
            result.append(character == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            result += character;
            slashes = 0;
        }
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

std::wstring number(HANDLE handle) {
    return std::to_wstring(reinterpret_cast<ULONG_PTR>(handle));
}

std::wstring_view vacStatusText(vac::Status status) noexcept {
    switch (status) {
    case vac::Status::Active: return bridge::i18n::text(L"VacActive");
    case vac::Status::Idle: return bridge::i18n::text(L"VacIdle");
    case vac::Status::AccessDenied: return bridge::i18n::text(L"VacAccessDenied");
    case vac::Status::UnsupportedFormat: return bridge::i18n::text(L"VacUnsupportedFormat");
    case vac::Status::UnsupportedApi: return bridge::i18n::text(L"VacUnsupportedApi");
    case vac::Status::InvalidResponse: return bridge::i18n::text(L"VacInvalidResponse");
    case vac::Status::Changing: return bridge::i18n::text(L"VacChanging");
    case vac::Status::Unavailable: return bridge::i18n::text(L"VacUnavailable");
    }
    return bridge::i18n::text(L"VacStatusUnavailable");
}

std::wstring formatSupportedRates(std::string_view csv) {
    std::wstring result;
    while (!csv.empty()) {
        const auto separator = csv.find(',');
        const auto token = csv.substr(0, separator);
        std::uint32_t rate{};
        const auto end = token.data() + token.size();
        const auto parsed = std::from_chars(token.data(), end, rate);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !rate) {
            return {};
        }
        if (!result.empty()) {
            result += L" · ";
        }
        result += formatKilohertz(rate);
        if (separator == std::string_view::npos) {
            break;
        }
        csv.remove_prefix(separator + 1);
    }
    return result;
}

std::wstring_view hostErrorText(DeviceTask task, std::string_view error = {}) noexcept {
    if (task == DeviceTask::Inspect) {
        return bridge::i18n::text(L"AsioInspectError");
    }
    if (task == DeviceTask::Panel) {
        return bridge::i18n::text(L"AsioPanelError");
    }
    if (error.ends_with(" (0x8889000A)")) {
        return bridge::i18n::text(L"InputInUse");
    }
    if (error.starts_with("code=")) {
        const auto code = error.substr(5);
        if (code.substr(0, code.find(' ')) == vst3::LegacyVst2EnabledError::code) {
            return bridge::i18n::text(L"LegacyVst2Message");
        }
    }
    struct Translation {
        std::string_view prefix;
        std::wstring_view message;
    };
    const Translation translations[]{
        {"StartTrace (0x80070005)", bridge::i18n::text(L"HifiTraceAccessDenied")},
        {"StartTrace", bridge::i18n::text(L"HifiTraceError")},
        {"Selected VAC line is unavailable", bridge::i18n::text(L"SelectAvailableVacLine")},
        {"Open ASIO driver", bridge::i18n::text(L"AsioOpenError")},
        {"Cannot initialize the ASIO driver", bridge::i18n::text(L"AsioStartError")},
        {"Invalid ASIO output pair", bridge::i18n::text(L"SelectAnotherStereoPair")},
        {"Load x64 EqualizerAPOAsio.dll", bridge::i18n::text(L"XtLoadError")},
        {"The XT wrapper factory", bridge::i18n::text(L"XtLoadError")},
        {"XT did not return a wrapper", bridge::i18n::text(L"XtLoadError")},
        {"Create XT wrapper", bridge::i18n::text(L"XtLoadError")},
        {"Unsupported VAC capture format", bridge::i18n::text(L"InputFormatError")},
        {"Unsupported capture PCM format", bridge::i18n::text(L"InputFormatError")},
        {"setSampleRate", bridge::i18n::text(L"AsioSetRateError")},
        {"getSampleRate", bridge::i18n::text(L"AsioGetRateError")},
        {"Read native ASIO rate", bridge::i18n::text(L"AsioGetRateError")},
        {"Unexpected ASIO sample rate", bridge::i18n::text(L"AsioRateMismatch")},
        {"The native ASIO", bridge::i18n::text(L"AsioRateMismatch")},
        {"FIFO cannot hold the prefill", bridge::i18n::text(L"FifoIncreaseCapacity")},
        {"Invalid FIFO configuration", bridge::i18n::text(L"FifoInvalidConfig")},
        {"VAC calibration requires an idle line", bridge::i18n::text(L"VacCalibrationNeedsIdle")},
        {"VAC calibration verification", bridge::i18n::text(L"VacCalibrationDrift")},
        {"VAC calibration needs", bridge::i18n::text(L"VacCalibrationNeedsSignal")},
        {"VAC calibration timed out", bridge::i18n::text(L"VacCalibrationTimeout")},
        {"VAC calibration could not start", bridge::i18n::text(L"VacCalibrationAsioError")},
        {"Save VAC calibration profile", bridge::i18n::text(L"VacCalibrationSaveError")},
        {"Set VAC calibration correction", bridge::i18n::text(L"VacCorrectionApplyError")},
        {"Restore VAC correction", bridge::i18n::text(L"VacCorrectionRestoreError")},
    };
    const auto match = std::ranges::find_if(translations, [&](const auto &entry) {
        return error.starts_with(entry.prefix);
    });
    return match != std::end(translations) ? match->message :
           task == DeviceTask::Calibrating ? bridge::i18n::text(L"VacCalibrationError") : bridge::i18n::text(L"EngineError");
}
} // namespace

std::wstring formatKilohertz(std::uint32_t rate) {
    auto text = std::to_wstring(rate / 1000);
    for (size_t offset = text.size(); offset > 3;) {
        offset -= 3;
        text.insert(offset, 1, bridge::i18n::digitGroupSeparator());
    }
    if (rate % 1000) {
        auto fraction = std::to_wstring(1000 + rate % 1000).substr(1);
        fraction.resize(fraction.find_last_not_of(L'0') + 1);
        text += bridge::i18n::decimalSeparator() + fraction;
    }
    return text;
}

std::vector<CaptureDevice> captureDevices() {
    const wasapi::Apartment apartment;
    check(apartment.result, "Initialize WASAPI enumeration apartment");
    const auto enumerator = wasapi::enumerateDevices();
    std::wstring cableId;
    try {
        cableId = wasapi::endpointId(wasapi::findCable(eCapture).Get());
        wasapi::findCable(eRender);
    } catch (...) {
        cableId.clear();
    }
    ComPtr<IMMDeviceCollection> collection;
    check(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection), "List WASAPI inputs");
    UINT count{};
    check(collection->GetCount(&count), "Count WASAPI inputs");
    std::vector<vac::Line> vacLines;
    try {
        vacLines = vac::discover(*enumerator.Get());
    } catch (const std::exception &) {
        // Keep the WASAPI list available if VAC discovery fails.
    }
    std::vector<CaptureDevice> devices;
    for (UINT index = 0; index < count; ++index) {
        ComPtr<IMMDevice> device;
        check(collection->Item(index, &device), "Read WASAPI input");
        auto id = wasapi::endpointId(device.Get());
        ComPtr<IPropertyStore> properties;
        check(device->OpenPropertyStore(STGM_READ, &properties), "Read WASAPI device properties");
        auto name = wasapi::endpointName(*properties.Get());
        if (name.empty()) {
            name = id;
        }
        auto backend = id == cableId ? InputBackend::HiFiEtw : InputBackend::Unsupported;
        const auto line = std::ranges::find(vacLines, id, &vac::Line::captureId);
        std::wstring vacStatus;
        if (line != vacLines.end()) {
            backend = InputBackend::Vac;
            const auto snapshot = vac::read(*line);
            if (snapshot.status == vac::Status::Idle && snapshot.counters.periodMs != 0) {
                vacStatus = line->name() + L" · Pb/Rc " + std::to_wstring(snapshot.playback) + L"/" +
                            std::to_wstring(snapshot.recording) + L" · " +
                            std::to_wstring(snapshot.counters.periodMs) + bridge::i18n::text(L"Milliseconds");
            } else {
                vacStatus = vacStatusText(snapshot.status);
            }
        }
        devices.push_back({std::move(id), std::move(name), backend, std::move(vacStatus)});
    }
    std::sort(devices.begin(), devices.end(), [](const auto &left, const auto &right) {
        const auto startsWithCyrillic = [](std::wstring_view name) {
            const auto firstLetter = std::ranges::find_if(name, [](wchar_t character) {
                return IsCharAlphaW(character) != FALSE;
            });
            return firstLetter != name.end() && *firstLetter >= L'\u0400' && *firstLetter <= L'\u052f';
        };
        const bool leftCyrillic = startsWithCyrillic(left.name);
        const bool rightCyrillic = startsWithCyrillic(right.name);
        if (leftCyrillic != rightCyrillic) {
            return leftCyrillic;
        }
        const auto order = CompareStringEx(leftCyrillic ? L"ru-RU" : L"en-US", NORM_IGNORECASE | SORT_DIGITSASNUMBERS,
                                           left.name.c_str(), -1, right.name.c_str(), -1,
                                           nullptr, nullptr, 0);
        if (order == CSTR_EQUAL) {
            return left.id < right.id;
        }
        return order == CSTR_LESS_THAN;
    });
    return devices;
}

std::vector<AsioDriver> asioDrivers() {
    HKEY raw{};
    const auto status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ | KEY_WOW64_64KEY, &raw);
    if (status == ERROR_FILE_NOT_FOUND) {
        return {};
    }
    check(HRESULT_FROM_WIN32(status), "Open x64 ASIO registrations");
    const Key registry(raw);
    std::vector<AsioDriver> drivers;
    for (DWORD index = 0;; ++index) {
        std::array<wchar_t, 256> key{};
        DWORD nameSize = static_cast<DWORD>(key.size());
        const auto next = RegEnumKeyExW(raw, index, key.data(), &nameSize, nullptr, nullptr, nullptr, nullptr);
        if (next == ERROR_NO_MORE_ITEMS) {
            break;
        }
        check(HRESULT_FROM_WIN32(next), "Read registered ASIO driver");
        std::array<wchar_t, 64> clsid{};
        DWORD bytes = static_cast<DWORD>(sizeof(clsid));
        GUID parsed{};
        if (RegGetValueW(raw, key.data(), L"CLSID", RRF_RT_REG_SZ, nullptr, clsid.data(), &bytes) == ERROR_SUCCESS &&
            SUCCEEDED(CLSIDFromString(clsid.data(), &parsed))) {
            drivers.push_back({key.data(), clsid.data()});
        }
    }
    return drivers;
}

std::optional<DeviceRoute> loadRoute() {
    const auto file = routeFile();
    if (file.empty() || !std::filesystem::is_regular_file(file)) {
        return {};
    }
    DeviceRoute route{readRouteSetting(file, L"CaptureId"), readRouteSetting(file, L"AsioKey"),
                      readRouteSetting(file, L"AsioClsid")};
    // An absent key uses the legacy backend. An empty value is invalid.
    wchar_t backend[32]{};
    GetPrivateProfileStringW(L"Route", L"InputBackend", L"HiFiEtw", backend, ARRAYSIZE(backend), file.c_str());
    const std::wstring_view value{backend};
    route.backend = value == L"Vac" ? InputBackend::Vac :
                    value == L"HiFiEtw" ? InputBackend::HiFiEtw : InputBackend::Unsupported;
    const auto pair = readRouteSetting(file, L"FirstChannel");
    wchar_t *end{};
    const auto index = std::wcstol(pair.c_str(), &end, 10);
    if (end != pair.c_str() && *end == L'\0' && index >= 0 && index < 65535) {
        route.firstChannel = static_cast<int>(index);
    }
    return route;
}

void saveRoute(const DeviceRoute &route) {
    const auto file = routeFile();
    if (file.empty() || route.backend == InputBackend::Unsupported ||
        route.captureId.find_first_of(L"\r\n") != std::wstring::npos ||
        route.driverKey.find_first_of(L"\r\n") != std::wstring::npos) {
        throw std::runtime_error("Cannot store the selected route");
    }
    std::filesystem::create_directories(file.parent_path());
    auto temporary = file;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    const std::string backend = route.backend == InputBackend::Vac ? "Vac" : "HiFiEtw";
    const auto text = "[Route]\r\nInputBackend=" + backend +
                      "\r\nCaptureId=" + ascii::encode(std::wstring_view(route.captureId)) +
                      "\r\nAsioKey=" + ascii::encode(std::wstring_view(route.driverKey)) +
                      "\r\nAsioClsid=" + ascii::encode(std::wstring_view(route.driverClsid)) +
                      "\r\nFirstChannel=" + std::to_string(route.firstChannel) + "\r\n";
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.close();
    if (!stream || !MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("Cannot save devices.ini");
    }
}

class DeviceController::Child {
  public:
    Child(const std::filesystem::path &helper, std::vector<std::wstring> arguments, std::optional<FifoConfig> config,
          bool editor = false, HANDLE measurementJob = nullptr) {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        HANDLE reader{}, writer{};
        requireWin(CreatePipe(&reader, &writer, &inherit, 256 * 1024) != FALSE, "Cannot create the ASIO host pipe",
                   host::ErrorOperation::LaunchPipe);
        reader_.reset(reader);
        const Handle output(writer);
        requireWin(SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0) != FALSE, "Cannot protect the ASIO pipe",
                   host::ErrorOperation::LaunchPipe);
        const auto nullInput = CreateFileW(L"NUL", measurementJob ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        requireWin(nullInput != INVALID_HANDLE_VALUE, "Cannot open NUL for the ASIO host");
        const Handle input(nullInput);
        std::vector<HANDLE> handles{writer, input.get()};
        if (config || editor) {
            stop_.reset(CreateEventW(&inherit, TRUE, FALSE, nullptr));
            requireWin(stop_ != nullptr, "Cannot create ASIO stop event");
            handles.push_back(stop_.get());
            arguments.push_back(number(stop_.get()));
        }
        if (config) {
            panel_.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
            requireWin(panel_ != nullptr, "Cannot create the ASIO panel event");
            controlFile_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0,
                                                  sizeof(host::Control), nullptr));
            requireWin(controlFile_ != nullptr, "Cannot create ASIO session controls");
            control_.reset(static_cast<host::Control *>(MapViewOfFile(controlFile_.get(), FILE_MAP_ALL_ACCESS, 0, 0,
                                                                      sizeof(host::Control))));
            requireWin(control_ != nullptr, "Cannot map ASIO session controls");
            control_->globalBypass = host::inheritBypass;
            configure(*config);
            handles.push_back(controlFile_.get());
            handles.push_back(panel_.get());
            arguments.push_back(number(controlFile_.get()));
            arguments.push_back(number(panel_.get()));
        }
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = writer;
        startup.StartupInfo.hStdError = measurementJob ? input.get() : writer;
        startup.StartupInfo.hStdInput = input.get();
        SIZE_T bytes = 0;
        const DWORD attributeCount = measurementJob ? 2 : 1;
        InitializeProcThreadAttributeList(nullptr, attributeCount, 0, &bytes);
        std::vector<std::byte> space(bytes);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(space.data());
        requireWin(InitializeProcThreadAttributeList(startup.lpAttributeList, attributeCount, 0, &bytes) != FALSE,
                   "Cannot initialize the ASIO host handle list");
        const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
            attributes(startup.lpAttributeList, DeleteProcThreadAttributeList);
        requireWin(UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                             handles.data(), handles.size() * sizeof(HANDLE), nullptr, nullptr) != FALSE,
                   "Cannot set inherited ASIO handles");
        if (measurementJob) {
            requireWin(UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                                 &measurementJob, sizeof(measurementJob), nullptr, nullptr) != FALSE,
                       "Cannot bind the measurement process to its owner");
        }
        auto command = quote(helper.wstring());
        for (const auto &argument : arguments) {
            command += L" " + quote(argument);
        }
        PROCESS_INFORMATION created{};
        requireWin(CreateProcessW(helper.c_str(), command.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                  &startup.StartupInfo, &created) != FALSE, "Cannot start the ASIO host",
                   host::ErrorOperation::LaunchProcess);
        CloseHandle(created.hThread);
        process_.reset(created.hProcess);
    }

    ~Child() { waitForExit(); }

    void waitForExit() noexcept {
        if (process_ && !finished()) {
            stop();
            if (WaitForSingleObject(process_.get(), 1800) == WAIT_TIMEOUT) {
                TerminateProcess(process_.get(), 1);
            }
        }
    }
    void stop() noexcept {
        if (stop_) {
            SetEvent(stop_.get());
        }
    }
    void configure(FifoConfig config) noexcept {
        if (control_) {
            InterlockedExchange(&control_->fifoSettings, host::packFifo(config.capacityMs, config.preFillMs));
        }
    }
    bool openPanel() noexcept { return SetEvent(panel_.get()) != FALSE; }
    void setGlobalBypass(bool bypass) noexcept {
        InterlockedExchange(&control_->globalBypass, bypass ? 1 : 0);
    }
    bool finished() const noexcept { return WaitForSingleObject(process_.get(), 0) == WAIT_OBJECT_0; }
    bool wait(DWORD ms) const noexcept { return WaitForSingleObject(process_.get(), ms) == WAIT_OBJECT_0; }
    void terminate() noexcept { TerminateProcess(process_.get(), 1); }
    DWORD processId() const noexcept { return GetProcessId(process_.get()); }
    DWORD exitCode() const noexcept {
        DWORD code = 1;
        GetExitCodeProcess(process_.get(), &code);
        return code;
    }
    std::vector<std::string> read(size_t limit = SIZE_MAX) {
        std::array<char, 8192> bytes{};
        DWORD available{};
        DWORD read{};
        while (PeekNamedPipe(reader_.get(), nullptr, 0, nullptr, &available, nullptr) && available &&
               ReadFile(reader_.get(), bytes.data(), (std::min)(available, static_cast<DWORD>(bytes.size())), &read,
                        nullptr) && read) {
            if (read > limit - bytesRead_) {
                throw std::runtime_error("Child output exceeds limit");
            }
            bytesRead_ += read;
            pending_.append(bytes.data(), read);
            if (pending_.size() >= 65536) {
                break;
            }
        }
        std::vector<std::string> lines;
        size_t lineStart = 0;
        for (auto end = pending_.find('\n', lineStart); end != std::string::npos;
             end = pending_.find('\n', lineStart)) {
            auto line = pending_.substr(lineStart, end - lineStart);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(std::move(line));
            lineStart = end + 1;
        }
        pending_.erase(0, lineStart);
        return lines;
    }

  private:
    Handle process_, reader_, stop_, controlFile_, panel_;
    std::unique_ptr<host::Control, Unmap> control_;
    std::string pending_;
    size_t bytesRead_{};
};

DeviceController::DeviceController(bool liveFixture)
    : helper_(executableDirectory() / L"dsp_asio_host.exe"),
      hostLog_(routeFile().parent_path(), {.liveFixture = liveFixture}),
      editorProgram_(helper_.parent_path() / L"dsp_vst3_editor.exe") {}

std::vector<std::string> DeviceController::measureResponse(const std::filesystem::path &settings, unsigned rate,
                                                          std::stop_token stop) {
    if (stop.stop_requested()) {
        return {};
    }
    // The OS also stops the isolated worker if the UI process exits before the coroutine resumes.
    const Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    requireWin(job && SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)),
               "Cannot create the measurement job");
    Child child(executableDirectory() / L"dsp_vst3_editor.exe",
                {L"--measure-response", settings.native(), std::to_wstring(rate)}, {}, false, job.get());
    std::vector<std::string> lines;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto drain = [&] {
        constexpr size_t byteLimit = 256 * 1024;
        auto batch = child.read(byteLimit);
        while (!batch.empty()) {
            for (auto &line : batch) {
                if (lines.size() >= 3000 || line.size() > 1024) {
                    throw std::runtime_error("Unexpected response size");
                }
                lines.push_back(std::move(line));
            }
            batch = child.read(byteLimit);
        }
    };
    try {
        while (!child.wait(5)) {
            if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error("Response measurement interrupted");
            }
            drain();
        }
        drain();
        if (child.exitCode() != 0) {
            throw std::runtime_error("Response measurement failed");
        }
    } catch (...) {
        child.terminate();
        throw;
    }
    return lines;
}

DeviceController::~DeviceController() {
    closeOfflineEditor();
    try {
        if (child_) {
            const auto drain = [&] {
                for (const auto &line : child_->read()) {
                    hostLog_.add(line);
                }
                hostLog_.publish();
            };
            child_->stop();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1800);
            while (!child_->finished() && std::chrono::steady_clock::now() < deadline) {
                drain();
                child_->wait(20);
            }
            if (!child_->finished()) {
                child_->terminate();
                child_->wait(200);
            }
            drain();
            if (const auto code = child_->exitCode(); code != 0 && code != STILL_ACTIVE) {
                hostLog_.add("error host exit " + std::to_string(code));
            }
        }
        hostLog_.finish();
    } catch (const std::exception &) {
        // Failure to save the remaining diagnostics must not prevent shutdown.
    }
}

bool DeviceController::installed() const { return std::filesystem::is_regular_file(helper_); }

void DeviceController::detectEditor(const std::filesystem::path &path) {
    probes_.try_emplace(path, vst3::ProbeResult::Pending);
}

bool DeviceController::hasEditor(const std::filesystem::path &path) const {
    const auto probe = probes_.find(path);
    return probe != probes_.end() && probe->second == vst3::ProbeResult::HasEditor;
}

bool DeviceController::pollEditor() {
    bool changed = false;
    if (probe_) {
        const auto outcome = probe_->result();
        if (outcome != vst3::ProbeResult::Pending) {
            probes_.at(probing_) = outcome;
            probe_.reset();
            changed = true;
        }
    }
    if (!probe_) {
        const auto pending = std::ranges::find_if(probes_, [](const auto &entry) {
            return entry.second == vst3::ProbeResult::Pending;
        });
        if (pending != probes_.end()) {
            probing_ = pending->first;
            probe_ = std::make_unique<vst3::GuiProbe>(editorProgram_, probing_);
        }
    }
    if (offlineEditor_) {
        if (offlineEditor_->finished()) {
            closeOfflineEditor();
            changed = true;
        } else {
            collectOfflineLog();
        }
    }
    return changed;
}

void DeviceController::collectOfflineLog() {
    for (const auto &line : offlineEditor_->read()) {
        if (line == "editor ready") {
            offlineEditorReady_ = true;
        } else if (line.starts_with("error ")) {
            hostLog_.add("vst3 offline " + line);
        }
    }
}

bool DeviceController::closeOfflineEditor() noexcept {
    if (!offlineEditor_) {
        return true;
    }
    offlineEditor_->waitForExit();
    const bool saved = offlineEditor_->exitCode() == 0;
    try {
        collectOfflineLog();
    } catch (const std::exception &) {
        // Release the editor even if its diagnostic output cannot be retained.
    }
    offlineEditor_.reset();
    offlineEditorReady_ = false;
    if (editorChannel_) {
        InterlockedCompareExchange(&(*editorChannel_)->offlineSlot, 0, static_cast<LONG>(offlineSlot_ + 1));
    }
    if (!saved) {
        editorIssue_ = bridge::i18n::text(L"Vst3EditorError");
    }
    return saved;
}

bool DeviceController::openEditor(size_t slot, std::uintptr_t owner) {
    editorIssue_.clear();
    if (slot >= 64 || (task_ != DeviceTask::Idle && task_ != DeviceTask::Streaming)) {
        return false;
    }
    auto *commands = editorChannel_ ? editorChannel_->operator->() : nullptr;
    if (task_ == DeviceTask::Streaming && !commands) {
        return false;
    }
    if (commands && vst3::readCommand(commands->ready[slot]) != 0) {
        if (!closeOfflineEditor()) {
            return false;
        }
        const auto pid = vst3::readCommand(commands->process);
        if (pid) {
            AllowSetForegroundWindow(static_cast<DWORD>(pid));
        }
        vst3::requestEditor(*commands, static_cast<unsigned>(slot));
        return true;
    }
    if (commands && vst3::readCommand(commands->preparing[slot]) != 0) {
        return false;
    }
    if (offlineEditor_ && offlineSlot_ == slot && !offlineEditor_->finished()) {
        collectOfflineLog();
        const auto pid = offlineEditor_->processId();
        AllowSetForegroundWindow(pid);
        const auto exhausted = EnumWindows([](HWND window, LPARAM expected) -> BOOL {
            DWORD ownerPid{};
            GetWindowThreadProcessId(window, &ownerPid);
            wchar_t name[64]{};
            if (ownerPid == static_cast<DWORD>(expected) && GetClassNameW(window, name, 64) &&
                std::wstring_view(name) == L"DspAsioBridge.Vst3Editor") {
                ShowWindowAsync(window, SW_RESTORE);
                SetForegroundWindow(window);
                return FALSE;
            }
            return TRUE;
        }, static_cast<LPARAM>(pid));
        // The window can disappear before the editor process has finished saving and exiting.
        if (!exhausted || !offlineEditorReady_) {
            return true;
        }
    }
    if (!closeOfflineEditor()) {
        return false;
    }
    if (commands) {
        InterlockedExchange(&commands->selected, 0);
    }
    try {
        offlineEditor_ = std::make_unique<Child>(
            editorProgram_, std::vector<std::wstring>{L"--open", vst3::settingsPath().wstring(),
                std::to_wstring(slot), std::to_wstring(owner), editorChannelName_}, std::nullopt, true);
        offlineSlot_ = slot;
        AllowSetForegroundWindow(offlineEditor_->processId());
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

void DeviceController::launch(std::vector<std::wstring> arguments, DeviceTask nextTask, std::optional<FifoConfig> config) {
    if (hasHost()) {
        return;
    }
    result_.clear();
    panelIssue_.clear();
    panelPending_ = false;
    const auto failed = [&](const std::exception &error) {
        hostLog_.add(std::string{"error launching ASIO host: "} + error.what());
        hostLog_.finish();
        result_ = bridge::i18n::text(L"AsioHostStartError");
        telemetry_.state = EngineState::Error;
    };
    try {
        child_ = std::make_unique<Child>(helper_, std::move(arguments), config);
        task_ = nextTask;
    } catch (const LaunchError &error) {
        hostLog_.add(std::string{"host_error op="} + host::errorOperationName(error.operation) +
                     " code=" + std::to_string(error.code));
        failed(error);
    } catch (const std::exception &error) {
        failed(error);
    }
}

void DeviceController::inspect(const AsioDriver &driver) {
    pairs_.clear();
    launch({L"inspect", driver.clsid}, DeviceTask::Inspect);
}

bool DeviceController::canOpenPanel() const noexcept {
    // The first engine update arrives after the ASIO driver has been initialized.
    return !panelPending_ && (task_ == DeviceTask::Idle ||
                             (task_ == DeviceTask::Streaming && telemetry_.state != EngineState::Reopening));
}

void DeviceController::panel(const AsioDriver &driver, std::uintptr_t window) {
    if (!canOpenPanel()) {
        return;
    }
    if (task_ == DeviceTask::Streaming) {
        panelIssue_.clear();
        panelPending_ = child_->openPanel();
        if (!panelPending_) {
            panelIssue_ = bridge::i18n::text(L"AsioPanelError");
        }
    } else if (task_ == DeviceTask::Idle) {
        launch({L"panel", driver.clsid, std::to_wstring(window)}, DeviceTask::Panel);
    }
}

void DeviceController::start(const DeviceRoute &route, const std::filesystem::path &xtPath, const wchar_t *source,
                             FifoConfig config, bool muteOutput, std::uintptr_t window) {
    if (!closeOfflineEditor()) {
        result_ = editorIssue_;
        return;
    }
    telemetry_ = {};
    telemetry_.state = EngineState::Reopening;
    telemetry_.status = bridge::i18n::text(L"EngineOpening");
    backend_ = route.backend;
    statusDetails_.clear();
    formatWarningDetails_.clear();
    inputFormatIssue_.clear();
    clockIssue_.clear();
    const wchar_t *hostSource = source;
    if (backend_ == InputBackend::Vac) {
        hostSource = muteOutput ? L"--vac-fixture" : L"--vac";
    }
    launch({muteOutput ? L"muted" : L"play", route.driverClsid, std::to_wstring(route.firstChannel),
            route.captureId, hostSource, xtPath.wstring(), std::to_wstring(window)},
           DeviceTask::Streaming, config);
}

void DeviceController::calibrate(const DeviceRoute &route, const std::filesystem::path &xtPath, std::uintptr_t window) {
    telemetry_ = {};
    telemetry_.state = EngineState::Reopening;
    telemetry_.status = bridge::i18n::text(L"VacCalibrationPreparing");
    backend_ = InputBackend::Vac;
    statusDetails_.clear();
    formatWarningDetails_.clear();
    inputFormatIssue_.clear();
    clockIssue_.clear();
    launch({L"calibrate-vac", route.driverClsid, std::to_wstring(route.firstChannel), route.captureId, L"--vac",
            xtPath.wstring(), std::to_wstring(window)}, DeviceTask::Calibrating, FifoConfig{1000, 500});
}

void DeviceController::stop() noexcept {
    closeOfflineEditor();
    if (editorChannel_) {
        InterlockedExchange(&(*editorChannel_)->selected, 0);
    }
    if (task_ == DeviceTask::Streaming || task_ == DeviceTask::Calibrating) {
        task_ = DeviceTask::Stopping;
        child_->stop();
    }
}

void DeviceController::configure(FifoConfig config) noexcept {
    if (task_ == DeviceTask::Streaming) {
        child_->configure(config);
    }
}

void DeviceController::setGlobalBypass(bool bypass) noexcept {
    if (task_ == DeviceTask::Streaming || task_ == DeviceTask::Stopping) {
        child_->setGlobalBypass(bypass);
    }
}

std::wstring_view DeviceController::statusMessage() const noexcept {
    if (!clockIssue_.empty()) {
        return clockIssue_;
    }
    if (!inputFormatIssue_.empty()) {
        return inputFormatIssue_;
    }
    if (telemetry_.state == EngineState::UnsupportedRate || telemetry_.state == EngineState::FifoTooSmall) {
        return telemetry_.status;
    }
    return showsVacFormatWarning() ? bridge::i18n::text(L"VacFormatWarningTitle") : std::wstring_view{};
}

bool DeviceController::showsVacFormatWarning() const noexcept {
    return clockIssue_.empty() && telemetry_.state != EngineState::UnsupportedRate &&
           inputFormatIssue_.empty() && !formatWarningDetails_.empty();
}

std::wstring_view DeviceController::negotiatedFormat() const noexcept {
    return task_ == DeviceTask::Streaming && telemetry_.state == EngineState::Running
               ? std::wstring_view{negotiatedFormat_} : std::wstring_view{};
}

std::wstring_view DeviceController::statusDetails() const noexcept {
    if (!clockIssue_.empty() || !inputFormatIssue_.empty()) {
        return {};
    }
    return (telemetry_.state == EngineState::UnsupportedRate || telemetry_.state == EngineState::FifoTooSmall) ? statusDetails_ : formatWarningDetails_;
}

void DeviceController::parse(const std::string &line) {
    if (line.starts_with("error ")) {
        result_ = hostErrorText(task_, std::string_view(line).substr(6));
    } else if (line.starts_with("vst3 editor-channel Local\\DspAsioBridge-") && task_ == DeviceTask::Streaming) {
        const auto name = std::string_view(line).substr(std::string_view("vst3 editor-channel ").size());
        try {
            editorChannelName_.assign(name.begin(), name.end());
            editorChannel_ = std::make_unique<vst3::EditorChannel>(editorChannelName_);
        } catch (const std::exception &) {
            editorChannelName_.clear();
            editorIssue_ = bridge::i18n::text(L"Vst3EditorConnectError");
        }
    } else if (line.starts_with("panel ")) {
        panelPending_ = false;
        if (line == "panel unavailable") {
            panelIssue_ = bridge::i18n::text(L"AsioPanelUnavailable");
        } else if (line.starts_with("panel error ")) {
            panelIssue_ = bridge::i18n::text(L"AsioPanelError");
        }
    } else if (line.starts_with("pair ") && task_ == DeviceTask::Inspect) {
        std::istringstream input(line.substr(5));
        int channel{};
        if (input >> channel) {
            pairs_.push_back(channel);
        }
    } else if (task_ == DeviceTask::Inspect && line == "inspect no-stereo") {
        result_ = bridge::i18n::text(L"AsioStereoUnavailable");
    } else if (task_ == DeviceTask::Inspect && line == "inspect channel-error") {
        result_ = bridge::i18n::text(L"AsioFormatsError");
    } else if (task_ == DeviceTask::Inspect && line == "inspect unsupported-format") {
        result_ = bridge::i18n::text(L"AsioStereoFormatUnavailable");
    } else if (task_ == DeviceTask::Streaming && line.starts_with("hifi unsupported_input_format ")) {
        inputFormatIssue_ = bridge::i18n::text(L"HiFiUnsupportedInputFormat");
    } else if (task_ == DeviceTask::Streaming && line == "hifi input_format_match") {
        inputFormatIssue_.clear();
    } else if (task_ == DeviceTask::Streaming && line.starts_with("asio stream_format ")) {
        std::istringstream input(line.substr(std::string_view("asio stream_format ").size()));
        unsigned rate{}, container{}, valid{}, leftChannel{}, rightChannel{};
        std::string leftType, rightType;
        negotiatedFormat_.clear();
        if (input >> rate >> container >> valid >> leftType >> rightType >> leftChannel >> rightChannel) {
            const auto widen = [](const std::string &type) { std::wstring text; for (unsigned char ch : type) { text.push_back(static_cast<wchar_t>(ch)); } return text; };
            const auto backend = backend_ == InputBackend::Vac ? L"VAC" : L"Hi-Fi Cable";
            const auto left = std::to_wstring(leftChannel) + L": " + widen(leftType);
            const auto right = std::to_wstring(rightChannel) + L": " + widen(rightType);
            negotiatedFormat_ = std::wstring(backend) + L" · " + formatKilohertz(rate) +
                bridge::i18n::text(L"KilohertzUnit") + L" · " + std::to_wstring(valid) +
                bridge::i18n::text(L"NegotiatedValidBits") + std::to_wstring(container) +
                bridge::i18n::text(L"NegotiatedContainerBits") + L"\nASIO · " + left + L" · " + right;
        }
    } else if (task_ == DeviceTask::Streaming &&
               (line.starts_with("vac fifo_startup_failed ") || line.starts_with("hifi fifo_startup_failed "))) {
        telemetry_ = {};
        telemetry_.state = EngineState::FifoTooSmall;
        telemetry_.status = bridge::i18n::text(L"FifoTooSmall");
        statusDetails_ = bridge::i18n::text(L"FifoIncreaseCapacity");
        formatWarningDetails_.clear();
    } else if (task_ == DeviceTask::Streaming && line.starts_with("vac unsupported_input_format ")) {
        inputFormatIssue_ = bridge::i18n::text(L"VacUnsupportedInputFormat");
        formatWarningDetails_.clear();
    } else if (task_ == DeviceTask::Streaming && line.starts_with("vac multiple_playback_streams ")) {
        inputFormatIssue_ = bridge::i18n::text(L"VacMultiplePlaybackStreams");
        formatWarningDetails_.clear();
    } else if (task_ == DeviceTask::Streaming && line.starts_with("vac format_warning ")) {
        std::istringstream input(line.substr(std::string_view("vac format_warning ").size()));
        unsigned currentRate{}, currentBits{}, currentChannels{}, streamRate{}, streamBits{};
        if (input >> currentRate >> currentBits >> currentChannels >> streamRate >> streamBits) {
            inputFormatIssue_.clear();
            unsigned currentValid = currentBits, streamValid = streamBits;
            input >> currentValid >> streamValid;
            const auto describe = [](unsigned rate, unsigned bits, unsigned valid, unsigned channels) {
                const auto depth = valid && valid != bits ? std::to_wstring(valid) + L"/" + std::to_wstring(bits)
                                                          : std::to_wstring(bits);
                return std::to_wstring(rate) + bridge::i18n::text(L"HertzFormat") + depth + bridge::i18n::text(L"BitsFormat") +
                       std::to_wstring(channels) + bridge::i18n::text(L"ChannelsFormat");
            };
            const auto current = currentRate ? describe(currentRate, currentBits, currentValid, currentChannels)
                                             : bridge::i18n::text(L"FormatUndefined");
            const auto agreed = describe(streamRate, streamBits, streamValid, 2);
            formatWarningDetails_ = bridge::i18n::text(L"VacCurrentFormat") + current + bridge::i18n::text(L"VacPlaybackFormat") + agreed +
                                    bridge::i18n::text(L"VacWaitingForFormatMatch");
        }
    } else if (task_ == DeviceTask::Streaming && (line.starts_with("vac formats_match ") || line.starts_with("vac waiting ") ||
                                                  line.starts_with("vac blocked "))) {
        formatWarningDetails_.clear();
        inputFormatIssue_.clear();
    } else if (line.starts_with("vac clock_error ")) {
        if (task_ == DeviceTask::Stopping) {
            result_ = bridge::i18n::text(L"VacCorrectionRestoreError");
        } else {
            clockIssue_ = bridge::i18n::text(L"VacCorrectionError");
        }
    } else if (line.starts_with("vac clock_applied ")) {
        clockIssue_.clear();
    } else if (line.starts_with("vac calibration_phase ") && task_ == DeviceTask::Calibrating) {
        std::istringstream input(line.substr(std::string_view("vac calibration_phase ").size()));
        unsigned phase{}, rate{};
        if (input >> phase >> rate) {
            const auto frequency = rate == 44100 ? bridge::i18n::text(L"CalibrationRate441") : bridge::i18n::text(L"CalibrationRate48");
            telemetry_.status = std::wstring(frequency) + bridge::i18n::text(L"CalibrationPhase") + std::to_wstring(phase) + bridge::i18n::text(L"CalibrationPhaseOfFour");
        }
    } else if (line.starts_with("vac calibration_saved ")) {
        result_ = bridge::i18n::text(L"VacCorrectionsSaved");
    } else if (line == "vac calibration_cancelled") {
        result_ = bridge::i18n::text(L"VacCalibrationCancelled");
    } else if (line.starts_with("engine ") && (task_ == DeviceTask::Streaming || task_ == DeviceTask::Calibrating)) {
        std::istringstream input(line.substr(7));
        std::string state;
        input >> state;
        const bool calibrating = task_ == DeviceTask::Calibrating;
        const bool wasUnsupported = telemetry_.state == EngineState::UnsupportedRate;
        if (state == "waiting") {
            // Closing the failed segment also emits waiting; keep the actionable status until the next attempt.
            if (telemetry_.state == EngineState::FifoTooSmall) {
                return;
            }
            negotiatedFormat_.clear();
            auto progress = std::move(telemetry_.status);
            telemetry_ = {};
            statusDetails_.clear();
            formatWarningDetails_.clear();
            telemetry_.status = calibrating ? (wasUnsupported ? std::wstring{} : std::move(progress)) :
                backend_ == InputBackend::Vac ? bridge::i18n::text(L"WaitingForVac") : bridge::i18n::text(L"WaitingForHiFi");
        } else if (state == "asio_no_clock") {
            telemetry_ = {};
            telemetry_.state = EngineState::AsioNoClock;
            statusDetails_.clear();
            formatWarningDetails_.clear();
        } else if (state == "unsupported_rate") {
            StreamFormat format;
            std::uint32_t maximum{};
            std::string csv;
            if (input >> format.sampleRate >> format.containerBits >> maximum >> csv &&
                format.sampleRate && format.containerBits) {
                telemetry_ = {};
                telemetry_.state = EngineState::UnsupportedRate;
                telemetry_.format = format;
                const auto frequency = formatKilohertz(format.sampleRate) + bridge::i18n::text(L"KilohertzUnit");
                telemetry_.status = bridge::i18n::text(L"AsioUnsupportedRate") + frequency;
                statusDetails_ = bridge::i18n::text(L"InputRateDetails") + frequency + L" · " + std::to_wstring(format.containerBits) + bridge::i18n::text(L"BitDepthLine");
                if (const auto supported = formatSupportedRates(csv); !supported.empty()) {
                    statusDetails_ += bridge::i18n::text(L"AsioRatesDetails") + supported + bridge::i18n::text(L"KilohertzUnit") + L"\n";
                }
                statusDetails_ += bridge::i18n::text(L"ResumeOnRateChange");
            }
        } else if (state == "running" || state == "buffering") {
            statusDetails_.clear();
            input >> telemetry_.format.sampleRate >> telemetry_.format.containerBits >>
                telemetry_.format.asioBufferFrames >> telemetry_.format.capturePacketFrames >>
                telemetry_.capacityFrames >> telemetry_.preFillFrames >> telemetry_.currentFrames >>
                telemetry_.minFillFrames >> telemetry_.maxFillFrames >> telemetry_.underruns >> telemetry_.overruns;
            telemetry_.state = state == "running" ? EngineState::Running : EngineState::Buffering;
            double drift{};
            telemetry_.driftPpm = state == "running" && (input >> drift) && std::isfinite(drift)
                                     ? std::optional{drift} : std::nullopt;
            telemetry_.fillPercent = telemetry_.capacityFrames
                                         ? 100.0 * static_cast<double>(telemetry_.currentFrames) / telemetry_.capacityFrames
                                         : 0.0;
            if (!calibrating || wasUnsupported) {
                telemetry_.status = state == "buffering" ? bridge::i18n::text(L"FifoFilling") : L"";
            }
        }
    }
}

bool DeviceController::poll() {
    const bool editorChanged = pollEditor();
    if (!hasHost()) {
        hostLog_.publish();
        return editorChanged;
    }
    const bool finished = child_->finished();
    const auto lines = child_->read();
    for (const auto &line : lines) {
        hostLog_.add(line);
        parse(line);
    }
    if (finished) {
        const auto code = child_->exitCode();
        if (code != 0) {
            hostLog_.add("error host exit " + std::to_string(code));
            if (result_.empty()) {
                result_ = hostErrorText(task_);
            }
        }
        if (task_ == DeviceTask::Streaming || task_ == DeviceTask::Calibrating || task_ == DeviceTask::Stopping) {
            statusDetails_.clear();
            formatWarningDetails_.clear();
            inputFormatIssue_.clear();
            clockIssue_.clear();
            telemetry_ = {};
            telemetry_.state = code == 0 ? EngineState::Idle : EngineState::Error;
        }
        child_.reset();
        closeOfflineEditor();
        editorChannel_.reset();
        editorChannelName_.clear();
        panelPending_ = false;
        task_ = DeviceTask::Idle;
    }
    if (finished) {
        hostLog_.finish();
    } else {
        hostLog_.publish();
    }
    return editorChanged || finished || !lines.empty();
}
} // namespace bridge::ui
