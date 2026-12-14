// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "asio-driver.h"
#include "bypass-output.h"
#include "pcm-audit.h"
#include "stereo_fifo.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace bridge::asio {
inline constexpr unsigned fifoMilliseconds = 100;
inline constexpr unsigned prefillMilliseconds = 30;

struct OutputGate {
    std::atomic<bool> ready{};
    std::atomic<bool> consuming{};
    std::atomic<std::int64_t> firstCallbackNs{};
    std::atomic<std::int64_t> firstFifoCallbackNs{};
};

inline void check(ASIOError result, const char *operation) {
    if (result != ASE_OK) {
        std::fprintf(stderr, "%s: ASIO error %ld\n", operation, result);
        throw std::runtime_error(operation);
    }
}

class UnsupportedSampleRateError final : public std::runtime_error {
  public:
    UnsupportedSampleRateError(DWORD requested, const std::string &detail)
        : std::runtime_error(detail), rate(requested) {}

    const DWORD rate;
};

class AsioClockUnavailable final : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

inline constexpr auto asioClockRetryInterval = std::chrono::milliseconds{250};

struct SupportedRates {
    static constexpr std::array<DWORD, 8> grid{44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
    SupportedRates() noexcept { replies.fill(ASE_NotPresent); }

    std::array<ASIOError, grid.size()> replies{};
    DWORD maximum{};
    std::string csv = "-";

    ASIOError reply(DWORD rate) const noexcept {
        const auto entry = std::find(grid.begin(), grid.end(), rate);
        return entry == grid.end() ? ASE_NotPresent : replies[entry - grid.begin()];
    }

    bool rejects(DWORD rate) const noexcept {
        const auto result = reply(rate);
        return maximum && (result == ASE_NoClock || result == ASE_InvalidMode || result == ASE_InvalidParameter);
    }

    static bool includes(DWORD rate) noexcept { return std::find(grid.begin(), grid.end(), rate) != grid.end(); }
};

inline bool rateRejected(ASIOError result) noexcept {
    return result == ASE_InvalidMode || result == ASE_InvalidParameter;
}

inline SupportedRates querySupportedRates(IASIO &driver) {
    SupportedRates rates;
    for (size_t index = 0; index < rates.grid.size(); ++index) {
        const auto rate = rates.grid[index];
        const auto result = driver.canSampleRate(rate);
        rates.replies[index] = result;
        if (result == ASE_OK) {
            rates.csv = rates.maximum ? rates.csv + "," + std::to_string(rate) : std::to_string(rate);
            rates.maximum = rate;
        } else if (!rateRejected(result) && result != ASE_NotPresent && result != ASE_NoClock) {
            check(result, "canSampleRate");
        }
    }
    return rates;
}

inline void reportUnsupportedRate(DWORD rate, unsigned long bits, const SupportedRates &rates) noexcept {
    std::printf("engine unsupported_rate %lu %lu %lu %s\n", rate, bits, rates.maximum, rates.csv.c_str());
    std::fflush(stdout);
}

class FifoOutput {
  public:
    FifoOutput(IASIO &driver, pcm::StereoFifo &fifo, bool notifyOutputReady = false,
               PcmAudit *audit = nullptr, BypassOutput *bypass = nullptr, const OutputGate *gate = nullptr)
        : driver_(driver), fifo_(fifo), notifyOutputReady_(notifyOutputReady), audit_(audit), bypass_(bypass),
          gate_(gate) {}
    FifoOutput(const FifoOutput &) = delete;
    FifoOutput &operator=(const FifoOutput &) = delete;
    ~FifoOutput() { close(); }

    static bool prepareRate(IASIO &driver, IASIO &native, DWORD rate, const SupportedRates &rates = {},
                            const std::function<bool()> &current = {}) {
        if (current && !current()) {
            return false;
        }
        if (rates.rejects(rate)) {
            throw UnsupportedSampleRateError(rate, "canSampleRate: ASIO error " + std::to_string(rates.reply(rate)));
        }
        // An all-NoClock startup query need not be permanent: recheck on the next attempt.
        if (rates.reply(rate) == ASE_NoClock || (rates.maximum && !SupportedRates::includes(rate))) {
            const auto result = native.canSampleRate(rate);
            if (rateRejected(result) ||
                (result == ASE_NoClock && (rates.maximum || hasUsableRateQuery(native, rate)))) {
                throw UnsupportedSampleRateError(rate, "canSampleRate: ASIO error " + std::to_string(result));
            }
            if (result != ASE_NotPresent && result != ASE_NoClock) {
                check(result, "canSampleRate");
            }
            if (current && !current()) {
                return false;
            }
        }
        const auto result = driver.setSampleRate(rate);
        if (result == ASE_NoClock) {
            throw AsioClockUnavailable("setSampleRate");
        }
        if (rateRejected(result)) {
            throw UnsupportedSampleRateError(rate, "setSampleRate: ASIO error " + std::to_string(result));
        }
        check(result, "setSampleRate");
        if (current && !current()) {
            return false;
        }
        verifyRate(driver, rate);
        if (&native != &driver) {
            if (current && !current()) {
                return false;
            }
            verifyRate(native, rate);
        }
        return !current || current();
    }

    size_t prepare(DWORD rate) {
        prepareRate(driver_, driver_, rate);
        return prepare();
    }

    size_t prepare(const std::function<bool()> &current = {}) {
        if (current && !current()) {
            return 0;
        }
        long minimum{}, maximum{}, preferred{}, granularity{};
        check(driver_.getBufferSize(&minimum, &maximum, &preferred, &granularity), "getBufferSize");
        if (preferred <= 0) {
            throw std::runtime_error("Invalid ASIO buffer size");
        }
        frames_ = static_cast<size_t>(preferred);
        for (const auto &output : outputs_) {
            if (current && !current()) {
                return 0;
            }
            ASIOChannelInfo info{};
            info.channel = output.channelNum;
            check(driver_.getChannelInfo(&info), "getChannelInfo");
            if (info.type != ASIOSTInt32LSB) {
                throw std::runtime_error("ASIO output must be Int32LSB");
            }
        }
        if (current && !current()) {
            return 0;
        }
        const auto result = driver_.createBuffers(outputs_.data(), 2, preferred, &callbacks_);
        if (result != ASE_OK) {
            char detail[124]{};
            driver_.getErrorMessage(detail);
            std::fprintf(stderr, "ASIO createBuffers: %s\n", detail);
        }
        check(result, "createBuffers");
        prepared_ = true;
        for (const auto &output : outputs_) {
            for (auto *buffer : output.buffers) {
                std::fill_n(static_cast<std::int32_t *>(buffer), frames_, 0);
            }
        }
        return frames_;
    }

    void checkPcmPrefix() { prefix_.emplace(); }
    const std::optional<PcmPrefix> &pcmPrefix() const noexcept { return prefix_; }

    void start() {
        FifoOutput *idle = nullptr;
        if (!active_.compare_exchange_strong(idle, this)) {
            throw std::runtime_error("An ASIO FIFO stream is already running");
        }
        // A native driver is allowed to invoke bufferSwitch from inside start().
        ownsCallback_ = true;
        started_ = true;
        check(driver_.start(), "ASIO start");
    }

    struct CloseTiming {
        std::chrono::steady_clock::time_point stopped{}, disposed{};
        ASIOError stopResult{}, disposeResult{};
    };

    bool close(CloseTiming *timing = nullptr) noexcept {
        bool success = true;
        if (started_) {
            const auto result = driver_.stop();
            if (timing) {
                timing->stopped = std::chrono::steady_clock::now();
                timing->stopResult = result;
            }
            success = result == ASE_OK;
            started_ = false;
        }
        if (ownsCallback_) {
            active_.store(nullptr);
            ownsCallback_ = false;
        }
        if (prepared_) {
            const auto result = driver_.disposeBuffers();
            if (timing) {
                timing->disposed = std::chrono::steady_clock::now();
                timing->disposeResult = result;
            }
            success = success && result == ASE_OK;
            prepared_ = false;
        }
        return success;
    }

    std::uint64_t callbacks() const noexcept { return callbackCount_.load(std::memory_order_relaxed); }

  private:
    static bool hasUsableRateQuery(IASIO &driver, DWORD requested) noexcept {
        ASIOSampleRate current{};
        return driver.getSampleRate(&current) == ASE_OK && current > 0 && current != requested &&
               driver.canSampleRate(current) == ASE_OK;
    }

    static void verifyRate(IASIO &driver, DWORD rate) {
        ASIOSampleRate current{};
        const auto result = driver.getSampleRate(&current);
        if (result == ASE_NoClock) {
            throw AsioClockUnavailable("getSampleRate");
        }
        check(result, "getSampleRate");
        if (current != rate) {
            throw UnsupportedSampleRateError(
                rate, "Unexpected ASIO sample rate: " + std::to_string(current));
        }
    }

    static void submit(long half, ASIOBool) noexcept {
        if (auto *stream = active_.load(); stream && (half == 0 || half == 1)) {
            auto *left = static_cast<std::int32_t *>(stream->outputs_[0].buffers[half]);
            auto *right = static_cast<std::int32_t *>(stream->outputs_[1].buffers[half]);
            if (!stream->gate_ || stream->gate_->consuming.load(std::memory_order_acquire)) {
                stream->fifo_.read(left, right, stream->frames_);
                if (stream->prefix_) {
                    auto &prefix = *stream->prefix_;
                    const auto count = (std::min)(stream->frames_, prefix.remaining());
                    for (size_t frame = 0; frame < count; ++frame) {
                        prefix.add(left[frame], right[frame]);
                    }
                }
            } else {
                std::fill_n(left, stream->frames_, 0);
                std::fill_n(right, stream->frames_, 0);
            }
            if (stream->bypass_) {
                stream->bypass_->pushDry(left, right, stream->frames_);
            }
            if (stream->audit_) {
                stream->audit_->input(left, right, stream->frames_);
            }
            stream->callbackCount_.fetch_add(1, std::memory_order_relaxed);
            if (stream->notifyOutputReady_) {
                stream->driver_.outputReady();
            }
        }
    }

    static void sampleRateChanged(ASIOSampleRate) noexcept {}
    static long message(long selector, long value, void *, double *) noexcept {
        if (selector == kAsioSelectorSupported) {
            return value == kAsioEngineVersion ? 1 : 0;
        }
        return selector == kAsioEngineVersion ? 2 : 0;
    }

    IASIO &driver_;
    pcm::StereoFifo &fifo_;
    std::array<ASIOBufferInfo, 2> outputs_{{{ASIOFalse, 0, {}}, {ASIOFalse, 1, {}}}};
    ASIOCallbacks callbacks_{submit, sampleRateChanged, message, nullptr};
    size_t frames_ = 0;
    const bool notifyOutputReady_;
    PcmAudit *const audit_;
    BypassOutput *const bypass_;
    const OutputGate *const gate_;
    std::optional<PcmPrefix> prefix_;
    std::atomic<std::uint64_t> callbackCount_{0};
    bool prepared_ = false;
    bool started_ = false;
    bool ownsCallback_ = false;
    inline static std::atomic<FifoOutput *> active_{nullptr};
};
} // namespace bridge::asio
