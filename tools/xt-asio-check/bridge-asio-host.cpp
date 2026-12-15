#include "../../src/common/utf8_text.h"
// SPDX-License-Identifier: GPL-3.0-only
#include "cable_audio.h"
#include "fifo-drift.h"
#include "fifo-output.h"
#include "format_capture.h"
#include "host-control.h"
#include "host-diagnostics.h"
#include "pcm_fixture.h"
#include "output-target.h"
#include "test-target.h"
#include "vst3_chain.h"
#include "vac_audio.h"
#include "vac-check.h"

#ifdef BRIDGE_WITH_VST3_EDITOR
#include "../../src/vst3-editor/editor_channel.h"
#include "../../src/vst3-editor/gui_probe.h"
#include "../../src/vst3-editor/protocol.h"
#endif

#include <avrt.h>

#include <algorithm>
#include <ranges>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <semaphore>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using bridge::asio::check;
using bridge::wasapi::ComPtr;
using bridge::wasapi::Failure;
namespace vst3 = bridge::vst3;

bridge::host::ErrorOperation errorOperation(std::string_view operation) noexcept {
    using enum bridge::host::ErrorOperation;
    if (operation == "Load x64 EqualizerAPOAsio.dll") {
        return LoadXt;
    }
    if (operation.starts_with("Create XT")) {
        return CreateXt;
    }
    if (operation == "Read ASIO CLSID" || operation == "Open ASIO driver") {
        return AsioDriver;
    }
    if (operation.starts_with("Initialize") && operation.ends_with("apartment")) {
        return Com;
    }
    if (operation == "Map ASIO session controls") {
        return SessionControls;
    }
    if (operation == "Create ASIO dispatch event") {
        return System;
    }
    if (operation.starts_with("Wait")) {
        return Wait;
    }
    return AudioCapture;
}

void reportHostError(bridge::host::ErrorOperation operation, unsigned long code) noexcept {
    std::printf("host_error op=%s code=0x%08lX\n", bridge::host::errorOperationName(operation), code);
}

struct Module {
    HMODULE handle{};
    ~Module() {
        if (handle) {
            FreeLibrary(handle);
        }
    }
};

struct Unmap {
    void operator()(void *mapping) const noexcept { UnmapViewOfFile(mapping); }
};

struct GeneratedConfig {
    std::filesystem::path path;
    ~GeneratedConfig() { DeleteFileW(path.c_str()); }
};

std::wstring sessionName() {
    return L"DspAsioBridge-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
}

ComPtr<IASIO> createDriver(const wchar_t *id) {
    CLSID clsid{};
    bridge::wasapi::check(CLSIDFromString(id, &clsid), "Read ASIO CLSID");
    ComPtr<IASIO> driver;
    bridge::wasapi::check(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid,
                                          reinterpret_cast<void **>(driver.GetAddressOf())),
                         "Open ASIO driver");
    return driver;
}

void initDriver(IASIO &driver, HWND window) {
    if (driver.init(window ? window : GetDesktopWindow()) != ASIOTrue) {
        throw std::runtime_error("Cannot initialize the ASIO driver. Check whether another host is using it.");
    }
}

ComPtr<IASIO> createXt(Module &module, const std::filesystem::path &path, IASIO &target,
                      const wchar_t *driverId, const vst3::XtLaunch &launch) {
    module.handle = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                                                LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module.handle) {
        throw Failure{"Load x64 EqualizerAPOAsio.dll", HRESULT_FROM_WIN32(GetLastError())};
    }
    using CreateWrapper = HRESULT(__stdcall *)(IASIO *, const wchar_t *, const wchar_t *, const wchar_t *, IASIO **);
    const auto create = std::bit_cast<CreateWrapper>(GetProcAddress(module.handle, "EapoAsioCreateWrapper"));
    if (!create) {
        throw Failure{"Create XT wrapper: factory lookup", HRESULT_FROM_WIN32(GetLastError())};
    }
    ComPtr<IASIO> wrapper;
    bridge::wasapi::check(create(&target, driverId, launch.optionText(), launch.processor, wrapper.GetAddressOf()),
                         "Create XT wrapper");
    if (!wrapper) {
        throw std::runtime_error("XT did not return a wrapper");
    }
    initDriver(*wrapper.Get(), nullptr);
    return wrapper;
}

void showDriverPanel(IASIO &driver) {
    const auto result = driver.controlPanel();
    if (result == ASE_OK || result == ASE_SUCCESS) {
        std::puts("panel ok");
    } else if (result == ASE_NotPresent) {
        std::puts("panel unavailable");
    } else {
        std::printf("panel error %ld\n", result);
    }
    std::fflush(stdout);
}

int temporaryDriver(const wchar_t *id, bool panel, HWND window) {
    auto driver = createDriver(id);
    initDriver(*driver.Get(), window);
    if (panel) {
        showDriverPanel(*driver.Get());
        return 0;
    }
    long inputs{}, outputs{};
    check(driver->getChannels(&inputs, &outputs), "Query ASIO channels");
    std::printf("outputs %ld\n", outputs);
    if (outputs < 2) {
        std::puts("inspect no-stereo");
        return 0;
    }
    bool queryFailed = false;
    const auto supported = [&](long channel) {
        ASIOChannelInfo info{};
        info.channel = channel;
        const auto result = driver->getChannelInfo(&info);
        std::printf("output %ld status=%ld type=%ld\n", channel, result, info.type);
        queryFailed |= result != ASE_OK;
        return result == ASE_OK && bridge::asio::nativeSampleBytes(info.type) != 0;
    };
    bool foundPair = false;
    for (long first = 0; first < outputs - 1; first += 2) {
        const auto leftSupported = supported(first);
        const auto rightSupported = supported(first + 1);
        if (leftSupported && rightSupported) {
            std::printf("pair %ld\n", first);
            foundPair = true;
        }
    }
    if (!foundPair) {
        std::puts(queryFailed ? "inspect channel-error" : "inspect unsupported-format");
    }
    return 0;
}

class CaptureScheduling {
  public:
    CaptureScheduling() noexcept : registration_([] {
        DWORD taskIndex{};
        return AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    }()) {
        if (registration_) {
            std::puts("capture_mmcss registered Pro Audio");
        } else {
            std::printf("capture_mmcss unavailable %lu\n", GetLastError());
        }
        std::fflush(stdout);
    }

    ~CaptureScheduling() {
        if (registration_) {
            if (AvRevertMmThreadCharacteristics(registration_)) {
                std::puts("capture_mmcss reverted");
            } else {
                std::printf("capture_mmcss revert_failed %lu\n", GetLastError());
            }
            std::fflush(stdout);
        }
    }

    CaptureScheduling(const CaptureScheduling &) = delete;
    CaptureScheduling &operator=(const CaptureScheduling &) = delete;

  private:
    const HANDLE registration_;
};

// The host STA owns the driver and the wrapper. Capture keeps producing FIFO frames
// while the driver is inside a modal control panel on the STA.
class AsioOwner {
  public:
    AsioOwner() : work_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!work_) {
            throw Failure{"Create ASIO dispatch event", HRESULT_FROM_WIN32(GetLastError())};
        }
    }

    void invoke(std::function<void()> action) {
        pending_ = std::move(action);
        SetEvent(work_.get());
        done_.acquire();
        if (failure_) {
            std::rethrow_exception(std::exchange(failure_, nullptr));
        }
    }

    void wake() noexcept { SetEvent(work_.get()); }

    template <typename Capture, typename OpenPanel>
    void run(HANDLE stop, HANDLE panel, Capture capture, OpenPanel openPanel,
             std::function<void()> update = {}, std::function<void()> telemetry = {}) {
        std::exception_ptr updateFailure;
        const auto handleWork = [&] {
            if (update) {
                if (!updateFailure) {
                    try {
                        update();
                    } catch (...) {
                        updateFailure = std::current_exception();
                        SetEvent(stop);
                    }
                }
            } else {
                dispatch();
            }
        };
        std::packaged_task<void()> task(std::move(capture));
        auto completion = task.get_future();
        std::thread producer(std::move(task));
        const std::array<HANDLE, 3> handles{producer.native_handle(), work_.get(), panel};
        auto nextTelemetry = std::chrono::steady_clock::now() + bridge::host::telemetryInterval;
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            if (telemetry && now >= nextTelemetry) {
                telemetry();
                nextTelemetry = now + bridge::host::telemetryInterval;
            }
            const auto timeout = telemetry
                ? static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(nextTelemetry - now).count())
                : INFINITE;
            const DWORD result = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(handles.size()), handles.data(),
                                                             timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_OBJECT_0) {
                break;
            }
            if (result == WAIT_OBJECT_0 + 1) {
                handleWork();
            } else if (result == WAIT_OBJECT_0 + 2) {
                if (WaitForSingleObject(stop, 0) != WAIT_OBJECT_0) {
                    openPanel();
                }
            } else if (result == WAIT_OBJECT_0 + handles.size()) {
                MSG message{};
                if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    if (message.message == WM_QUIT) {
                        SetEvent(stop);
                    } else {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                }
            } else if (result != WAIT_TIMEOUT) {
                const auto waitError = GetLastError();
                // Let the capture thread release its stream on the STA before joining.
                SetEvent(stop);
                const std::array<HANDLE, 2> shutdown{handles[0], handles[1]};
                while (WaitForMultipleObjects(static_cast<DWORD>(shutdown.size()), shutdown.data(), FALSE, INFINITE) ==
                       WAIT_OBJECT_0 + 1) {
                    handleWork();
                }
                producer.join();
                throw Failure{"Wait for ASIO host commands", HRESULT_FROM_WIN32(waitError)};
            }
        }
        producer.join();
        if (updateFailure) {
            std::rethrow_exception(updateFailure);
        }
        completion.get();
    }

  private:
    void dispatch() noexcept {
        try {
            pending_();
        } catch (...) {
            failure_ = std::current_exception();
        }
        pending_ = nullptr;
        done_.release();
    }

    std::unique_ptr<void, bridge::wasapi::EventCloser> work_;
    std::function<void()> pending_;
    std::exception_ptr failure_;
    std::binary_semaphore done_{0};
};

class LiveCapture final : public bridge::capture::Sink {
  public:
    LiveCapture(IASIO &wrapper, IASIO &native, bridge::asio::PcmAudit &audit, bridge::host::Control &control,
                bridge::asio::BypassOutput *bypass = nullptr, AsioOwner *owner = nullptr,
                bridge::asio::OutputTarget *target = nullptr, bool measureSilence = false,
                const bridge::asio::SupportedRates &rates = {})
        : wrapper_(wrapper), native_(native), audit_(audit), control_(control), bypass_(bypass), owner_(owner),
          target_(target), measureSilence_(measureSilence), rates_(rates) {}

    void ready() override { emit("waiting"); }
    std::chrono::milliseconds finalCaptureTime() const noexcept override { return {}; }

    void begin(const bridge::capture::Format &format) override {
        // The capture observer opens formats whose valid bits equal the container width.
        const auto sampleBytes = bridge::pcm::sampleBytesFor(format.bits, format.bits);
        if (format.channels != 2 || !sampleBytes) {
            throw std::runtime_error("Unsupported capture PCM format");
        }
        sampleBytes_ = *sampleBytes;
        format_ = format;
        onOwner([this] { prepare(); });
    }

    void packet(const BYTE *data, UINT32 frames, DWORD flags, std::optional<UINT64> position = {}) override {
        if (unsupportedRate_) {
            return;
        }
        if (clockRetryAt_ != Clock::time_point{}) {
            if (Clock::now() < clockRetryAt_) {
                return;
            }
            onOwner([this] { prepare(); });
            if (clockRetryAt_ != Clock::time_point{} || unsupportedRate_) {
                return;
            }
        }
        if (readSettings() != settings_) {
            end();
            onOwner([this] { prepare(); });
            if (unsupportedRate_ || clockRetryAt_ != Clock::time_point{}) {
                return;
            }
        }
        packetFrames_ = frames;
        if (measureSilence_) {
            measurement_.packet(data, frames, flags, 2 * static_cast<unsigned>(sampleBytes_));
        }
        discontinuities_ += (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
        fifo_->write(data, frames, sampleBytes_);
        if (!started_ && fifo_->fill() >= prefill_) {
            onOwner([this] {
                output_->start();
                ASIOSampleRate actual{};
                check(native_.getSampleRate(&actual), "Read native ASIO rate");
                if (actual != format_.rate) {
                    throw std::runtime_error("The native ASIO sample rate differs from the capture format");
                }
                if (target_) {
                    target_->reportStreamFormat(format_.rate, format_.bits, format_.bits);
                }
            });
            started_ = true;
            nextReport_ = {};
        }
        const auto now = Clock::now();
        if (target_ && started_) {
            const auto stats = fifo_->stats();
            const auto playback = target_->playbackFrames();
            const bool devicePosition = position && *position != 0;
            const bool discontinuity = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0 ||
                                       driftUnderruns_ != stats.underruns || driftOverruns_ != stats.overruns;
            if (discontinuity || devicePosition != driftDevicePosition_) {
                drift_.reset();
            }
            driftUnderruns_ = stats.underruns;
            driftOverruns_ = stats.overruns;
            driftDevicePosition_ = devicePosition;
            if (playback && !discontinuity) {
                const auto capture = devicePosition ? *position + frames : stats.written;
                drift_.sample(now, stats.written - stats.read, capture, playback);
            }
        }
        if (now >= nextReport_) {
            report();
            nextReport_ = now + bridge::host::telemetryInterval;
        }
    }

    void end() noexcept override {
        // The sink calls end only after the producer has stopped writing this FIFO.
        onOwner([this] { closeSegment(); });
    }

    bool verifiedCallbacks(unsigned count) const noexcept {
        const auto stats = fifo_->stats();
        return output_->callbacks() == count && stats.underruns == 0 && stats.overruns == 0 && discontinuities_ == 0;
    }

  private:
    using Clock = std::chrono::steady_clock;

    template <typename Action> void onOwner(Action action) {
        if (owner_) {
            owner_->invoke(std::move(action));
        } else {
            action();
        }
    }

    void closeSegment() noexcept {
        if (!fifo_ && !unsupportedRate_) {
            return;
        }
        const bool closed = !output_ || output_->close();
        if (target_) {
            target_->reportCallbacks(true);
        }
        const auto callbacks = output_ ? output_->callbacks() : 0;
        const auto stats = fifo_ ? fifo_->stats() : bridge::pcm::FifoStats{};
        std::printf("segment %lu %lu %llu %llu %llu %llu %llu %u %d\n", format_.rate, format_.bits,
                    static_cast<unsigned long long>(callbacks),
                    static_cast<unsigned long long>(callbacks ? audit_.nativeCheckedBytes() : 0),
                    static_cast<unsigned long long>(callbacks ? audit_.nativeNonzeroBytes() : 0),
                    static_cast<unsigned long long>(stats.underruns), static_cast<unsigned long long>(stats.overruns),
                    fifo_ ? discontinuities_ : 0, closed);
        if (fifo_ && measureSilence_) {
            measurement_.report();
        }
        if (fifo_ && bypass_) {
            std::printf("bypass %lu %llu %llu\n", format_.rate,
                        static_cast<unsigned long long>(audit_.processedBlocks()),
                        static_cast<unsigned long long>(audit_.bypassedBlocks()));
        }
        output_.reset();
        fifo_.reset();
        started_ = false;
        unsupportedRate_ = false;
        clockRetryAt_ = {};
        emit("waiting");
    }

    LONG readSettings() const noexcept { return InterlockedCompareExchange(&control_.fifoSettings, 0, 0); }

    void prepare() {
        settings_ = readSettings();
        const auto capacityMs = static_cast<unsigned>(settings_) >> 16;
        const auto prefillMs = static_cast<unsigned>(settings_) & 0xffff;
        if (capacityMs < 20 || capacityMs > 1000 || prefillMs < 5 || prefillMs > capacityMs - 15) {
            throw std::runtime_error("Invalid FIFO configuration");
        }
        try {
            bridge::asio::FifoOutput::prepareRate(wrapper_, native_, format_.rate, rates_);
        } catch (const bridge::asio::AsioClockUnavailable &error) {
            if (clockRetryAt_ == Clock::time_point{}) {
                std::printf("hifi asio_clock_unavailable rate=%lu operation=%s result=%ld\n",
                            format_.rate, error.what(), static_cast<long>(ASE_NoClock));
                emit("asio_no_clock");
            }
            clockRetryAt_ = Clock::now() + bridge::asio::asioClockRetryInterval;
            return;
        } catch (const bridge::asio::UnsupportedSampleRateError &error) {
            clockRetryAt_ = {};
            unsupportedRate_ = true;
            std::printf("hifi asio_unsupported_rate rate=%lu %s\n", error.rate, error.what());
            bridge::asio::reportUnsupportedRate(error.rate, format_.bits, rates_);
            return;
        }
        clockRetryAt_ = {};
        capacity_ = (size_t(format_.rate) * capacityMs + 999) / 1000;
        prefill_ = (size_t(format_.rate) * prefillMs + 999) / 1000;
        fifo_.emplace(capacity_);
        output_.emplace(wrapper_, *fifo_, true, &audit_, bypass_);
        period_ = output_->prepare();
        // A short requested prefill must still supply a complete first callback.
        prefill_ = (std::max)(prefill_, period_);
        if (capacity_ < prefill_ || capacity_ - prefill_ < period_) {
            throw std::runtime_error("FIFO cannot hold the prefill and one ASIO period");
        }
        packetFrames_ = 0;
        discontinuities_ = 0;
        measurement_ = {};
        drift_.reset();
        driftUnderruns_ = driftOverruns_ = 0;
        driftDevicePosition_ = false;
        nextReport_ = {};
        report();
    }

    static void emit(const char *state) {
        std::printf("engine %s\n", state);
        std::fflush(stdout);
    }

    void report() const {
        const auto stats = fifo_->stats();
        const bool processing = started_ && output_->callbacks() != 0;
        char driftText[32] = "-";
        if (const auto ppm = drift_.ppm(format_.rate); processing && ppm) {
            std::snprintf(driftText, sizeof(driftText), "%.1f", *ppm);
        }
        char stamp[48]{};
        if (processing) {
            std::snprintf(stamp, sizeof(stamp), " ns=%lld", bridge::asio::monotonicNanoseconds());
        }
        std::printf("engine %s %lu %lu %zu %u %zu %zu %llu %llu %llu %llu %llu %s%s\n",
                    processing ? "running" : "buffering", format_.rate, format_.bits, period_, packetFrames_,
                    capacity_, prefill_, static_cast<unsigned long long>(stats.written - stats.read),
                    static_cast<unsigned long long>(stats.minFill), static_cast<unsigned long long>(stats.maxFill),
                    static_cast<unsigned long long>(stats.underruns),
                    static_cast<unsigned long long>(stats.overruns), driftText, stamp);
        if (bypass_ && processing) {
            std::printf("bypass_progress %lu %llu %llu\n", format_.rate,
                        static_cast<unsigned long long>(audit_.processedBlocks()),
                        static_cast<unsigned long long>(audit_.bypassedBlocks()));
        }
        std::fflush(stdout);
    }

    IASIO &wrapper_;
    IASIO &native_;
    bridge::asio::PcmAudit &audit_;
    bridge::host::Control &control_;
    bridge::asio::BypassOutput *const bypass_;
    AsioOwner *const owner_;
    bridge::asio::OutputTarget *const target_;
    const bool measureSilence_;
    const bridge::asio::SupportedRates rates_;
    bridge::asio::SilenceMeasurement measurement_;
    bridge::capture::Format format_{};
    bridge::pcm::SampleBytes sampleBytes_ = bridge::pcm::SampleBytes::Int16;
    LONG settings_{};
    size_t capacity_{}, prefill_{}, period_{};
    UINT32 packetFrames_{};
    unsigned discontinuities_{};
    bridge::asio::FifoDrift drift_;
    std::uint64_t driftUnderruns_{}, driftOverruns_{};
    bool driftDevicePosition_ = false;
    Clock::time_point nextReport_{};
    bool started_{}, unsupportedRate_{};
    Clock::time_point clockRetryAt_{};
    std::optional<bridge::pcm::StereoFifo> fifo_;
    std::optional<bridge::asio::FifoOutput> output_;
};

int verifyAsioRate(bool useVac, std::wstring_view scenario) {
    using namespace bridge::asio;
    TestTarget native(ASIOSTInt32LSB);
    const bool cachedNoClock = scenario == L"cached_no_clock";
    const bool clockQueryLock = scenario == L"clock_query_lock";
    const bool clockReadLock = scenario == L"clock_read_lock";
    native.hasRateQuery = scenario == L"cached" || scenario == L"fatal" || cachedNoClock || clockQueryLock;
    native.clockLocked = !clockQueryLock;
    native.rateQueryRejection = cachedNoClock ? ASE_NoClock : ASE_InvalidMode;
    native.acceptWithoutChangingRate = scenario == L"mismatch";
    native.rateError = scenario == L"invalid_parameter" ? ASE_InvalidParameter : ASE_InvalidMode;
    const auto rates = querySupportedRates(native);
    requireVac(native.hasRateQuery && native.clockLocked ? rates.csv == "44100,48000,96000" && rates.maximum == 96000 :
                                    rates.csv == "-" && rates.maximum == 0,
               "ASIO rate grid did not match the mock capabilities");
    PcmAudit audit(false, false);
    OutputTarget target(native, audit);
    if (scenario == L"cached") {
        native.acceptUnlistedRate = true;
        requireVac(native.canSampleRate(32000) == ASE_NotPresent, "Expected no capabilities for the unlisted rate");
        FifoOutput::prepareRate(target, native, 32000, rates);
        std::puts("verified_unlisted_asio_rate rate=32000 canSampleRate=ASE_NotPresent");
    }
    if (cachedNoClock) {
        requireVac(rates.rejects(384000) && rates.reply(384000) == ASE_NoClock,
                   "Expected the NoClock capability response to reject only the requested rate");
        try {
            FifoOutput::prepareRate(target, native, 768000, rates);
            throw std::runtime_error("Unlisted NoClock capability did not reject the requested rate");
        } catch (const UnsupportedSampleRateError &) {
            requireVac(native.sampleRateCalls == 0, "An unlisted rate rejection reached setSampleRate");
        }
    }
    bridge::host::Control control{bridge::host::packFifo(45, 5)};
    const bridge::capture::Route route{bridge::capture::Backend::Vac, L"test"};
    const std::unique_ptr<void, bridge::wasapi::EventCloser> stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::unique_ptr<void, bridge::wasapi::EventCloser> panel(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    requireVac(stop && panel, "Could not create test events");
    AsioOwner owner;
    VacOutput vac(target, native, target, audit, nullptr, control, [&] { owner.wake(); }, {}, VacAudit::Off,
                  false, nullptr, rates);
    LiveCapture hifi(target, native, audit, control, nullptr, scenario == L"fatal" ? &owner : nullptr, &target,
                     false, rates);
    const auto begin = [&](DWORD rate, std::uint64_t id) {
        if (useVac) {
            vac.begin(route, id, bridge::wasapi::pcm(rate, 24, 24));
        } else {
            hifi.begin({rate, 2, 24});
        }
    };
    if (scenario == L"fatal") {
        native.bufferError = ASE_HWMalfunction;
        std::function<void()> update;
        if (useVac) {
            update = [&] { vac.dispatch(); };
        }
        owner.run(stop.get(), panel.get(), [&] {
            begin(48000, 1);
            requireVac(WaitForSingleObject(stop.get(), 3000) == WAIT_OBJECT_0, "ASIO owner did not stop capture");
            vac.end();
        }, [] {}, std::move(update));
        throw std::runtime_error("Expected createBuffers to terminate the ASIO host");
    }

    auto &sink = useVac ? static_cast<bridge::capture::Sink &>(vac) : static_cast<bridge::capture::Sink &>(hifi);
    constexpr UINT32 period = 512;
    std::array<Frame, period> block{};
    std::array<BYTE, period * 6> samples{};
    native.startCapture = block;
    const auto send = [&] {
        sink.packet(samples.data(), period, 0, {});
        sink.packetReleased();
    };
    const auto dispatch = [&] {
        if (useVac) {
            vac.dispatch();
        }
    };
    const auto close = [&] {
        sink.end();
        dispatch();
    };
    const auto play = [&](std::uint64_t id) {
        begin(48000, id);
        dispatch();
        send();
        if (useVac) {
            CallbackTiming timing;
            native.tick(1, block, timing);
        }
        requireVac(audit.nativeCheckedBytes() > 2 * period * sizeof(Frame) && !audit.nativeNonzeroBytes(),
                   "Expected muted native callbacks at 48 kHz");
        close();
    };
    if (scenario == L"clock_lock" || clockQueryLock || clockReadLock) {
        native.clockLocked = clockReadLock;
        native.rateReadable = !clockReadLock;
        begin(48000, 1);
        dispatch();
        send();
        requireVac(native.bufferCreations == 0, "The unlocked clock reached createBuffers");
        native.clockLocked = true;
        native.rateReadable = true;
        dispatch();
        send();
        requireVac(native.bufferCreations == 0, "Clock negotiation retried without a delay");
        std::this_thread::sleep_for(asioClockRetryInterval);
        dispatch();
        send();
        if (useVac) {
            CallbackTiming timing;
            native.tick(1, block, timing);
        }
        requireVac(native.bufferCreations == 1 && audit.nativeCheckedBytes() != 0,
                   "The same input segment did not start after ASIO locked");
        close();
        requireVac(!useVac || vac.passed(), "VAC clock recovery left a failed output segment");
        if (clockQueryLock) {
            // The startup query had no usable replies; once the clock is back the driver can reject a rate.
            native.rateQueryRejection = ASE_NoClock;
            const auto previousRateCalls = native.sampleRateCalls;
            try {
                FifoOutput::prepareRate(target, native, 384000, rates);
                throw std::runtime_error("Unusable startup query hid a later rejection");
            } catch (const UnsupportedSampleRateError &) {
                requireVac(native.sampleRateCalls == previousRateCalls,
                           "A rate rejected after clock recovery reached setSampleRate");
            }
        }
        std::printf("verified_asio_clock backend=%s rate=48000 same_segment=1\n", useVac ? "vac" : "hifi");
        return 0;
    }
    play(1);
    const auto rateCallsBeforeRejection = native.sampleRateCalls;
    begin(384000, 2);
    if (useVac) {
        send();
    }
    dispatch();
    InterlockedExchange(&control.fifoSettings, bridge::host::packFifo(50, 5));
    for (int packet = 0; packet < 500; ++packet) {
        send();
    }
    dispatch();
    requireVac(native.bufferCreations == 1, "A rejected segment must not reach createBuffers");
    if (cachedNoClock) {
        std::this_thread::sleep_for(asioClockRetryInterval);
        dispatch();
        send();
        requireVac(native.sampleRateCalls == rateCallsBeforeRejection, "A rejected rate reached setSampleRate");
    }
    close();
    play(3);
    requireVac(native.bufferCreations == 2 && (!useVac || vac.passed()),
               "A supported segment must recover after a rate rejection");
    std::printf("verified_asio_rate backend=%s rate=384000 recovery=48000\n", useVac ? "vac" : "hifi");
    return 0;
}

int verifyCapture(LiveCapture &capture, bridge::asio::TestTarget &target, bridge::asio::PcmAudit &audit,
                  bridge::host::Control *bypassControl = nullptr, bool audible = false) {
    namespace pcm = bridge::pcm;
    constexpr unsigned periodsPerSegment = 3;
    unsigned segment = 0;
    for (const auto &format : pcm::fixture::formats) {
        capture.begin({format.rate, 2, format.bits});
        long minimum{}, maximum{}, period{}, granularity{};
        check(target.getBufferSize(&minimum, &maximum, &period, &granularity), "Read test buffer size");
        const auto frames = static_cast<UINT32>(period) * periodsPerSegment;
        const auto sampleBytes = static_cast<unsigned>(pcm::sampleBytesFor(format.bits, format.bits).value());
        const auto marker = format.bits == 16 ? std::array{0x1234U, 0x8001U, 0x7ffeU}
                                              : std::array{0x123456U, 0x800001U, 0x7ffffeU};
        const auto markerExpected = format.bits == 16 ? std::array{0x12340000U, 0x80010000U, 0x7ffe0000U}
                                                      : std::array{0x12345600U, 0x80000100U, 0x7ffffe00U};
        std::vector<BYTE> packet(static_cast<size_t>(frames) * 2 * sampleBytes);
        std::vector<pcm::StereoFrame> expected(frames);
        auto *destination = packet.data();
        for (UINT32 frame = 0; frame < frames; ++frame) {
            expected[frame] = format.expected(segment, frame);
            for (unsigned channel = 0; channel < 2; ++channel) {
                auto sample = static_cast<std::uint32_t>(format.sample(segment, frame, channel));
                if (frame < marker.size()) {
                    const auto index = (frame + channel) % marker.size();
                    sample = marker[index];
                    expected[frame][channel] = std::bit_cast<std::int32_t>(markerExpected[index]);
                }
                for (unsigned byte = 0; byte < sampleBytes; ++byte) {
                    *destination++ = static_cast<BYTE>(sample >> (8 * byte));
                }
            }
        }
        capture.packet(packet.data(), frames, 0);
        const auto periodFrames = static_cast<size_t>(period);
        auto wet = expected;
        if (bypassControl) {
            for (auto &stereo : wet) {
                stereo[0] /= 2;
                stereo[1] /= 2;
            }
        }
        std::vector<bridge::asio::Frame> deviceBuffer(periodFrames);
        const auto discardedBits = 8 * (sizeof(bridge::asio::Sample) - target.bytes);
        bridge::asio::CallbackTiming timing;
        for (unsigned block = 0; block < periodsPerSegment; ++block) {
            const bool bypass = block == 1;
            if (bypassControl) {
                InterlockedExchange(&bypassControl->globalBypass, bypass ? 1 : 0);
            }
            target.tick(block % 2, deviceBuffer, timing);
            const auto selected =
                std::span{bypass && bypassControl ? expected : wet}.subspan(block * periodFrames, periodFrames);
            if (!std::ranges::equal(deviceBuffer, selected, [&](const auto &actual, const auto &sample) {
                    const auto [left, right] = std::bit_cast<bridge::asio::Frame>(sample);
                    const bridge::asio::Frame expectedDevice{left >> discardedBits, right >> discardedBits};
                    return actual == (audible ? expectedDevice : bridge::asio::Frame{});
                })) {
                throw std::runtime_error("The ASIO device buffer differs from the selected output");
            }
            if (bypassControl) {
                if (audit.finalBlocks() != block + 1 || audit.finalBypass() != bypass ||
                    !std::ranges::equal(audit.finalBlock(), selected)) {
                    throw std::runtime_error("PCM after global Bypass differs from the selected reference");
                }
            }
        }
        const auto checkedPeriods = audible ? 2U : 2U + periodsPerSegment;
        if (!capture.verifiedCallbacks(periodsPerSegment) || !audit.aligned() ||
            audit.nativeCheckedBytes() != checkedPeriods * periodFrames * 2 * target.bytes ||
            !std::ranges::equal(audit.recording(), wet) || audit.nativeNonzeroBytes() != 0) {
            throw std::runtime_error("Captured PCM or isolated device buffers differed from the reference");
        }
        if (bypassControl) {
            std::printf("verified_vst3 rate=%u bits=%u wet_frames=%u selected_wet_frames=%zu selected_dry_frames=%zu "
                        "callbacks=%u mismatches=0 %s native_sample_bytes=%zu\n",
                        format.rate, static_cast<unsigned>(format.bits), frames, periodFrames * 2, periodFrames,
                        periodsPerSegment, audible ? "native_output=matched" : "native_nonzero_bytes=0",
                        target.bytes);
        } else {
            std::printf("verified_pcm rate=%u bits=%u stereo_frames=%u mismatches=0 %s native_sample_bytes=%zu\n",
                        format.rate, static_cast<unsigned>(format.bits), frames,
                        audible ? "native_output=matched" : "native_nonzero_bytes=0", target.bytes);
        }
        capture.end();
        ++segment;
    }
    return 0;
}

int verifyPcm(bridge::asio::OutputMode mode = bridge::asio::OutputMode::Muted,
              ASIOSampleType nativeType = ASIOSTInt32LSB) {
    namespace pcm = bridge::pcm;
    const auto int32 = pcm::sampleBytesFor(32, 32);
    const auto int24In32 = pcm::sampleBytesFor(32, 24);
    constexpr std::array<std::uint8_t, 8> stereo32{0xff, 0xff, 0xff, 0x7f, 0x01, 0x00, 0x00, 0x80};
    constexpr std::array<std::uint8_t, 6> stereo24{0xff, 0xff, 0x7f, 0x00, 0x00, 0x80};
    if (!int32 || !int24In32 || pcm::sampleBytesFor(32, 16)) {
        throw std::runtime_error("Unexpected 32-bit PCM layout negotiation");
    }
    pcm::StereoFifo fifo(2);
    fifo.write(stereo32.data(), 1, *int32);
    fifo.write(stereo32.data(), 1, *int24In32);
    std::array<std::int32_t, 2> left{}, right{};
    fifo.read(left.data(), right.data(), left.size());
    if (left[0] != INT32_MAX || right[0] != INT32_MIN + 1 ||
        left[1] != pcm::expand(stereo24.data(), pcm::SampleBytes::PackedInt24) ||
        right[1] != pcm::expand(stereo24.data() + 3, pcm::SampleBytes::PackedInt24)) {
        throw std::runtime_error("32-bit PCM FIFO conversion differs from the reference");
    }
    constexpr std::array<std::uint8_t, 4> unsignedPcm{0, 127, 128, 255};
    constexpr std::array<std::int32_t, 4> expanded{INT32_MIN, -16777216, 0, 2130706432};
    const auto unsignedLayout = pcm::sampleBytesFor(8, 8);
    if (!unsignedLayout || !std::ranges::equal(unsignedPcm, expanded, [&](auto sample, auto expected) {
            return pcm::expand(&sample, *unsignedLayout) == expected;
        })) {
        throw std::runtime_error("Unsigned 8-bit PCM conversion differs from the reference");
    }
    bridge::asio::TestTarget target(nativeType);
    bridge::asio::PcmAudit audit(false, true);
    ComPtr<IASIO> output;
    output.Attach(new bridge::asio::OutputTarget(target, audit, 0, nullptr, mode));
    bridge::host::Control control{bridge::host::packFifo(100, 30)};
    LiveCapture capture(*output.Get(), target, audit, control);
    return verifyCapture(capture, target, audit, nullptr, mode == bridge::asio::OutputMode::Audible);
}

int verifyDrift() {
    using bridge::asio::FifoDrift;
    constexpr unsigned rate = 48'000;
    const auto start = FifoDrift::Clock::time_point{};
    for (const int slope : {-2, 0, 2, 20}) {
        FifoDrift meter;
        for (int tick = 0; tick <= 450; ++tick) {
            const auto expectedFrames = 10'000 + rate / 10 * static_cast<unsigned>(tick);
            const auto fill = static_cast<std::uint64_t>(3000 + slope * tick / 10 + 10 * (tick % 10));
            const auto capture = static_cast<std::uint64_t>(static_cast<int>(expectedFrames) +
                                                            (slope == 20 ? -slope : slope) * tick / 10);
            meter.sample(start + std::chrono::milliseconds{100 * tick}, fill, capture, expectedFrames);
            if (tick < 100 && meter.ppm(rate)) {
                throw std::runtime_error("FIFO drift estimate appeared before eight stable windows");
            }
        }
        const auto measured = meter.ppm(rate);
        if (slope == 20) {
            if (measured) {
                throw std::runtime_error("FIFO drift did not reject conflicting sample positions");
            }
        } else if (!measured || std::abs(*measured - slope * 1'000'000.0 / rate) > 0.1) {
            throw std::runtime_error("FIFO drift differs from the synthetic reference");
        }
        meter.sample(start + std::chrono::seconds{47}, 3000, 3'000'000, 3'000'000);
        if (meter.ppm(rate)) {
            throw std::runtime_error("FIFO drift survived a capture interruption");
        }
    }
    std::puts("verified_drift ppm=-41.7,0.0,41.7 warmup=passed disagreement=passed gap_reset=passed");
    return 0;
}

void verifyDryDelay(unsigned delay) {
    constexpr unsigned frames = 96;
    const unsigned blocks = 2 * ((delay + frames - 1) / frames + 1);
    bridge::asio::PcmAudit audit(false, true);
    audit.prepare(frames);
    volatile LONG flag = 1;
    bridge::asio::BypassOutput output(flag, delay);
    output.prepare(frames);
    std::array<bridge::asio::Sample, frames> left{}, right{};
    for (unsigned start = 0; start < blocks * frames; start += frames) {
        for (unsigned frame = 0; frame < frames; ++frame) {
            left[frame] = static_cast<bridge::asio::Sample>(start + frame + 1);
            right[frame] = -left[frame];
        }
        output.pushDry(left.data(), right.data(), frames);
        output.select(audit, left.data(), right.data(), frames);
        for (unsigned frame = 0; frame < frames; ++frame) {
            const auto position = start + frame;
            const auto expected = position >= delay ? static_cast<bridge::asio::Sample>(position - delay + 1) : 0;
            if (!audit.finalBypass() || audit.finalBlock()[frame] != bridge::pcm::StereoFrame{expected, -expected}) {
                throw std::runtime_error("Dry delay differs from the reference");
            }
        }
    }
    std::printf("verified_dry_delay delay_frames=%u block_frames=%u tested_frames=%u mismatches=0\n",
                delay, frames, blocks * frames);
}

int verifyVst3(const wchar_t *xtPath, const wchar_t *pluginPath, bridge::asio::OutputMode mode,
               ASIOSampleType nativeType = ASIOSTInt32LSB) {
    verifyDryDelay(128);
    verifyDryDelay(512);
    const auto path = std::filesystem::absolute(xtPath);
    const auto endpoint = sessionName();
    const auto directory = std::filesystem::temp_directory_path();
    const GeneratedConfig ini{directory / (endpoint + L".ini")};
    const GeneratedConfig config{directory / (endpoint + L".txt")};
    vst3::Chain fixture;
    fixture.slots.push_back({std::filesystem::absolute(pluginPath), true, L"Gain 0.5 Bypass 0"});
    vst3::save(ini.path, fixture);
    const auto chain = vst3::load(ini.path).chain;
    const auto launch = vst3::prepareXt(chain, config.path, path.parent_path() / L"EqualizerAPOHost.exe", endpoint);
    std::printf("vst3 mode=%s slots=%zu dsp_latency_frames=%u\n", bridge::toUtf8(launch.processor).c_str(), chain.size(), chain.dspLatencyFrames);

    bridge::host::Control control{bridge::host::packFifo(100, 30), chain.bypass ? 1L : 0L};
    bridge::asio::BypassOutput bypass(control.globalBypass, chain.dspLatencyFrames);
    bridge::asio::TestTarget target(nativeType);
    bridge::asio::PcmAudit audit(true, true);
    ComPtr<IASIO> silent;
    silent.Attach(new bridge::asio::OutputTarget(target, audit, 0, &bypass, mode));
    Module module;
    constexpr auto mockClsid = L"{466A3ACF-0324-46F9-9A38-FB08FFDD208E}";
    auto wrapper = createXt(module, path, *silent.Get(), mockClsid, launch);
    LiveCapture capture(*wrapper.Get(), target, audit, control, &bypass);
    return verifyCapture(capture, target, audit, &control, mode == bridge::asio::OutputMode::Audible);
}

#ifdef BRIDGE_WITH_VST3_EDITOR
void clickCrossfeed(const vst3::EditorChannel &channel, const std::wstring &title, unsigned step) {
    const auto window = FindWindowW(L"DspAsioBridge.Vst3Editor", title.c_str());
    DWORD process{};
    GetWindowThreadProcessId(window, &process);
    const auto content = FindWindowExW(window, nullptr, nullptr, nullptr);
    RECT client{};
    if (!window || process != static_cast<DWORD>(vst3::readCommand(channel->process)) ||
        !content || !GetClientRect(content, &client)) {
        throw std::runtime_error("Cannot find the live VST3 window");
    }
    const auto point = MAKELPARAM(MulDiv(static_cast<int>(146 + 61 * step), client.right, 516),
                                  MulDiv(162, client.bottom, 222));
    if (!PostMessageW(content, WM_LBUTTONDOWN, MK_LBUTTON, point) ||
        !PostMessageW(content, WM_LBUTTONUP, 0, point)) {
        throw std::runtime_error("Cannot send the Crossfeed editor click");
    }
}

int verifyProxy(const wchar_t *xtPath, const wchar_t *proxyPath, const wchar_t *fixturePath, bool live,
                const wchar_t *crossfeed4 = nullptr, const wchar_t *pluginBypass = nullptr) {
    const auto xt = std::filesystem::absolute(xtPath);
    const auto proxy = std::filesystem::absolute(proxyPath);
    const auto fixture = vst3::load(fixturePath).chain;
    constexpr unsigned blocks = 120;
    const auto render = [&](const vst3::Chain &preset, bool wrapped, bool driveEditor,
                            bool globalBypass = false, bool expectDry = false) {
        const auto usesChunk = [](const vst3::Slot &slot) {
            return slot.enabled && slot.parameters.starts_with(L"ChunkData ");
        };
        const std::span slots(preset.slots.data(), preset.size());
        const auto selectedSlot = std::ranges::find_if(slots, usesChunk);
        if (selectedSlot == slots.end() || std::ranges::count_if(slots, usesChunk) != 1) {
            throw std::runtime_error("Expected exactly one enabled VST3 slot with native ChunkData");
        }
        const auto index = static_cast<unsigned>(selectedSlot - slots.begin());
        const auto &slot = *selectedSlot;
        const auto endpoint = sessionName() + (driveEditor ? L"-live" : wrapped ? L"-proxy" : L"-direct");
        const auto directory = std::filesystem::temp_directory_path();
        const GeneratedConfig config{directory / (endpoint + L".txt")};
        const GeneratedConfig settings{directory / (endpoint + L".ini")};
        const auto channelName = L"Local\\" + endpoint + L"-vst3";
        std::optional<vst3::EditorChannel> channel;
        auto chain = preset;
        if (wrapped) {
            vst3::save(settings.path, preset);
            channel.emplace(channelName, true);
            const auto payload = vst3::encodeProxy({slot.path, settings.path, channelName, index, slot.parameters});
            chain.slots[index] = {proxy, true, L"ChunkData " + vst3::encodeBase64(payload)};
        }
        const auto launch = vst3::prepareXt(chain, config.path, xt.parent_path() / L"EqualizerAPOHost.exe", endpoint);
        bridge::asio::TestTarget target(ASIOSTInt32LSB);
        bridge::asio::PcmAudit audit(false, true);
        bridge::host::Control control{bridge::host::packFifo(100, 30), globalBypass ? 1L : 0L};
        bridge::asio::BypassOutput bypass(control.globalBypass, chain.dspLatencyFrames);
        ComPtr<IASIO> output;
        output.Attach(new bridge::asio::OutputTarget(target, audit, 0, &bypass, bridge::asio::OutputMode::Muted));
        Module module;
        constexpr auto mockClsid = L"{466A3ACF-0324-46F9-9A38-FB08FFDD208E}";
        auto wrapper = createXt(module, xt, *output.Get(), mockClsid, launch);
        LiveCapture capture(*wrapper.Get(), target, audit, control, &bypass);
        std::vector<bridge::pcm::StereoFrame> rendered;
        for (const auto &format : bridge::pcm::fixture::formats) {
            capture.begin({format.rate, 2, format.bits});
            long minimum{}, maximum{}, period{}, granularity{};
            check(target.getBufferSize(&minimum, &maximum, &period, &granularity), "Read test buffer size");
            const auto frames = static_cast<UINT32>(period);
            const auto bytes = format.bits / 8U;
            std::vector<BYTE> packet(static_cast<size_t>(frames) * 2 * bytes);
            const auto write = [&](unsigned block) {
                auto *next = packet.data();
                for (UINT32 frame = 0; frame < frames; ++frame) {
                    for (unsigned source = 0; source < 2; ++source) {
                        const auto sample = static_cast<std::uint32_t>(format.sample(0, block * frames + frame, source));
                        for (unsigned byte = 0; byte < bytes; ++byte) {
                            *next++ = static_cast<BYTE>(sample >> (8 * byte));
                        }
                    }
                }
                capture.packet(packet.data(), frames, 0);
            };
            // Keep enough periods queued for the normal bridge prefill, then feed one per callback.
            constexpr unsigned prefill = 4;
            for (unsigned block = 0; block < prefill; ++block) {
                write(block);
            }
            if (channel && !vst3::readCommand((*channel)->ready[index])) {
                throw std::runtime_error("XT did not initialize the VST3 proxy");
            }
            std::vector<bridge::asio::Frame> native(frames);
            bool clicked = false;
            HWND editor{};
            bool focusRequested = false;
            bool refocused = false;
            for (unsigned block = 0; block < blocks; ++block) {
                if (driveEditor && rendered.empty()) {
                    if (block == 12) {
                        vst3::requestEditor(*channel->operator->(), index);
                    }
                    if (block > 12 && !clicked &&
                        vst3::readCommand((*channel)->windowSlot) == static_cast<LONG>(index + 1)) {
                        editor = FindWindowW(L"DspAsioBridge.Vst3Editor", slot.path.stem().c_str());
                    }
                    if (!clicked && editor) {
                        clickCrossfeed(*channel, slot.path.stem().wstring(), 4);
                        clicked = true;
                    }
                    if (block == 75 && editor) {
                        ShowWindowAsync(editor, SW_MINIMIZE);
                    }
                    if (block > 75 && !focusRequested && editor && IsIconic(editor)) {
                        vst3::requestEditor(*channel->operator->(), index);
                        focusRequested = true;
                    }
                    if (focusRequested && IsWindowVisible(editor) && !IsIconic(editor)) {
                        refocused = true;
                    }
                }
                bridge::asio::CallbackTiming timing;
                target.tick(block % 2, native, timing);
                if (expectDry) {
                    const auto selected = audit.finalBlock();
                    if (audit.finalBlocks() != block + 1 || audit.finalBypass() != globalBypass ||
                        selected.size() != frames) {
                        throw std::runtime_error("Unexpected global Bypass selection");
                    }
                    for (UINT32 frame = 0; frame < frames; ++frame) {
                        if (selected[frame] != format.expected(0, block * frames + frame)) {
                            throw std::runtime_error("Bypass PCM differs from the input");
                        }
                    }
                }
                if (block + prefill < blocks) {
                    write(block + prefill);
                }
                if (driveEditor) {
                    std::this_thread::sleep_for(std::chrono::milliseconds{8});
                }
            }
            if (!capture.verifiedCallbacks(blocks) || !audit.aligned() || !audit.peak() || audit.nativeNonzeroBytes() ||
                audit.recording().size() != static_cast<size_t>(blocks) * frames) {
                throw std::runtime_error("Unexpected FIFO, callback or output result in proxy check");
            }
            if (driveEditor && rendered.empty()) {
                const auto saved = vst3::load(settings.path).chain;
                const auto nativeState = vst3::decodeBase64(std::wstring_view(saved.slots[index].parameters).substr(10));
                if (!clicked || nativeState.size() != 16 || nativeState[8] != 4) {
                    throw std::runtime_error("Live Crossfeed 4 did not reach the native processor state");
                }
                if (!refocused) {
                    throw std::runtime_error("A second editor request did not restore the open window");
                }
                std::puts("verified_live_editor_focus");
                std::printf("verified_live_crossfeed saved=4 xt_pid=%ld callbacks=%u fifo_errors=0 native_nonzero_bytes=0\n",
                            vst3::readCommand((*channel)->process), blocks);
                InterlockedExchange(&(*channel)->selected, 0);
            }
            const auto result = audit.recording();
            rendered.insert(rendered.end(), result.begin(), result.end());
            capture.end();
        }
        return rendered;
    };
    const auto direct = render(fixture, false, false);
    const auto wrapped = render(fixture, true, false);
    if (direct != wrapped) {
        throw std::runtime_error("Proxy PCM differs from direct XT processing");
    }
    std::printf("verified_xt_proxy stereo_frames=%zu mismatches=0 fifo_errors=0\n", direct.size());
    if (live) {
        const auto edited = render(fixture, true, true);
        constexpr size_t firstSegment = 120 * 1024;
        constexpr size_t beforeClick = 12 * 1024;
        if (!std::ranges::equal(std::span{edited}.first(beforeClick), std::span{direct}.first(beforeClick)) ||
            std::ranges::equal(std::span{edited}.first(firstSegment), std::span{direct}.first(firstSegment))) {
            throw std::runtime_error("Expected a PCM change only after the live editor click in the first segment");
        }
    }
    if (crossfeed4) {
        const auto fourth = vst3::load(crossfeed4).chain;
        const auto wet = render(fourth, true, false);
        if (wet.size() != wrapped.size()) {
            throw std::runtime_error("Crossfeed renders produced different frame counts");
        }
        const auto differences = std::ranges::count_if(std::views::iota(size_t{0}, wet.size()), [&](size_t index) {
            return wet[index] != wrapped[index];
        });
        if (!differences) {
            throw std::runtime_error("Crossfeed 1 and 4 produced identical PCM");
        }
        const auto globalDry = render(fourth, true, false, true, true);
        std::printf("verified_crossfeed stereo_frames=%zu changed_frames=%lld\n", wet.size(),
                    static_cast<long long>(differences));
        std::printf("verified_bit_exact_bypass global_frames=%zu differing_bits=0\n", globalDry.size());
        if (pluginBypass) {
            const auto pluginDry = render(vst3::load(pluginBypass).chain, true, false, false, true);
            std::printf("verified_bit_exact_bypass plugin_frames=%zu differing_bits=0\n", pluginDry.size());
        }
    }
    return 0;
}
#endif

#ifdef BRIDGE_WITH_VST3_EDITOR
std::unique_ptr<vst3::EditorChannel> configureLiveEditors(vst3::Chain &chain, const std::filesystem::path &settings,
                                                        const std::wstring &endpoint, std::uintptr_t owner) {
    const auto name = L"Local\\" + endpoint + L"-vst3";
    auto channel = std::make_unique<vst3::EditorChannel>(name, true);
    (*channel)->owner = owner;
    std::printf("vst3 editor-channel %s\n", bridge::toUtf8(name).c_str());
    std::fflush(stdout);
    std::wstring executable(32'768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) {
        throw std::runtime_error("Cannot locate the VST3 editor programs");
    }
    executable.resize(length);
    const auto directory = std::filesystem::path(executable).parent_path();
    const auto editor = directory / L"dsp_vst3_editor.exe";
    const auto proxy = directory / L"dsp_vst3_proxy.vst3";
    if (!std::filesystem::is_regular_file(editor) || !std::filesystem::is_regular_file(proxy)) {
        return channel;
    }

    std::map<std::filesystem::path, std::unique_ptr<vst3::GuiProbe>> probes;
    for (const auto &slot : chain.slots) {
        if (slot.enabled && !probes.contains(slot.path) && vst3::isPluginAvailable(slot.path)) {
            probes.emplace(slot.path, std::make_unique<vst3::GuiProbe>(editor, slot.path));
        }
    }
    for (size_t index = 0; index < chain.size(); ++index) {
        auto &slot = chain.slots[index];
        if (!slot.enabled || !probes.contains(slot.path)) {
            continue;
        }
        if (probes.at(slot.path)->result(vst3::GuiProbe::timeoutMs) == vst3::ProbeResult::HasEditor) {
            const auto payload = vst3::encodeProxy({slot.path, settings, name, static_cast<unsigned>(index),
                                                   slot.parameters});
            slot = {proxy, true, L"ChunkData " + vst3::encodeBase64(payload)};
            std::printf("vst3 proxied slot=%zu\n", index + 1);
        }
    }
    return channel;
}
#endif

int runOutput(const wchar_t *driverId, long firstChannel, const wchar_t *captureId, const wchar_t *source,
              const wchar_t *xtPath, HANDLE stop, HANDLE controlFile, HANDLE panel,
              bridge::asio::OutputMode mode, [[maybe_unused]] std::uintptr_t editorOwner = 0,
              bool verifyVac = false, std::chrono::milliseconds staDelay = {},
              bridge::asio::VacAudit auditMode = bridge::asio::VacAudit::Off, const wchar_t *auditPlugin = nullptr,
              bool measureSilence = false, bridge::asio::ClockTrial *trial = nullptr) {
    const auto ini = vst3::settingsPath();
    auto chain = auditPlugin || measureSilence || trial ? vst3::Chain{} : vst3::loadForPlayback(ini);
    const std::wstring_view sourceOption(source);
    const bool vacFixture = sourceOption == L"--vac-fixture";
    if (vacFixture && mode != bridge::asio::OutputMode::Muted) {
        throw std::runtime_error("VAC fixture requires muted ASIO output");
    }
    const bool useVac = sourceOption == L"--vac" || vacFixture;
    if (useVac) {
        const auto enumerator = bridge::wasapi::enumerateDevices();
        const auto lines = bridge::vac::discover(*enumerator.Get());
        if (std::ranges::none_of(lines, [&](const bridge::vac::Line &line) {
                return _wcsicmp(line.captureId.c_str(), captureId) == 0;
            })) {
            throw std::runtime_error("Selected VAC line is unavailable. Refresh devices and reselect the WASAPI input.");
        }
        std::printf("route Vac capture=%s asio=%s first_channel=%ld\n",
                    bridge::toUtf8(captureId).c_str(), bridge::toUtf8(driverId).c_str(), firstChannel);
        std::fflush(stdout);
    }
    const auto path = std::filesystem::absolute(xtPath);
    if (!controlFile || !stop || !panel) {
        throw std::runtime_error("The WinUI session controls are missing");
    }
    const std::unique_ptr<void, Unmap> mapping(MapViewOfFile(controlFile, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                                            sizeof(bridge::host::Control)));
    if (!mapping) {
        throw Failure{"Map ASIO session controls", HRESULT_FROM_WIN32(GetLastError())};
    }
    auto &control = *static_cast<bridge::host::Control *>(mapping.get());
    if (auditPlugin) {
        chain.slots.push_back({std::filesystem::absolute(auditPlugin), true,
                              auditMode == bridge::asio::VacAudit::Gain ? L"Gain 0.5 Bypass 0" : L"Gain 0.5 Bypass 1"});
    }
    const auto endpoint = sessionName();
#ifdef BRIDGE_WITH_VST3_EDITOR
    // Own the mapping through graph and wrapper teardown, including the last state checkpoint.
    // cppcheck-suppress unreadVariable
    const auto liveEditors = editorOwner ? configureLiveEditors(chain, ini, endpoint, editorOwner) : nullptr;
#endif
    const GeneratedConfig config{ini.parent_path() / (endpoint + L".txt")};
    const auto launch = vst3::prepareXt(chain, config.path, path.parent_path() / L"EqualizerAPOHost.exe", endpoint);
    InterlockedCompareExchange(&control.globalBypass, chain.bypass ? 1 : 0, bridge::host::inheritBypass);
    if (measureSilence || trial) {
        InterlockedExchange(&control.globalBypass, 1);
        std::puts("silence_measurement bypass=1 output=muted");
    }
    bridge::asio::BypassOutput bypass(control.globalBypass, chain.dspLatencyFrames);
    auto *selection = std::wstring_view(launch.processor) == L"daemon" ? &bypass : nullptr;
    auto native = createDriver(driverId);
    bridge::asio::PcmAudit audit(auditMode == bridge::asio::VacAudit::Gain, false);
    ComPtr<IASIO> output;
    auto *target = new bridge::asio::OutputTarget(*native.Get(), audit, firstChannel, selection, mode);
    output.Attach(target);
    Module module;
    auto wrapper = createXt(module, path, *output.Get(), driverId, launch);
    const auto rates = bridge::asio::querySupportedRates(*native.Get());
    std::printf("asio route backend=%s driver_version=%ld first_channel=%ld second_channel=%ld\n",
                useVac ? "vac" : "hifi", native->getDriverVersion(), firstChannel + 1, firstChannel + 2);
    std::printf("asio supported_rates %s\n", rates.csv.c_str());
    std::fflush(stdout);
    AsioOwner owner;
    if (useVac) {
        namespace capture = bridge::capture;
        bridge::asio::VacOutput sink(
            *wrapper.Get(), *native.Get(), *target, audit, selection, control, [&] { owner.wake(); },
            staDelay, auditMode, measureSilence, trial, rates, vacFixture);
        const auto profile = verifyVac || measureSilence || trial ? std::nullopt :
            bridge::vac::loadClockProfile(ini.parent_path() / L"vac-clock.ini", driverId);
        const auto traceStart = capture::etwStarts();
        capture::Result result;
        owner.run(stop, panel, [&] {
            const bridge::wasapi::Apartment apartment;
            bridge::wasapi::check(apartment.result, "Initialize capture apartment");
            const CaptureScheduling scheduling;
            result = capture::observeVac({capture::Backend::Vac, captureId}, stop, sink, profile ? &*profile : nullptr);
        }, [&] { showDriverPanel(*native.Get()); }, [&] { sink.dispatch(); }, [&] { target->reportCallbacks(); });
        sink.closeOutput();
        const auto traces = capture::etwStarts() - traceStart;
        const bool passed = result.segments && result.transparent && traces == 0 && sink.passed() &&
                            (auditMode == bridge::asio::VacAudit::Off || sink.auditPassed()) &&
                            (!trial || (result.segments == 1 && audit.nativeCheckedBytes() && !audit.nativeNonzeroBytes()));
        std::printf("vac transparency=%s segments=%u StartTraceW_calls=%u\n",
                    passed ? "PASS" : "FAIL", result.segments, traces);
        return (verifyVac && !passed) || traces != 0 ? 2 : 0;
    }
    LiveCapture sink(*wrapper.Get(), *native.Get(), audit, control, selection, &owner, target, measureSilence, rates);
    owner.run(stop, panel, [&] {
        const bridge::wasapi::Apartment apartment;
        bridge::wasapi::check(apartment.result, "Initialize capture apartment");
        const CaptureScheduling scheduling;
        bridge::capture::observeContinuous({bridge::capture::Backend::HiFiEtw, captureId}, source, stop, sink);
    }, [&] { showDriverPanel(*native.Get()); }, {}, [&] { target->reportCallbacks(); });
    return 0;
}

int runVacCalibration(const wchar_t *driver, long channel, const wchar_t *captureId, const wchar_t *xtPath,
                      HANDLE stop, HANDLE control, HANDLE panel) {
    if (!stop || !control || !panel || !captureId || !*captureId) {
        throw std::runtime_error("Missing VAC calibration route or controls");
    }
    const auto devices = bridge::wasapi::enumerateDevices();
    const auto lines = bridge::vac::discover(*devices.Get());
    const auto line = std::ranges::find_if(lines, [&](const bridge::vac::Line &candidate) {
        return _wcsicmp(candidate.captureId.c_str(), captureId) == 0;
    });
    if (line == lines.end()) {
        throw std::runtime_error("Selected VAC line is unavailable");
    }
    const auto file = vst3::settingsPath().parent_path() / L"vac-clock.ini";
    const struct KeepAwake {
        KeepAwake() { SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); }
        ~KeepAwake() { SetThreadExecutionState(ES_CONTINUOUS); }
    } keepAwake;
    if (!bridge::asio::calibrateVac(*line, file, driver, stop, [&](HANDLE finished, bridge::asio::ClockTrial &trial) {
            return runOutput(driver, channel, captureId, L"--vac", xtPath, finished, control, panel,
                             bridge::asio::OutputMode::Muted, 0, true, {}, bridge::asio::VacAudit::Off, nullptr,
                             false, &trial) == 0;
        })) {
        std::puts("vac calibration_cancelled");
    }
    return 0;
}

template <typename T> T parseHandle(const wchar_t *value) {
    return reinterpret_cast<T>(static_cast<ULONG_PTR>(std::wcstoull(value, nullptr, 10)));
}

unsigned parseUnsigned(const wchar_t *value, unsigned minimum, unsigned maximum) {
    wchar_t *end = nullptr;
    const auto parsed = std::wcstoul(value, &end, 10);
    if (end == value || *end || parsed < minimum || parsed > maximum) {
        throw std::runtime_error("Invalid VAC verification argument");
    }
    return parsed;
}

int verifyCallbackTelemetry() {
    using namespace bridge::asio;
    const auto require = [](bool condition, const char *message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    };
    static std::array<long long, 2> time{};
    static size_t next{};
    TestTarget native(ASIOSTInt32LSB);
    PcmAudit audit(false, false);
    OutputTarget output(native, audit);
    OutputGate gate;
    output.setGate(&gate);
    output.setCallbackClock([]() noexcept { return time[next++]; });
    require(output.setSampleRate(48000) == ASE_OK, "Callback fixture rate");
    ASIOBufferInfo buffers[]{{ASIOFalse, 0, {}}, {ASIOFalse, 1, {}}};
    ASIOCallbacks callbacks{};
    callbacks.bufferSwitch = [](long, ASIOBool) {};
    callbacks.asioMessage = [](long, long, void *, double *) -> long { return 17; };
    native.bufferError = ASE_HWMalfunction;
    require(output.createBuffers(buffers, 2, 512, &callbacks) == ASE_HWMalfunction, "Native buffer error was lost");
    output.reportCallbacks(true);
    native.bufferError = ASE_OK;
    native.omitBufferPointer = true;
    require(output.createBuffers(buffers, 2, 512, &callbacks) == ASE_HWMalfunction &&
                !buffers[0].buffers[0] && !buffers[0].buffers[1] && !buffers[1].buffers[0] && !buffers[1].buffers[1],
            "A missing native buffer left a partial set of wrapper buffers");
    output.reportCallbacks(true);
    native.omitBufferPointer = false;
    require(output.createBuffers(buffers, 2, 512, &callbacks) == ASE_OK, "Callback fixture buffers");
    std::array<Frame, 512> frames{};
    CallbackTiming timing;
    const auto tick = [&](long long entered, long long exec) {
        time = {entered, entered + exec};
        next = 0;
        native.tick(0, frames, timing);
        require(next == time.size(), "Expected entry and outputReady timestamps");
    };
    constexpr auto nominal = 512LL * 1'000'000'000 / 48000;
    constexpr auto threshold = nominal * 3 / 2;
    tick(1'000'000'000, 200'000);
    tick(time[0] + threshold, 300'000);
    tick(time[0] + threshold + 1, 400'000);
    gate.ready = true;
    tick(time[0] + nominal, nominal);
    tick(time[0] + threshold + 1, nominal + 77);
    require(native.notify(kAsioSelectorSupported, kAsioResetRequest) == 17, "Query was not forwarded");
    for (const auto selector : CallbackLog::selectors) {
        require(native.notify(selector, -9) == 17, "Notification was not forwarded");
    }
    std::vector<CallbackLog::Event> events;
    events.reserve(40);
    std::vector<CallbackLog::DriverMessage> messages;
    messages.reserve(5);
    const auto drain = [&] {
        output.callbackLog().drain([&](const auto &entry) { events.push_back(entry); },
                                   [&](const auto &message) { messages.push_back(message); });
    };
    drain();
    require(events.size() == 3 && events[0].callback == 3 && events[0].gap && !events[0].overrun &&
                events[0].interval == threshold + 1 && events[0].previousExec == 300'000 &&
                events[0].exec == 400'000 && !events[0].consuming &&
                events[1].callback == 4 && !events[1].gap && events[1].overrun && events[1].exec == nominal &&
                events[1].consuming && events[2].callback == 5 && events[2].gap && events[2].overrun &&
                events[2].previousExec == nominal,
            "Incorrect gap, overrun or combined event at the timing thresholds");
    require(messages.size() == CallbackLog::selectors.size() &&
                std::ranges::all_of(messages, [](const auto &event) { return event.value == -9 && event.ns > 0; }),
            "Wrong driver notifications (or a selector query was recorded)");
    events.clear();
    messages.clear();
    for (unsigned index = 0; index < 40; ++index) {
        tick(time[0] + threshold + 10, 300'000 + index);
    }
    const auto creations = native.bufferCreations;
    require(output.createBuffers(buffers, 2, 512, &callbacks) == ASE_InvalidMode &&
                native.bufferCreations == creations && output.callbackLog().dropped() == 8,
            "Duplicate buffer creation reset the active callback counters");
    drain();
    require(events.size() == 34 && events.front().callback == 6 && events[31].callback == 37 &&
                events[32].callback == 38 && events.back().callback == 45 &&
                events.back().previousExec == 300'038 && output.callbackLog().dropped() == 8,
            "Overflow did not retain the first and latest missed callbacks");
    events.clear();
    drain();
    require(events.empty(), "An overflow entry was drained twice");
    tick(time[0] + nominal, 200'000);
    require(output.disposeBuffers() == ASE_OK, "Callback fixture disposal before reopening");
    output.reportCallbacks(true);
    require(output.createBuffers(buffers, 2, 512, &callbacks) == ASE_OK, "Callback fixture reopen");
    tick(time[0] + 1'000'000'000, 300'000);
    drain();
    require(events.empty() && output.callbackLog().dropped() == 0, "The next segment inherited timing or drops");
    require(output.disposeBuffers() == ASE_OK, "Callback fixture disposal");
    std::puts("verified_callback_telemetry");
    return 0;
}

int verifyVacLive(wchar_t **argv, bool audit) {
    using bridge::wasapi::EventCloser;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto channel = static_cast<long>(parseUnsigned(argv[3], 0, 65534));
    const auto duration = std::chrono::seconds(parseUnsigned(argv[6], 1, 600));
    const auto delay = std::chrono::milliseconds(parseUnsigned(argv[7], 0, 1000));
    const auto capacity = parseUnsigned(argv[8], 20, 1000);
    const auto prefill = parseUnsigned(argv[9], 5, capacity - 15);
    auto mode = bridge::asio::VacAudit::Off;
    if (audit) {
        const std::wstring_view preset = argv[10];
        if (preset != L"gain" && preset != L"bypass") {
            throw std::runtime_error("Invalid VAC PCM audit preset");
        }
        mode = preset == L"gain" ? bridge::asio::VacAudit::Gain : bridge::asio::VacAudit::Bypass;
    }
    const std::unique_ptr<void, EventCloser> stop(audit ? OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, argv[12])
                                                       : CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::unique_ptr<void, EventCloser> panel(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    const std::unique_ptr<void, EventCloser> file(
        CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(bridge::host::Control), nullptr));
    if (!stop || !panel || !file) {
        throw std::runtime_error("Could not create VAC verification session controls");
    }
    const std::unique_ptr<void, Unmap> mapping(
        MapViewOfFile(file.get(), FILE_MAP_WRITE, 0, 0, sizeof(bridge::host::Control)));
    if (!mapping) {
        throw std::runtime_error("Could not map VAC verification session controls");
    }
    auto &control = *static_cast<bridge::host::Control *>(mapping.get());
    control.fifoSettings = bridge::host::packFifo(capacity, prefill);
    control.globalBypass = bridge::host::inheritBypass;
    std::jthread cancel([&](std::stop_token cancelled) {
        const auto deadline = Clock::now() + duration;
        while (!cancelled.stop_requested() && Clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
        }
        SetEvent(stop.get());
    });
    return runOutput(argv[2], channel, argv[4], L"--vac", argv[5], stop.get(), file.get(), panel.get(),
                     bridge::asio::OutputMode::Muted, 0, true, delay, mode, audit ? argv[11] : nullptr);
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        const bridge::wasapi::Apartment apartment(COINIT_APARTMENTTHREADED);
        bridge::wasapi::check(apartment.result, "Initialize ASIO apartment");
        const std::wstring_view command = argc > 1 ? argv[1] : L"";
        if (command == L"--inspect-vac" && argc == 2) {
            const auto enumerator = bridge::wasapi::enumerateDevices();
            const auto lines = bridge::vac::discover(*enumerator.Get());
            if (lines.empty()) {
                std::puts("No complete VAC lines found");
            }
            int result = 0;
            for (const auto &line : lines) {
                const auto snapshot = bridge::vac::read(line);
                std::printf("%s: %s\n  render %s\n  capture %s\n  period_ms=%u overflows=%u underflows=%u\n",
                            bridge::toUtf8(line.name()).c_str(), bridge::toUtf8(bridge::vac::describe(snapshot)).c_str(),
                            bridge::toUtf8(line.renderId).c_str(), bridge::toUtf8(line.captureId).c_str(), snapshot.counters.periodMs, snapshot.counters.overflows,
                             snapshot.counters.underflows);
                if (snapshot.status != bridge::vac::Status::Active && snapshot.status != bridge::vac::Status::Idle) {
                    result = 1;
                }
            }
            return result;
        }
        if (command == L"--verify-pcm" && argc == 2) {
            return verifyPcm();
        }
        if (command == L"--verify-drift" && argc == 2) {
            return verifyDrift();
        }
        if (command == L"--verify-vac" && argc == 10) {
            return verifyVacLive(argv, false);
        }
        if (command == L"--audit-vac" && argc == 13) {
            return verifyVacLive(argv, true);
        }
        if (command == L"--verify-vac-core" && argc == 2) {
            bridge::asio::verifyClockCalibration();
            return bridge::asio::verifyVacCore();
        }
        if (command == L"--verify-callback-telemetry" && argc == 2) {
            return verifyCallbackTelemetry();
        }
        if (command == L"--verify-host-error" && argc == 2) {
            throw Failure{"Load x64 EqualizerAPOAsio.dll", E_ACCESSDENIED};
        }
        if (command == L"--verify-asio-rate" && argc == 4) {
            const std::wstring_view backend = argv[2], scenario = argv[3];
            if ((backend == L"vac" || backend == L"hifi") &&
                (scenario == L"cached" || scenario == L"fallback" || scenario == L"mismatch" ||
                 scenario == L"invalid_parameter" || scenario == L"fatal" || scenario == L"clock_lock" ||
                 scenario == L"cached_no_clock" || scenario == L"clock_query_lock" || scenario == L"clock_read_lock")) {
                return verifyAsioRate(backend == L"vac", scenario);
            }
        }
        if (command == L"--verify-vst3" && argc == 4) {
            return verifyVst3(argv[2], argv[3], bridge::asio::OutputMode::Muted);
        }
#ifdef BRIDGE_WITH_VST3_EDITOR
        if (command == L"--verify-vst3-crossfeed" && (argc == 6 || argc == 7)) {
            return verifyProxy(argv[2], argv[3], argv[4], false, argv[5], argc == 7 ? argv[6] : nullptr);
        }
        if (command == L"--verify-vst3-proxy" && (argc == 5 || argc == 6)) {
            const bool live = argc == 6 && std::wstring_view(argv[5]) == L"--live-crossfeed";
            return verifyProxy(argv[2], argv[3], argv[4], live);
        }
#endif
        if (command == L"--verify-output" && argc == 4) {
            using namespace bridge::asio;
            TestTarget unsupported(ASIOSTInt32LSB24);
            PcmAudit audit(false, false);
            OutputTarget output(unsupported, audit);
            ASIOChannelInfo channel{};
            ASIOBufferInfo buffers[] = {{ASIOFalse, 0, {}}, {ASIOFalse, 1, {}}};
            ASIOCallbacks callbacks{};
            callbacks.bufferSwitch = [](long, ASIOBool) {};
            if (output.getChannelInfo(&channel) != ASE_InvalidParameter ||
                output.createBuffers(buffers, 2, 1024, &callbacks) != ASE_InvalidParameter ||
                unsupported.bufferCreations != 0) {
                throw std::runtime_error("Unsupported ASIO output format reached the driver buffers");
            }
            std::puts("asio_output_reject type=27 driver_buffers=0 verdict=pass");
            for (const auto format : {ASIOSTInt16LSB, ASIOSTInt24LSB, ASIOSTInt32LSB}) {
                for (const auto mode : {OutputMode::Audible, OutputMode::Muted}) {
                    verifyPcm(mode, format);
                    verifyVst3(argv[2], argv[3], mode, format);
                }
            }
            return 0;
        }
        if (command == L"inspect" && argc == 3) {
            return temporaryDriver(argv[2], false, nullptr);
        }
        if (command == L"panel" && argc == 4) {
            return temporaryDriver(argv[2], true, parseHandle<HWND>(argv[3]));
        }
        const bool measureSilence = command == L"--measure-silence";
        const bool calibrate = command == L"calibrate-vac";
        if ((command == L"muted" || command == L"play" || measureSilence || calibrate) && (argc == 10 || argc == 11)) {
            const auto channel = std::wcstol(argv[3], nullptr, 10);
            if (channel < 0 || channel > 65534) {
                throw std::runtime_error("Invalid ASIO output pair");
            }
            const auto mode = command == L"play" ? bridge::asio::OutputMode::Audible : bridge::asio::OutputMode::Muted;
            const int controls = argc - 3;
            if (calibrate) {
                return runVacCalibration(argv[2], channel, argv[4], argv[6], parseHandle<HANDLE>(argv[controls]),
                                         parseHandle<HANDLE>(argv[controls + 1]), parseHandle<HANDLE>(argv[controls + 2]));
            }
            return runOutput(argv[2], channel, argv[4], argv[5], argv[6],
                             parseHandle<HANDLE>(argv[controls]), parseHandle<HANDLE>(argv[controls + 1]),
                             parseHandle<HANDLE>(argv[controls + 2]), mode, argc == 11 ? std::wcstoull(argv[7], nullptr, 10) : 0,
                             measureSilence, {}, bridge::asio::VacAudit::Off, nullptr, measureSilence);
        }
        throw std::runtime_error("Invalid ASIO host command");
    } catch (const vst3::LegacyVst2EnabledError &error) {
        std::printf("error code=%s %s\n", error.code, error.what());
    } catch (const Failure &error) {
        reportHostError(errorOperation(error.operation), static_cast<unsigned long>(error.result));
        std::printf("error %s (0x%08lX)\n", error.operation, static_cast<unsigned long>(error.result));
    } catch (const std::system_error &error) {
        if (error.code().category() == std::system_category()) {
            reportHostError(bridge::host::ErrorOperation::System, static_cast<unsigned long>(error.code().value()));
        }
        std::printf("error %s\n", error.what());
    } catch (const std::exception &error) {
        std::printf("error %s\n", error.what());
    }
    return 1;
}
