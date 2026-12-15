// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "format_capture.h"
#include "fifo-drift.h"
#include "host-control.h"
#include "output-target.h"
#include "silence-measurement.h"
#include "vac-calibration.h"

#include <functional>
#include <mutex>
#include <thread>

namespace bridge::asio {
enum class VacAudit { Off, Gain, Bypass };

class VacOutput final : public capture::Sink {
  public:
    VacOutput(IASIO &wrapper, IASIO &native, OutputTarget &target, PcmAudit &audit, BypassOutput *bypass,
              bridge::host::Control &control, std::function<void()> wake, std::chrono::milliseconds delay,
              VacAudit auditMode = VacAudit::Off, bool measureSilence = false, ClockTrial *trial = nullptr,
              const SupportedRates &rates = {}, bool fixture = false)
        : wrapper_(wrapper), native_(native), target_(target), audit_(audit), bypass_(bypass),
          control_(control), wake_(std::move(wake)), delay_(delay), auditMode_(auditMode),
          measureSilence_(measureSilence), trial_(trial), rates_(rates), fixture_(fixture) {}

    ~VacOutput() override { closeOutput(); }

    void begin(const capture::Format &) override { throw std::logic_error("VAC requires the PCM descriptor"); }
    void ready() override { emitWaiting(); }

    void begin(const capture::Route &, std::uint64_t segment, const WAVEFORMATEXTENSIBLE &format) override {
        const auto bits = format.Format.wBitsPerSample;
        const auto valid = format.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE ? format.Samples.wValidBitsPerSample : bits;
        const auto bytes = pcm::sampleBytesFor(bits, valid);
        if (!bytes || format.Format.nChannels != 2) {
            throw std::runtime_error("Unsupported VAC capture format");
        }
        rate_ = format.Format.nSamplesPerSec;
        bits_ = bits;
        validBits_ = valid;
        layout_ = *bytes;
        captureId_ = segment;
        std::printf("vac pcm_format capture=%llu rate=%lu container_bits=%u valid_bits=%u\n",
                    static_cast<unsigned long long>(captureId_), rate_, unsigned(bits), unsigned(valid));
        newSegment(settings());
    }

    void packet(const BYTE *data, UINT32 frames, DWORD flags, std::optional<UINT64> position) override {
        if (const auto current = settings(); producer_->settings != current &&
                                             producer_->rateAccepted.load(std::memory_order_acquire) &&
                                             !producer_->unsupportedRate.load(std::memory_order_acquire)) {
            // A FIFO-only change retains the rate already negotiated for this capture.
            newSegment(current, true);
        }
        auto &segment = *producer_;
        if (!segment.sourcePacketSeen) {
            segment.sourcePacketSeen = true;
            traceOutput(segment, "first_capture_packet");
        }
        if (segment.awaitingClock.load(std::memory_order_acquire)) {
            wake_();
            return;
        }
        if (segment.discardPreClockWarmup.exchange(false, std::memory_order_acq_rel)) {
            segment.fifo.discardWarmup();
            segment.capturePrefix = {};
        }
        if (!segment.published) {
            segment.warmupReceived += frames;
        }
        if (segment.unsupportedRate.load(std::memory_order_acquire) || segment.warmupFailure) {
            return;
        }
        if (fixture_) {
            const auto width = pcm::sampleWidth(layout_);
            const auto count = (std::min)(size_t(frames), segment.capturePrefix.remaining());
            for (size_t frame = 0; frame < count; ++frame) {
                const auto *pair = data ? data + frame * 2 * width : nullptr;
                segment.capturePrefix.add(pair ? pcm::expand(pair, layout_) : 0,
                                          pair ? pcm::expand(pair + width, layout_) : 0);
            }
        }
        if (measureSilence_) {
            segment.measurement.packet(data, frames, flags, 2 * pcm::sampleWidth(layout_));
        }
        segment.discontinuities += (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
        segment.timestampErrors += (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0;
        if (segment.published) {
            segment.fifo.write(data, frames, layout_);
        } else {
            const auto previousFill = segment.fifo.warmupFill();
            if (!segment.fifo.warmup(data, frames, layout_)) {
                failWarmup(segment, "packet_capacity", frames);
                return;
            }
            if (previousFill == 0) {
                traceOutput(segment, "first_fifo_packet");
            }
            const auto period = segment.startedPeriod.load(std::memory_order_acquire);
            const auto prefill = (std::max)(segment.prefill, period);
            if (prefill > segment.capacity || period > segment.capacity - prefill) {
                failWarmup(segment, "prefill_capacity", frames);
                return;
            }
            if (period && segment.rateAccepted.load(std::memory_order_acquire) &&
                segment.gate.firstCallbackNs.load(std::memory_order_acquire) &&
                segment.fifo.warmupFill() >= prefill) {
                if (!segment.fifo.publishWarmup(period)) {
                    failWarmup(segment, "period_reserve", frames);
                    return;
                }
                segment.warmupKept = segment.fifo.fill();
                segment.overrunsBeforeFirstCallback = segment.fifo.stats().overruns;
                segment.published = true;
                const auto readyNs = stamp();
                segment.gate.ready.store(true, std::memory_order_release);
                traceOutput(segment, "prefill_ready", readyNs);
            }
        }
        const auto now = std::chrono::steady_clock::now();
        const auto stats = segment.fifo.stats();
        const auto fill = segment.published ? stats.written - stats.read : segment.fifo.warmupFill();
        const auto playback = segment.published ? target_.playbackFrames() : 0;
        constexpr auto invalidPosition = AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY | AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR;
        if (playback && position && !(flags & invalidPosition) &&
            stats.underruns == segment.driftUnderruns && stats.overruns == segment.driftOverruns) {
            segment.drift.sample(now, fill, *position + frames, playback);
        } else {
            segment.drift.reset();
        }
        segment.driftUnderruns = stats.underruns;
        segment.driftOverruns = stats.overruns;
        if (trial_) {
            trial_->sample(now, fill, position ? std::optional<std::uint64_t>{*position + frames} : std::nullopt,
                           playback, flags, stats.underruns, stats.overruns);
        }
        if (measureSilence_) {
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            std::printf("vac drift_sample %lld %llu %llu %llu %u %llu %llu %d\n", static_cast<long long>(ns),
                        static_cast<unsigned long long>(fill),
                        static_cast<unsigned long long>(position ? *position + frames : 0),
                        static_cast<unsigned long long>(playback), static_cast<unsigned>(flags),
                        static_cast<unsigned long long>(stats.underruns), static_cast<unsigned long long>(stats.overruns),
                        position.has_value());
        }
        if (now >= nextReport_) {
            traceFirstCallbacks(segment);
            reportEngine(segment, frames);
            nextReport_ = now + bridge::host::telemetryInterval;
        }
    }

    void end() noexcept override {
        if (producer_) {
            retire();
            publish(nullptr);
            emitWaiting();
        }
        packetReleased();
    }

    void vacCounters(const vac::CableCounterDelta &delta) noexcept override {
        vacPeriodMs_ = delta.periodMs;
        if (producer_) {
            producer_->vacCounters.add(delta);
        }
    }

    void packetReleased() noexcept override {
        if (!retired_) {
            return;
        }
        const auto &segment = *retired_;
        const auto stats = segment.fifo.stats();
        if (measureSilence_) {
            segment.measurement.report();
        }
        if (auditMode_ != VacAudit::Off && (stats.underruns || stats.overruns || segment.discontinuities ||
                                            segment.timestampErrors || segment.warmupFailure)) {
            fifoFailed_ = true;
        }
        const auto unsupported = segment.unsupportedRate.load(std::memory_order_acquire);
        const auto discarded = segment.warmupFailure ? segment.warmupReceived : 0;
        const auto superseded =
            !segment.published && !segment.warmupFailure && !unsupported ? segment.warmupReceived : 0;
        std::printf(
            "vac fifo capture=%llu output=%llu startup_received_frames=%llu startup_retained_frames=%llu "
            "startup_discarded_frames=%llu overruns_before_first_callback=%llu underruns=%llu "
            "overruns=%llu discontinuities=%u timestamp_errors=%u superseded_frames=%llu "
            "unsupported_frames=%llu startup_failure=%s vac_period_ms=%u vac_overflows=%llu vac_underflows=%llu\n",
            segment.captureId, segment.id, static_cast<unsigned long long>(segment.warmupReceived),
            static_cast<unsigned long long>(segment.warmupKept), static_cast<unsigned long long>(discarded),
            static_cast<unsigned long long>(segment.overrunsBeforeFirstCallback),
            static_cast<unsigned long long>(stats.underruns), static_cast<unsigned long long>(stats.overruns),
            segment.discontinuities, segment.timestampErrors, static_cast<unsigned long long>(superseded),
            static_cast<unsigned long long>(unsupported && !segment.warmupFailure ? segment.warmupReceived
                                                                                  : 0),
            segment.warmupFailure ? segment.warmupFailure : "-", segment.vacCounters.periodMs,
            static_cast<unsigned long long>(segment.vacCounters.overflows),
            static_cast<unsigned long long>(segment.vacCounters.underflows));
        retired_.reset();
    }

    std::chrono::milliseconds finalCaptureTime() const noexcept override { return {}; }

    void status(const capture::Notice &notice) override {
        constexpr const char *states[]{"waiting", "pb_zero", "recording_stop", "recording_release", "rc_zero",
                                       "first_packet", "blocked", "current_mismatch", "formats_match",
                                       "clock_applied", "clock_error", "pb_paused", "pb_observed",
                                       "recording_open", "recording_close_begin", "unsupported_input_format",
                                       "multiple_playback_streams", "wavert_buffer", "wavert_discontinuity"};
        static_assert(std::size(states) == static_cast<size_t>(capture::State::WaveRtDiscontinuity) + 1);
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(notice.time.time_since_epoch()).count();
        std::printf("vac %s capture=%llu ns=%lld %.*ls\n", states[static_cast<size_t>(notice.state)],
                    static_cast<unsigned long long>(notice.segment), static_cast<long long>(ns),
                    static_cast<int>(notice.detail.size()), notice.detail.empty() ? L"" : notice.detail.data());
        if (notice.state == capture::State::CurrentMismatch) {
            const auto *current = notice.currentFormat;
            const auto *playback = notice.playbackFormat;
            const auto validBits = [](const WAVEFORMATEX *format) -> unsigned {
                if (!format) {
                    return 0;
                }
                return format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22
                           ? reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(format)->Samples.wValidBitsPerSample
                           : format->wBitsPerSample;
            };
            const auto currentValid = validBits(current);
            const auto playbackValid = playback ? validBits(playback) : bits_;
            std::printf("vac format_warning %lu %u %u %lu %u",
                        current ? current->nSamplesPerSec : 0UL,
                        current ? unsigned(current->wBitsPerSample) : 0U,
                        current ? unsigned(current->nChannels) : 0U,
                        playback ? playback->nSamplesPerSec : rate_,
                        playback ? unsigned(playback->wBitsPerSample) : bits_);
            if ((current && currentValid != current->wBitsPerSample) ||
                (playback && playbackValid != playback->wBitsPerSample)) {
                std::printf(" %u %u", currentValid, playbackValid);
            }
            std::putchar('\n');
        }
        std::fflush(stdout);
    }

    // Called on the STA. The producer only holds the mutex while publishing a pointer.
    void dispatch() {
        auto next = desired();
        const bool retryClock = next && next == active_ && next->awaitingClock.load(std::memory_order_acquire);
        if (next == active_ && (!retryClock || std::chrono::steady_clock::now() < clockRetryAt_)) {
            return;
        }
        if (!retryClock) {
            closeOutput();
        }
        if (failed_) {
            throw std::runtime_error("Could not close the previous VAC ASIO output");
        }
        next = desired();
        if (!next) {
            return;
        }
        active_ = next;
        const auto current = [&] {
            const auto latest = desired();
            return latest && latest->id == next->id && !next->retired.load(std::memory_order_acquire);
        };
        if (next->unsupportedRate.load(std::memory_order_acquire)) {
            return;
        }
        if (!next->rateAccepted.load(std::memory_order_acquire)) {
            traceOutput(*next, "rate_begin");
            try {
                if (!FifoOutput::prepareRate(wrapper_, native_, next->rate, rates_, current)) {
                    closeSuperseded(*next);
                    return;
                }
            } catch (const AsioClockUnavailable &error) {
                if (current()) {
                    clockRetryAt_ = std::chrono::steady_clock::now() + asioClockRetryInterval;
                    next->discardPreClockWarmup.store(true, std::memory_order_release);
                    if (!next->awaitingClock.exchange(true, std::memory_order_acq_rel)) {
                        std::printf("vac asio_clock_unavailable rate=%lu operation=%s result=%ld\n",
                                    next->rate, error.what(), static_cast<long>(ASE_NoClock));
                        std::puts("engine asio_no_clock");
                        std::fflush(stdout);
                    }
                }
                return;
            } catch (const UnsupportedSampleRateError &error) {
                if (!current()) {
                    closeSuperseded(*next);
                    return;
                }
                next->unsupportedRate.store(true, std::memory_order_release);
                next->awaitingClock.store(false, std::memory_order_release);
                reject(*next, error.what());
                return;
            }
            traceOutput(*next, "rate_end");
            next->rateAccepted.store(true, std::memory_order_release);
            next->awaitingClock.store(false, std::memory_order_release);
        }
        if (delay_.count()) {
            std::printf("vac asio_delay capture=%llu output=%llu ns=%lld ms=%lld\n", next->captureId, next->id,
                        stamp(), static_cast<long long>(delay_.count()));
            std::fflush(stdout);
            std::this_thread::sleep_for(delay_);
        }
        if (!current()) {
            closeSuperseded(*next);
            return;
        }
        target_.setGate(&active_->gate);
        output_.emplace(wrapper_, active_->fifo, true, &audit_, bypass_, &active_->gate);
        if (fixture_) {
            output_->checkPcmPrefix();
        }
        traceOutput(*active_, "buffers_begin");
        const auto period = output_->prepare(current);
        traceOutput(*active_, "buffers_end");
        if (!period || !current()) {
            closeSuperseded(*next);
            return;
        }
        traceOutput(*active_, "start_begin");
        output_->start();
        traceOutput(*active_, "start_end");
        if (!current()) {
            closeSuperseded(*next);
            return;
        }
        ASIOSampleRate actual{};
        const auto rateResult = native_.getSampleRate(&actual);
        if (!current()) {
            closeSuperseded(*next);
            return;
        }
        check(rateResult, "Read native ASIO rate");
        if (actual != active_->rate) {
            throw std::runtime_error("The native ASIO rate differs from VAC Playback");
        }
        active_->startedPeriod.store(period, std::memory_order_release);
        std::printf("vac asio_started capture=%llu output=%llu rate=%lu period=%zu\n",
                    active_->captureId, active_->id, active_->rate, period);
        target_.reportStreamFormat(active_->rate, active_->bits, active_->validBits);
        const auto leftType = target_.nativeType(0);
        const auto rightType = target_.nativeType(1);
        std::printf("vac asio_native_format capture=%llu output=%llu rate=%lu period=%zu "
                    "left_channel=%ld left_type=%ld left_name=%s left_bytes=%zu "
                    "right_channel=%ld right_type=%ld right_name=%s right_bytes=%zu\n",
                    active_->captureId, active_->id, active_->rate, period, target_.physicalChannel(0),
                    leftType, nativeSampleName(leftType), nativeSampleBytes(leftType),
                    target_.physicalChannel(1), rightType, nativeSampleName(rightType),
                    nativeSampleBytes(rightType));
        std::fflush(stdout);
    }

    void closeOutput() noexcept {
        if (!active_) {
            return;
        }
        traceOutput(*active_, "close_begin");
        FifoOutput::CloseTiming closeTiming;
        failed_ |= output_ && !output_->close(&closeTiming);
        target_.reportCallbacks(true);
        const auto closed = stamp();
        target_.setGate(nullptr);
        const auto callbacks = output_ ? output_->callbacks() : 0;
        // The producer never writes a retired segment. During stale preparation it may
        // still be finishing retirement, in which case it will report the FIFO itself.
        const auto first = active_->gate.firstCallbackNs.load();
        const auto consumed = active_->retired.load(std::memory_order_acquire) ? active_->fifo.stats().read : 0;
        if (consumed && output_ && output_->pcmPrefix()) {
            reportPrefix(*active_, *output_->pcmPrefix());
        }
        output_.reset();
        if (auditMode_ != VacAudit::Off && active_->startedPeriod.load(std::memory_order_acquire)) {
            reportAudit(*active_, callbacks);
        }
        if (closeTiming.stopped.time_since_epoch().count()) {
            traceOutput(*active_, "stop_end", stamp(closeTiming.stopped), closeTiming.stopResult);
        }
        if (closeTiming.disposed.time_since_epoch().count()) {
            traceOutput(*active_, "dispose_end", stamp(closeTiming.disposed), closeTiming.disposeResult);
        }
        traceFirstCallbacks(*active_);
        std::printf("vac asio_closed capture=%llu output=%llu first_callback_ns=%lld callbacks=%llu "
                    "fifo_consumed_frames=%llu native_bytes=%llu native_nonzero_bytes=%llu ns=%lld\n",
                    active_->captureId, active_->id, static_cast<long long>(first),
                    static_cast<unsigned long long>(callbacks),
                    static_cast<unsigned long long>(consumed),
                    static_cast<unsigned long long>(callbacks ? audit_.nativeCheckedBytes() : 0),
                    static_cast<unsigned long long>(callbacks ? audit_.nativeNonzeroBytes() : 0), closed);
        std::fflush(stdout);
        ran_ |= consumed != 0;
        active_.reset();
    }

    bool passed() const noexcept { return ran_ && !failed_ && !warmupFailed_ && !fixtureFailed_; }
    bool auditPassed() const noexcept {
        return !fifoFailed_ && !auditFailed_ && auditSegments_ == auditFormats.size() && activeFrames_ >= 1'100'000;
    }

  private:
    static constexpr std::array<std::pair<DWORD, unsigned>, 3> auditFormats{{{96000, 24}, {44100, 16}, {96000, 24}}};

    struct Segment {
        Segment(unsigned long long capture, unsigned long long output, DWORD hz, unsigned bitCount, unsigned validBitCount,
                LONG value, size_t cap, size_t fill)
            : fifo(cap), captureId(capture), id(output), capacity(cap), prefill(fill), rate(hz),
              bits(bitCount), validBits(validBitCount), settings(value) {}

        pcm::StereoFifo fifo;
        const unsigned long long captureId, id;
        const size_t capacity, prefill;
        std::uint64_t driftUnderruns{}, driftOverruns{};
        std::atomic<size_t> startedPeriod{};
        std::uint64_t warmupReceived{}, warmupKept{}, overrunsBeforeFirstCallback{};
        const char *warmupFailure{};
        PcmPrefix capturePrefix;
        OutputGate gate;
        SilenceMeasurement measurement;
        FifoDrift drift;
        const DWORD rate;
        const unsigned bits, validBits;
        const LONG settings;
        unsigned discontinuities{}, timestampErrors{};
        vac::CableCounterDelta vacCounters;
        std::atomic<bool> firstCallbackReported{}, firstFifoCallbackReported{};
        std::atomic<bool> retired{}, unsupportedRate{}, rateAccepted{}, awaitingClock{}, discardPreClockWarmup{};
        bool published{}, sourcePacketSeen{};
    };

    void closeSuperseded(const Segment &segment) {
        std::printf("vac asio_superseded capture=%llu output=%llu ns=%lld\n", segment.captureId, segment.id,
                    stamp());
        std::fflush(stdout);
        closeOutput();
        if (failed_) {
            throw std::runtime_error("Could not close the superseded VAC ASIO output");
        }
    }

    void failWarmup(Segment &segment, const char *reason, UINT32 frames) noexcept {
        segment.warmupFailure = reason;
        warmupFailed_ = true;
        std::printf("vac fifo_startup_failed capture=%llu output=%llu reason=%s received_frames=%llu "
                    "packet_frames=%u queued_frames=%zu\n",
                    segment.captureId, segment.id, reason,
                    static_cast<unsigned long long>(segment.warmupReceived), frames,
                    segment.fifo.warmupFill());
        std::fflush(stdout);
    }

    void reportPrefix(const Segment &segment, const PcmPrefix &output) noexcept {
        const auto &capture = segment.capturePrefix;
        const bool complete = !capture.remaining() && !output.remaining();
        const bool match = capture.hash == output.hash && capture.nonzero == output.nonzero;
        fixtureFailed_ |= complete && !match;
        std::printf("vac fixture_pcm capture=%llu output=%llu verdict=%s captured=%zu consumed=%zu "
                    "capture_nonzero=%zu asio_nonzero=%zu capture_hash=%016llx asio_hash=%016llx\n",
                    segment.captureId, segment.id, complete ? (match ? "match" : "mismatch") : "incomplete",
                    capture.frames, output.frames, capture.nonzero, output.nonzero,
                    static_cast<unsigned long long>(capture.hash),
                    static_cast<unsigned long long>(output.hash));
    }

    static void traceOutput(const Segment &segment, const char *phase,
                            long long ns = stamp(std::chrono::steady_clock::now()),
                            ASIOError result = ASE_OK) noexcept {
        std::printf("vac output_stage capture=%llu output=%llu phase=%s ns=%lld rate=%lu prefill_frames=%zu result=%ld\n",
                    segment.captureId, segment.id, phase, ns, segment.rate, segment.prefill, result);
        std::fflush(stdout);
    }

    static void traceFirstCallbacks(Segment &segment) noexcept {
        const auto first = segment.gate.firstCallbackNs.load(std::memory_order_acquire);
        if (first && !segment.firstCallbackReported.exchange(true)) {
            traceOutput(segment, "first_callback", first);
        }
        const auto firstFifo = segment.gate.firstFifoCallbackNs.load(std::memory_order_acquire);
        if (firstFifo && !segment.firstFifoCallbackReported.exchange(true)) {
            traceOutput(segment, "first_fifo_callback", firstFifo);
        }
    }

    void reportAudit(const Segment &segment, std::uint64_t callbacks) noexcept {
        const auto period = segment.startedPeriod.load(std::memory_order_acquire);
        const auto &stats = audit_.stats();
        const bool matched = auditSegments_ < auditFormats.size() &&
                             auditFormats[auditSegments_] == std::pair{segment.rate, segment.bits};
        const bool valid = matched && audit_.aligned() && callbacks == audit_.blocks() &&
                           stats.activeFrames > period && stats.maxError == 0 &&
                           audit_.nativeNonzeroBytes() == 0 &&
                           audit_.nativeCheckedBytes() == (callbacks + 2) * target_.nativeBytesPerPeriod() &&
                           audit_.bypassedBlocks() == 0;
        ++auditSegments_;
        activeFrames_ += stats.activeFrames;
        auditFailed_ |= !valid;
        std::printf("vac pcm_audit capture=%llu rate=%lu bits=%u latency_periods=%u paired_frames=%llu "
                    "active_frames=%llu different_bits=%llu max_error_lsb=%u passed=%d\n",
                    segment.captureId, segment.rate, segment.bits, audit_.latencyPeriods(),
                    static_cast<unsigned long long>(audit_.blocks() * period),
                    static_cast<unsigned long long>(stats.activeFrames),
                    static_cast<unsigned long long>(stats.differentBits), stats.maxError, valid);
    }

    LONG settings() const noexcept { return InterlockedCompareExchange(&control_.fifoSettings, 0, 0); }

    static void emitWaiting() noexcept {
        std::puts("engine waiting");
        std::fflush(stdout);
    }

    void reject(const Segment &segment, const char *detail) const noexcept {
        std::printf("vac asio_unsupported_rate capture=%llu output=%llu rate=%lu %s\n",
                    segment.captureId, segment.id, segment.rate, detail);
        reportUnsupportedRate(segment.rate, segment.bits, rates_);
    }

    void reportEngine(const Segment &segment, UINT32 frames) const {
        const auto stats = segment.fifo.stats();
        const auto period = segment.startedPeriod.load(std::memory_order_acquire);
        char driftText[32] = "-";
        if (const auto ppm = segment.drift.ppm(rate_); stats.read && ppm) {
            std::snprintf(driftText, sizeof(driftText), "%.1f", *ppm);
        }
        char time[48]{};
        if (stats.read) {
            std::snprintf(time, sizeof(time), " ns=%lld", stamp());
        }
        std::printf("engine %s %lu %u %zu %u %zu %zu %llu %llu %llu %llu %llu %s%s\n",
                    stats.read ? "running" : "buffering", rate_, bits_, period, frames, segment.capacity,
                    (std::max)(segment.prefill, period),
                    static_cast<unsigned long long>(
                        segment.published ? segment.fifo.fill() : segment.fifo.warmupFill()),
                    static_cast<unsigned long long>(stats.minFill),
                    static_cast<unsigned long long>(stats.maxFill), static_cast<unsigned long long>(stats.underruns),
                    static_cast<unsigned long long>(stats.overruns), driftText, time);
        std::fflush(stdout);
    }

    static long long stamp(std::chrono::steady_clock::time_point time = std::chrono::steady_clock::now()) noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    }

    void newSegment(LONG settingsValue, bool rateAccepted = false) {
        const auto capacityMs = static_cast<unsigned>(settingsValue) >> 16;
        const auto prefillMs = static_cast<unsigned>(settingsValue) & 0xffff;
        if (capacityMs < 20 || capacityMs > 1000 || prefillMs < 5 || prefillMs > capacityMs - 15) {
            throw std::runtime_error("Invalid FIFO configuration");
        }
        const auto frames = [this](unsigned ms) { return (size_t(rate_) * ms + 999) / 1000; };
        auto next = std::make_shared<Segment>(captureId_, ++outputId_, rate_, bits_, validBits_, settingsValue,
                                              frames(capacityMs), frames(prefillMs));
        next->vacCounters.periodMs = vacPeriodMs_;
        const bool unsupported = !rateAccepted && rates_.rejects(rate_);
        next->unsupportedRate.store(unsupported, std::memory_order_relaxed);
        next->rateAccepted.store(rateAccepted, std::memory_order_relaxed);
        if (producer_) {
            retire();
        }
        producer_ = std::move(next);
        nextReport_ = {};
        publish(producer_);
        if (unsupported) {
            const auto detail = "canSampleRate: ASIO error " + std::to_string(rates_.reply(rate_));
            reject(*producer_, detail.c_str());
        }
    }

    void retire() noexcept {
        auto &segment = *producer_;
        segment.gate.ready.store(false, std::memory_order_release);
        segment.retired.store(true, std::memory_order_release);
        retired_ = std::move(producer_);
    }

    void publish(std::shared_ptr<Segment> next) noexcept {
        {
            const std::lock_guard lock(mutex_);
            next.swap(desired_);
        }
        wake_();
    }

    std::shared_ptr<Segment> desired() {
        const std::lock_guard lock(mutex_);
        return desired_;
    }

    IASIO &wrapper_, &native_;
    OutputTarget &target_;
    PcmAudit &audit_;
    BypassOutput *const bypass_;
    bridge::host::Control &control_;
    const std::function<void()> wake_;
    const std::chrono::milliseconds delay_;
    const VacAudit auditMode_;
    const bool measureSilence_;
    ClockTrial *const trial_;
    const SupportedRates rates_;
    std::chrono::steady_clock::time_point clockRetryAt_{};
    const bool fixture_;
    std::mutex mutex_;
    std::shared_ptr<Segment> desired_;
    std::shared_ptr<Segment> producer_;
    std::shared_ptr<Segment> retired_;
    std::shared_ptr<Segment> active_;
    std::optional<FifoOutput> output_;
    DWORD rate_{};
    unsigned bits_{}, validBits_{}, vacPeriodMs_{};
    std::chrono::steady_clock::time_point nextReport_{};
    pcm::SampleBytes layout_{};
    unsigned long long captureId_{}, outputId_{};
    bool failed_{}, fixtureFailed_{}, ran_{};
    bool auditFailed_{};
    std::atomic<bool> fifoFailed_{}, warmupFailed_{};
    size_t auditSegments_{};
    std::uint64_t activeFrames_{};
};
} // namespace bridge::asio
