// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "asio-driver.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <semaphore>
#include <span>
#include <utility>
#include <vector>

namespace bridge::asio {
using Clock = std::chrono::steady_clock;
using Frame = std::array<std::uint32_t, 2>;

struct CallbackTiming {
    Clock::time_point entered{};
    Clock::time_point returned{};
};

class TestTarget final : public IASIO {
  public:
    struct StopBarrier {
        std::binary_semaphore entered{0};
        std::binary_semaphore resume{0};
    };

    explicit TestTarget(ASIOSampleType format) : type(format), bytes(sampleBytes(format)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (!IsEqualIID(id, IID_IUnknown)) {
            *object = nullptr;
            return E_NOINTERFACE;
        }
        *object = static_cast<IASIO *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = InterlockedDecrement(&references);
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    ASIOBool init(void *) override { return ASIOTrue; }
    void getDriverName(char *name) override { std::memcpy(name, "Deterministic ASIO target", 26); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage(char *message) override { *message = '\0'; }
    unsigned startDelayMs{};
    ASIOError start() override {
        if (auto *barrier = std::exchange(startBarrier, nullptr)) {
            barrier->entered.release();
            if (!barrier->resume.try_acquire_for(std::chrono::seconds(5))) {
                return ASE_HWMalfunction;
            }
        }
        if (startResult != ASE_OK) {
            return startResult;
        }
        if (startDelayMs) {
            Sleep(startDelayMs);
        }
        if (!startCapture.empty()) {
            CallbackTiming timing;
            tick(0, startCapture, timing);
        }
        return ASE_OK;
    }
    ASIOError stop() override {
        if (auto *barrier = std::exchange(stopBarrier, nullptr)) {
            barrier->entered.release();
            if (!barrier->resume.try_acquire_for(std::chrono::seconds(5))) {
                return ASE_HWMalfunction;
            }
        }
        return ASE_OK;
    }
    ASIOError getChannels(long *inputs, long *outputs) override {
        *inputs = 0;
        *outputs = 2;
        return ASE_OK;
    }
    ASIOError getLatencies(long *input, long *output) override {
        *input = 0;
        *output = preferred();
        return ASE_OK;
    }
    ASIOError getBufferSize(long *minimum, long *maximum, long *frames, long *granularity) override {
        *minimum = *maximum = *frames = preferred();
        *granularity = 0;
        return ASE_OK;
    }
    ASIOError canSampleRate(ASIOSampleRate requested) override {
        if (hasRateQuery && !clockLocked) {
            return ASE_NoClock;
        }
        return hasRateQuery && !(acceptUnlistedRate && requested == 32000.0)
                   ? (supportsRate(requested) ? ASE_OK : rateQueryRejection) : ASE_NotPresent;
    }
    ASIOError getSampleRate(ASIOSampleRate *result) override {
        if (!clockLocked || !rateReadable) {
            *result = 0;
            return ASE_NoClock;
        }
        *result = rate;
        return ASE_OK;
    }
    ASIOError setSampleRate(ASIOSampleRate requested) override {
        ++sampleRateCalls;
        if (!clockLocked) {
            return ASE_NoClock;
        }
        if (requested == 384000.0 && acceptWithoutChangingRate) {
            return ASE_OK;
        }
        if (!supportsRate(requested) && !(acceptUnlistedRate && requested == 32000.0)) {
            return rateError;
        }
        rate = requested;
        ++sampleRateSets;
        return ASE_OK;
    }
    ASIOError getClockSources(ASIOClockSource *, long *count) override {
        *count = 0;
        return ASE_OK;
    }
    ASIOError setClockSource(long) override { return ASE_NotPresent; }
    ASIOError getSamplePosition(ASIOSamples *sample, ASIOTimeStamp *timestamp) override {
        *sample = {0, position};
        *timestamp = {0, 0};
        return ASE_OK;
    }
    ASIOError getChannelInfo(ASIOChannelInfo *info) override {
        if (info->isInput || info->channel < 0 || info->channel >= 2) {
            return ASE_InvalidParameter;
        }
        info->isActive = ASIOTrue;
        info->channelGroup = 0;
        info->type = type;
        if (info->channel == 0) {
            std::memcpy(info->name, "Left", sizeof("Left"));
        } else {
            std::memcpy(info->name, "Right", sizeof("Right"));
        }
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo *info, long count, long frames, ASIOCallbacks *calls) override {
        if (bufferError != ASE_OK) {
            return bufferError;
        }
        if (count != 2 || frames != preferred() || info[0].isInput || info[1].isInput ||
            info[0].channelNum != 0 || info[1].channelNum != 1) {
            return ASE_InvalidParameter;
        }
        position = 0;
        ++bufferCreations;
        callbacks = *calls;
        for (size_t channel = 0; channel < buffers.size(); ++channel) {
            for (size_t half = 0; half < 2; ++half) {
                buffers[channel][half].assign(static_cast<size_t>(frames) * bytes, 0);
                info[channel].buffers[half] = omitBufferPointer && channel == 1 && half == 1
                    ? nullptr : buffers[channel][half].data();
            }
        }
        return ASE_OK;
    }
    ASIOError disposeBuffers() override {
        callbacks = {};
        return ASE_OK;
    }
    ASIOError controlPanel() override { return ASE_NotPresent; }
    ASIOError future(long, void *) override { return ASE_NotPresent; }
    ASIOError outputReady() override { return ASE_OK; }

    long notify(long selector, long value) const {
        return callbacks.asioMessage(selector, value, nullptr, nullptr);
    }

    void tick(size_t half, std::span<Frame> captured, CallbackTiming &timing) {
        timing.entered = Clock::now();
        callbacks.bufferSwitch(static_cast<long>(half), ASIOTrue);
        timing.returned = Clock::now();
        for (size_t frame = 0; frame < captured.size(); ++frame) {
            for (size_t channel = 0; channel < buffers.size(); ++channel) {
                captured[frame][channel] = 0;
                std::memcpy(&captured[frame][channel], buffers[channel][half].data() + frame * bytes, bytes);
            }
        }
        position += static_cast<unsigned long>(captured.size());
    }

    const ASIOSampleType type;
    const size_t bytes;
    std::span<Frame> startCapture{};
    bool hasRateQuery = true;
    bool clockLocked = true;
    bool rateReadable = true;
    ASIOError rateQueryRejection = ASE_InvalidMode;
    unsigned sampleRateCalls{};
    bool acceptWithoutChangingRate = false;
    bool acceptUnlistedRate = false;
    bool omitBufferPointer = false;
    ASIOError rateError = ASE_InvalidMode;
    ASIOError bufferError = ASE_OK;
    unsigned bufferCreations{};
    unsigned sampleRateSets{};
    StopBarrier *stopBarrier{}, *startBarrier{};
    ASIOError startResult = ASE_OK;

  private:
    static bool supportsRate(ASIOSampleRate rate) noexcept {
        return rate == 44100.0 || rate == 48000.0 || rate == 96000.0;
    }

    static size_t sampleBytes(ASIOSampleType format) noexcept {
        switch (format) {
        case ASIOSTInt16LSB:
            return 2;
        case ASIOSTInt24LSB:
            return 3;
        default:
            return 4;
        }
    }

    long preferred() const { return rate == 96000.0 ? 1024 : 512; }
    LONG references = 1;
    ASIOSampleRate rate = 96000.0;
    unsigned long position = 0;
    ASIOCallbacks callbacks{};
    std::array<std::array<std::vector<unsigned char>, 2>, 2> buffers;
};

} // namespace bridge::asio
