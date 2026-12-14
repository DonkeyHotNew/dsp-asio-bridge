#include "editor_channel.h"
#include "editor_window.h"
#include "target.h"
#include "../vst3-chain/vst3_chain.h"

#include "pluginterfaces/base/ibstream.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <future>
#include <mutex>
#include <thread>

namespace bridge::vst3 {
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace {
const FUID proxyId(0x567DF450, 0x41E14798, 0xB72342FD, 0x724F5478);
const FUID proxyControllerId(0xDA02D13C, 0x4CDF4181, 0xB680EECA, 0xE0F4AA23);

FUnknown *createProxyController(void *) {
    return static_cast<IEditController *>(new EditController);
}

class Worker {
  public:
    explicit Worker(std::function<void()> tick) : event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!event_) {
            throw std::runtime_error("Cannot create the VST3 editor worker");
        }
        thread_ = std::jthread([this, tick = std::move(tick)](std::stop_token stop) {
            const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            const HANDLE ready = event_.get();
            while (!stop.stop_requested()) {
                MsgWaitForMultipleObjects(1, &ready, FALSE, 35, QS_ALLINPUT);
                std::packaged_task<void()> task;
                {
                    const std::lock_guard lock(mutex_);
                    task = std::move(task_);
                }
                if (task.valid()) {
                    task();
                }
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                tick();
            }
            if (SUCCEEDED(apartment)) {
                CoUninitialize();
            }
        });
    }
    ~Worker() {
        if (thread_.joinable()) {
            thread_.request_stop();
            SetEvent(event_.get());
        }
    }

    void invoke(std::function<void()> call) {
        const std::lock_guard invokeLock(invokeMutex_);
        std::packaged_task<void()> task(std::move(call));
        auto done = task.get_future();
        {
            const std::lock_guard lock(mutex_);
            task_ = std::move(task);
        }
        SetEvent(event_.get());
        done.get();
    }

  private:
    Handle event_;
    std::mutex invokeMutex_;
    std::mutex mutex_;
    std::packaged_task<void()> task_;
    std::jthread thread_;
};

class Proxy final : public AudioEffect {
  public:
    Proxy() { setControllerClass(proxyControllerId); }
    static FUnknown *create(void *) { return static_cast<IAudioProcessor *>(new Proxy); }

    tresult PLUGIN_API initialize(FUnknown *context) override {
        const auto result = AudioEffect::initialize(context);
        if (result == kResultOk) {
            addAudioInput(STR16("Stereo In"), SpeakerArr::kStereo);
            addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        }
        return result;
    }

    tresult PLUGIN_API terminate() override {
        unload();
        return AudioEffect::terminate();
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *in, int32 inputs, SpeakerArrangement *out,
                                           int32 outputs) override {
        return in && out && inputs == 1 && outputs == 1 && *in == SpeakerArr::kStereo && *out == SpeakerArr::kStereo ?
               AudioEffect::setBusArrangements(in, inputs, out, outputs) : kResultFalse;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample64 || size == kSample32 ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API setActive(TBool state) override {
        if (!state) {
            unload();
        }
        activated_ = state != 0;
        if (activated_ && !state_.empty() && !target_) {
            try {
                load(state_);
            } catch (const std::exception &) {
                return kResultFalse;
            }
        }
        return AudioEffect::setActive(state);
    }

    tresult PLUGIN_API setState(IBStream *stream) override {
        if (!stream || running_) {
            return kInvalidArgument;
        }
        try {
            auto bytes = readStream(*stream);
            if (activated_) {
                unload();
                if (!bytes.empty()) {
                    load(bytes);
                }
            }
            state_ = std::move(bytes);
            return kResultOk;
        } catch (const std::exception &) {
            return kResultFalse;
        }
    }

    tresult PLUGIN_API getState(IBStream *stream) override {
        try {
            auto bytes = state_;
            if (worker_ && target_) {
                worker_->invoke([&] { bytes = encodeProxy(configuration()); });
            }
            return stream && writeStream(*stream, bytes) ? kResultOk : kResultFalse;
        } catch (const std::exception &) {
            return kResultFalse;
        }
    }

    tresult PLUGIN_API setProcessing(TBool state) override {
        bool result = true;
        if (target_) {
            worker_->invoke([&, this] {
                if (state) {
                    try {
                        beginPreparation();
                        const auto latest = currentParameters();
                        if (latest != config_.parameters) {
                            prepareTarget(latest);
                            config_.parameters = latest;
                        }
                        result = target_->setProcessing(true);
                        running_ = result;
                        publishReady(result);
                    } catch (const std::exception &) {
                        result = false;
                    }
                    finishPreparation();
                } else {
                    window_.close();
                    releaseWindow();
                    result = target_->setProcessing(false);
                    running_ = false;
                    checkpoint(true);
                    publishReady(false);
                    finishPreparation();
                }
            });
        } else {
            running_ = state != 0;
        }
        return result ? kResultOk : kResultFalse;
    }

    uint32 PLUGIN_API getLatencySamples() override { return target_ ? target_->latency() : 0; }
    uint32 PLUGIN_API getTailSamples() override { return target_ ? target_->tail() : kNoTail; }

    tresult PLUGIN_API process(ProcessData &data) override {
        if (target_) {
            return target_->process(data);
        }
        if (data.numSamples > 0 && data.numInputs == 1 && data.numOutputs == 1 && data.inputs && data.outputs) {
            const auto copy = [&]<typename Sample>(Sample *const *in, Sample *const *out) {
                for (int32 channel = 0; channel < std::min(data.inputs[0].numChannels, data.outputs[0].numChannels);
                     ++channel) {
                    if (in[channel] != out[channel]) {
                        std::copy_n(in[channel], data.numSamples, out[channel]);
                    }
                }
            };
            if (data.symbolicSampleSize == kSample64) {
                copy(data.inputs[0].channelBuffers64, data.outputs[0].channelBuffers64);
            } else {
                copy(data.inputs[0].channelBuffers32, data.outputs[0].channelBuffers32);
            }
            data.outputs[0].silenceFlags = data.inputs[0].silenceFlags;
        }
        return kResultOk;
    }

    ~Proxy() override { unload(); }

  private:
    void prepareTarget(const std::wstring &parameters) {
        auto target = std::make_unique<Target>(config_.target);
        target->restore(parameters);
        target->setup(processSetup);
        target->flush();
        target_ = std::move(target);
        saved_ = target_->edited();
    }

    void load(std::span<const char> bytes) {
        auto incoming = decodeProxy(bytes);
        worker_ = std::make_unique<Worker>([this] { tick(); });
        try {
            worker_->invoke([this, &incoming] {
                config_ = std::move(incoming);
                if (!config_.channel.empty()) {
                    channel_ = std::make_unique<EditorChannel>(config_.channel);
                    windowMutex_ = editorMutex();
                }
                beginPreparation();
                config_.parameters = currentParameters();
                prepareTarget(config_.parameters);
            });
        } catch (...) {
            unload();
            throw;
        }
    }

    std::wstring currentParameters() const {
        if (!config_.settings.empty()) {
            const auto saved = bridge::vst3::load(config_.settings).chain;
            if (config_.slot < saved.size() && saved.slots[config_.slot].path == config_.target) {
                return saved.slots[config_.slot].parameters;
            }
        }
        return config_.parameters;
    }

    void beginPreparation() {
        if (channel_ && !preparing_) {
            preparing_ = true;
            auto &commands = *channel_->operator->();
            InterlockedIncrement(&commands.preparing[config_.slot]);
            // During a format change the waiting editor flushes and releases its slot before XT restores this state.
            const auto slot = static_cast<LONG>(config_.slot + 1);
            if (readCommand(commands.offlineSlot) != slot) {
                return;
            }
            const auto handoff = editorHandoff(config_.channel);
            if (!handoff || !SetEvent(handoff.get())) {
                throw std::runtime_error("Cannot signal the VST3 editor handoff event");
            }
            const auto deadline = GetTickCount64() + 2000;
            while (readCommand(commands.offlineSlot) == slot) {
                if (GetTickCount64() >= deadline) {
                    throw std::runtime_error("The offline VST3 editor did not close");
                }
                Sleep(5);
            }
        }
    }

    void finishPreparation() noexcept {
        if (preparing_) {
            InterlockedDecrement(&(*channel_)->preparing[config_.slot]);
            preparing_ = false;
        }
    }

    void publishReady(bool ready) noexcept {
        if (channel_ && ready != readyPublished_) {
            readyPublished_ = ready;
            InterlockedExchangeAdd(&(*channel_)->ready[config_.slot], ready ? 1 : -1);
            if (ready) {
                InterlockedExchange(&(*channel_)->process, static_cast<LONG>(GetCurrentProcessId()));
            }
        }
    }

    void unload() noexcept {
        if (!worker_) {
            return;
        }
        try {
            worker_->invoke([this] {
                window_.close();
                if (running_ && target_) {
                    target_->setProcessing(false);
                }
                running_ = false;
                checkpoint(true);
                releaseWindow();
                publishReady(false);
                finishPreparation();
                if (channel_) {
                    channel_.reset();
                }
                target_ = nullptr;
            });
        } catch (...) {
            OutputDebugStringW(L"DSP ASIO Bridge: failed to close VST3 editor\n");
        }
        worker_.reset();
    }

    ProxyState configuration() const {
        auto config = config_;
        const auto base64 = encodeBase64(target_->state());
        if (!base64.empty()) {
            config.parameters = L"ChunkData " + base64;
        }
        return config;
    }

    void checkpoint(bool flush) noexcept {
        if (!target_ || config_.settings.empty() || target_->edited() == saved_) {
            return;
        }
        try {
            if (flush && target_->applied() != target_->edited()) {
                target_->flush();
            }
            const auto revision = target_->applied();
            if (revision != saved_ && revision == target_->edited()) {
                auto chunk = encodeBase64(target_->state());
                if (chunk.empty()) {
                    throw std::runtime_error("The VST3 effect did not return state");
                }
                auto parameters = L"ChunkData " + chunk;
                updateSlotChunk(config_.settings, config_.slot, config_.target, parameters);
                config_.parameters = std::move(parameters);
                saved_ = revision;
            }
        } catch (const std::exception &) {
            OutputDebugStringW(L"DSP ASIO Bridge: failed to save VST3 state\n");
        }
    }

    void releaseWindow() noexcept {
        if (windowHeld_) {
            windowHeld_ = false;
            InterlockedExchange(&(*channel_)->windowSlot, 0);
            ReleaseMutex(windowMutex_.get());
        }
    }

    void tick() noexcept {
        if (!target_) {
            return;
        }
        try {
            target_->updateController();
            checkpoint(!running_);
            if (!channel_) {
                return;
            }
            auto &commands = *channel_->operator->();
            const auto selected = static_cast<LONG>(config_.slot + 1);
            if (commands.owner && !IsWindow(reinterpret_cast<HWND>(commands.owner))) {
                InterlockedCompareExchange(&commands.selected, 0, selected);
            }
            const auto focusRequest = readCommand(commands.focusRequest);
            if (windowHeld_ && readCommand(commands.selected) != selected) {
                window_.close();
                releaseWindow();
            } else if (windowHeld_ && !window_.isOpen()) {
                InterlockedCompareExchange(&commands.selected, 0, selected);
                releaseWindow();
            } else if (windowHeld_ && focusRequest != lastFocusRequest_) {
                lastFocusRequest_ = focusRequest;
                window_.focus();
            } else if (!windowHeld_ && running_ && readCommand(commands.selected) == selected && windowMutex_) {
                const auto lock = WaitForSingleObject(windowMutex_.get(), 0);
                if (lock == WAIT_OBJECT_0 || lock == WAIT_ABANDONED) {
                    windowHeld_ = true;
                    lastFocusRequest_ = focusRequest;
                    InterlockedExchange(&commands.windowSlot, selected);
                    HMODULE module{};
                    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<const wchar_t *>(&proxyId), &module);
                    if (!window_.open(target_->editor(), config_.target.stem().wstring(),
                                      reinterpret_cast<HWND>(commands.owner), module)) {
                        InterlockedCompareExchange(&commands.selected, 0, selected);
                        releaseWindow();
                    }
                }
            }
        } catch (const std::exception &) {
            window_.close();
            releaseWindow();
        }
    }

    bool activated_ = false;
    std::atomic<bool> running_{};
    std::unique_ptr<Worker> worker_;
    std::unique_ptr<Target> target_;
    Bytes state_;
    ProxyState config_;
    std::unique_ptr<EditorChannel> channel_;
    Handle windowMutex_;
    EditorWindow window_;
    bool preparing_ = false;
    bool readyPublished_ = false;
    bool windowHeld_ = false;
    LONG lastFocusRequest_{};
    std::uint64_t saved_{};
};
} // namespace
} // namespace bridge::vst3

using namespace Steinberg;
using namespace Steinberg::Vst;

BEGIN_FACTORY_DEF("DSP ASIO Bridge", "", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(bridge::vst3::proxyId), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "DSP ASIO Bridge VST3 Proxy", 0, "Fx", BRIDGE_VST3_VERSION, kVstVersionString, bridge::vst3::Proxy::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(bridge::vst3::proxyControllerId), PClassInfo::kManyInstances,
           kVstComponentControllerClass, "DSP ASIO Bridge VST3 Proxy Controller", 0, "",
           BRIDGE_VST3_VERSION, kVstVersionString, bridge::vst3::createProxyController)
END_FACTORY
