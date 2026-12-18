// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "asio-callback-log.h"
#include "fifo-output.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

namespace bridge::asio {
enum class OutputMode { Muted, Audible };

inline constexpr const char *nativeSampleName(ASIOSampleType type) noexcept {
    switch (type) {
    case ASIOSTInt16LSB:
        return "ASIOSTInt16LSB";
    case ASIOSTInt24LSB:
        return "ASIOSTInt24LSB";
    case ASIOSTInt32LSB:
        return "ASIOSTInt32LSB";
    default:
        return "unknown";
    }
}

inline constexpr size_t nativeSampleBytes(ASIOSampleType type) noexcept {
    switch (type) {
    case ASIOSTInt16LSB:
        return 2;
    case ASIOSTInt24LSB:
        return 3;
    case ASIOSTInt32LSB:
        return 4;
    default:
        return 0;
    }
}

class OutputTarget final : public IASIO {
  public:
    OutputTarget(IASIO &native, PcmAudit &audit, long firstChannel = 0, BypassOutput *bypass = nullptr,
                 OutputMode mode = OutputMode::Muted)
        : native_(native), audit_(audit), firstChannel_(firstChannel), bypass_(bypass), mode_(mode) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **object) override {
        if (!object) {
            return E_POINTER;
        }
        *object = nullptr;
        if (!IsEqualIID(id, IID_IUnknown)) {
            return E_NOINTERFACE;
        }
        *object = static_cast<IASIO *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = InterlockedDecrement(&references_);
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    ASIOBool init(void *window) override { return native_.init(window); }
    void getDriverName(char *name) override { native_.getDriverName(name); }
    long getDriverVersion() override { return native_.getDriverVersion(); }
    void getErrorMessage(char *detail) override { native_.getErrorMessage(detail); }
    ASIOError start() override { return native_.start(); }
    ASIOError stop() override { return native_.stop(); }
    ASIOError getChannels(long *inputs, long *outputs) override {
        const auto result = native_.getChannels(inputs, outputs);
        if (result != ASE_OK) {
            return result;
        }
        if (firstChannel_ < 0 || *outputs < 2 || firstChannel_ > *outputs - 2) {
            return ASE_NotPresent;
        }
        *inputs = 0;
        *outputs = 2;
        return ASE_OK;
    }
    ASIOError getLatencies(long *input, long *output) override { return native_.getLatencies(input, output); }
    ASIOError getBufferSize(long *minimum, long *maximum, long *preferred, long *granularity) override {
        return native_.getBufferSize(minimum, maximum, preferred, granularity);
    }
    ASIOError canSampleRate(ASIOSampleRate rate) override { return native_.canSampleRate(rate); }
    ASIOError getSampleRate(ASIOSampleRate *rate) override { return native_.getSampleRate(rate); }
    ASIOError setSampleRate(ASIOSampleRate rate) override { return native_.setSampleRate(rate); }
    ASIOError getClockSources(ASIOClockSource *sources, long *count) override {
        return native_.getClockSources(sources, count);
    }
    ASIOError setClockSource(long index) override { return native_.setClockSource(index); }
    ASIOError getSamplePosition(ASIOSamples *position, ASIOTimeStamp *timestamp) override {
        return native_.getSamplePosition(position, timestamp);
    }
    ASIOError getChannelInfo(ASIOChannelInfo *info) override {
        if (info->isInput || info->channel < 0 || info->channel >= 2) {
            return ASE_InvalidParameter;
        }
        const auto virtualChannel = info->channel;
        info->channel += firstChannel_;
        const auto result = native_.getChannelInfo(info);
        info->channel = virtualChannel;
        if (result != ASE_OK) {
            return result;
        }
        if (nativeSampleBytes(info->type) == 0) {
            return ASE_InvalidParameter;
        }
        // XT and the FIFO always exchange signed, left-aligned 32-bit PCM.
        info->type = ASIOSTInt32LSB;
        return ASE_OK;
    }
    ASIOError controlPanel() override { return native_.controlPanel(); }
    ASIOError future(long selector, void *argument) override { return native_.future(selector, argument); }

    // XT may signal early. Only the hardware callback below signals the native driver.
    ASIOError outputReady() override { return ASE_OK; }

    std::uint64_t playbackFrames() const noexcept { return playbackFrames_.load(std::memory_order_relaxed); }
    size_t nativeBytesPerPeriod() const noexcept { return frames_ * (sampleBytes_[0] + sampleBytes_[1]); }
    long physicalChannel(size_t channel) const noexcept { return hardware_[channel].channelNum; }
    ASIOSampleType nativeType(size_t channel) const noexcept { return sampleTypes_[channel]; }
    CallbackLog &callbackLog() noexcept { return callbackLog_; }
    void reportCallbacks(bool closing = false) noexcept {
        if (callbackLogOpen_) {
            callbackLog_.report(closing);
            callbackLogOpen_ = !closing;
        }
    }

    void reportStreamFormat(unsigned long rate, unsigned container, unsigned valid) const noexcept {
        std::printf("asio stream_format %lu %u %u %s %s %ld %ld\n", rate, container, valid,
                    nativeSampleName(nativeType(0)), nativeSampleName(nativeType(1)),
                    physicalChannel(0) + 1, physicalChannel(1) + 1);
        std::fflush(stdout);
    }

    ASIOError createBuffers(ASIOBufferInfo *requested, long count, long frames,
                            ASIOCallbacks *callbacks) override {
        OutputTarget *idle = nullptr;
        if (!active_.compare_exchange_strong(idle, this)) {
            // Повторный запрос не меняет состояние работающего экземпляра.
            if (idle != this) {
                callbackLogOpen_ = false;
            }
            return ASE_InvalidMode;
        }
        callbackLogOpen_ = false;
        const auto fail = [](ASIOError error) {
            active_.store(nullptr);
            return error;
        };
        if (!requested || count != 2 || frames <= 0 || !callbacks || !callbacks->bufferSwitch) {
            return fail(ASE_InvalidParameter);
        }
        frames_ = static_cast<size_t>(frames);
        for (size_t channel = 0; channel < hardware_.size(); ++channel) {
            const auto &output = requested[channel];
            ASIOChannelInfo info{};
            const auto nativeChannel = firstChannel_ + static_cast<long>(channel);
            info.channel = nativeChannel;
            if (output.isInput || output.channelNum != static_cast<long>(channel) ||
                native_.getChannelInfo(&info) != ASE_OK) {
                return fail(ASE_InvalidParameter);
            }
            sampleBytes_[channel] = nativeSampleBytes(info.type);
            if (sampleBytes_[channel] == 0) {
                return fail(ASE_InvalidParameter);
            }
            sampleTypes_[channel] = info.type;
            hardware_[channel] = {ASIOFalse, nativeChannel, {}};
        }
        try {
            for (auto &channel : shadow_) {
                for (auto &half : channel) {
                    half.assign(frames_, 0);
                }
            }
            audit_.prepare(frames_);
            if (bypass_) {
                bypass_->prepare(frames_);
            }
        } catch (const std::bad_alloc &) {
            return fail(ASE_NoMemory);
        }
        callbacks_ = *callbacks;
        ASIOSampleRate rate{};
        const bool knownRate = native_.getSampleRate(&rate) == ASE_OK && rate >= 1 && rate <= MAXDWORD;
        callbackLog_.reset(knownRate ? static_cast<unsigned long>(rate) : 0, frames);
        const auto result = native_.createBuffers(hardware_.data(), count, frames, &nativeCallbacks_);
        if (result != ASE_OK) {
            return fail(result);
        }
        if (std::ranges::any_of(hardware_, [](const auto &channel) {
                return !channel.buffers[0] || !channel.buffers[1];
            })) {
            disposeBuffers();
            return ASE_HWMalfunction;
        }
        for (size_t channel = 0; channel < hardware_.size(); ++channel) {
            const auto bytes = frames_ * sampleBytes_[channel];
            for (size_t half = 0; half < 2; ++half) {
                auto *buffer = hardware_[channel].buffers[half];
                std::memset(buffer, 0, bytes);
                audit_.checkNative(buffer, bytes);
                requested[channel].buffers[half] = shadow_[channel][half].data();
            }
        }
        playbackFrames_.store(0, std::memory_order_relaxed);
        callbackLogOpen_ = true;
        prepared_.store(true, std::memory_order_release);
        return ASE_OK;
    }

    ASIOError disposeBuffers() override {
        prepared_.store(false, std::memory_order_release);
        const auto result = native_.disposeBuffers();
        active_.store(nullptr);
        return result;
    }

    // Set on the STA before buffer creation and cleared after the driver stops and disposes.
    void setGate(OutputGate *gate) noexcept { gate_ = gate; }

  private:
    static void switchBuffer(long half, ASIOBool direct) noexcept { switchTime(nullptr, half, direct); }

    static ASIOTime *switchTime(ASIOTime *time, long half, ASIOBool direct) noexcept {
        auto *driver = active_.load();
        if (!driver || !driver->prepared_.load(std::memory_order_acquire) || half < 0 || half > 1) {
            return time;
        }
        return driver->process(time, static_cast<size_t>(half), direct);
    }

    void writeOutput(void *buffer, const Sample *samples, size_t sampleBytes, ASIOSampleType type) const noexcept {
        if (type == ASIOSTInt32LSB) {
            std::memcpy(buffer, samples, frames_ * sampleBytes);
            return;
        }
        auto *destination = static_cast<std::uint8_t *>(buffer);
        const auto discardedBits = type == ASIOSTInt16LSB ? 16 : 8;
        for (size_t frame = 0; frame < frames_; ++frame) {
            const auto word = static_cast<std::uint32_t>(samples[frame] >> discardedBits);
            for (size_t byte = 0; byte < sampleBytes; ++byte) {
                *destination++ = static_cast<std::uint8_t>(word >> (8 * byte));
            }
        }
    }

    ASIOTime *process(ASIOTime *time, size_t half, ASIOBool direct) noexcept {
        const auto entered = clock_();
        const bool consuming = !gate_ || gate_->ready.load(std::memory_order_acquire);
        if (gate_) {
            gate_->consuming.store(consuming, std::memory_order_release);
        }
        if (time && callbacks_.bufferSwitchTimeInfo) {
            time = callbacks_.bufferSwitchTimeInfo(time, static_cast<long>(half), direct);
        } else {
            callbacks_.bufferSwitch(static_cast<long>(half), direct);
        }
        const auto *wetLeft = shadow_[0][half].data();
        const auto *wetRight = shadow_[1][half].data();
        audit_.output(wetLeft, wetRight, frames_);
        const auto samples = bypass_ ? bypass_->select(audit_, wetLeft, wetRight, frames_)
                                     : std::array{wetLeft, wetRight};
        for (size_t channel = 0; channel < hardware_.size(); ++channel) {
            auto *buffer = hardware_[channel].buffers[half];
            if (mode_ == OutputMode::Audible && consuming) {
                writeOutput(buffer, samples[channel], sampleBytes_[channel], sampleTypes_[channel]);
            } else {
                const auto bytes = frames_ * sampleBytes_[channel];
                audit_.checkNative(buffer, bytes);
                std::memset(buffer, 0, bytes);
            }
        }
        if (bypass_ && consuming) {
            callbackLog_.applied(entered, audit_.finalBypass());
        }
        native_.outputReady();
        callbackLog_.observe(entered, clock_(), consuming);
        playbackFrames_.fetch_add(frames_, std::memory_order_relaxed);
        if (gate_) {
            const bool first = gate_->firstCallbackNs.load(std::memory_order_relaxed) == 0;
            const bool firstFifo = consuming && gate_->firstFifoCallbackNs.load(std::memory_order_relaxed) == 0;
            if (first || firstFifo) {
                const auto now = std::chrono::steady_clock::now().time_since_epoch();
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
                if (first) {
                    gate_->firstCallbackNs.store(ns, std::memory_order_release);
                }
                if (firstFifo) {
                    gate_->firstFifoCallbackNs.store(ns, std::memory_order_release);
                }
            }
        }
        return time;
    }

    static void rateChanged(ASIOSampleRate rate) noexcept {
        if (auto *driver = active_.load(); driver && driver->callbacks_.sampleRateDidChange) {
            driver->callbacks_.sampleRateDidChange(rate);
        }
    }

    static long message(long selector, long value, void *data, double *option) noexcept {
        if (auto *driver = active_.load()) {
            driver->callbackLog_.message(selector, value);
            if (driver->callbacks_.asioMessage) {
                return driver->callbacks_.asioMessage(selector, value, data, option);
            }
        }
        return 0;
    }

  public:
    void setCallbackClock(long long (*clock)() noexcept) noexcept { clock_ = clock; }

  private:

    IASIO &native_;
    PcmAudit &audit_;
    const long firstChannel_;
    BypassOutput *const bypass_;
    const OutputMode mode_;
    OutputGate *gate_{};
    LONG references_ = 1;
    size_t frames_ = 0;
    ASIOCallbacks callbacks_{};
    ASIOCallbacks nativeCallbacks_{switchBuffer, rateChanged, message, switchTime};
    std::array<ASIOBufferInfo, 2> hardware_{};
    std::array<ASIOSampleType, 2> sampleTypes_{};
    std::array<size_t, 2> sampleBytes_{};
    std::array<std::array<std::vector<Sample>, 2>, 2> shadow_{};
    std::atomic<bool> prepared_{false};
    std::atomic<std::uint64_t> playbackFrames_{0};
    CallbackLog callbackLog_;
    long long (*clock_)() noexcept = monotonicNanoseconds;
    bool callbackLogOpen_{};
    inline static std::atomic<OutputTarget *> active_{nullptr};
};
} // namespace bridge::asio
