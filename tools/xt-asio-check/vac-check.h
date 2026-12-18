// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "pcm_fixture.h"
#include "test-target.h"
#include "vac_capture.h"
#include "vac-output.h"
#include "vac_wavert_capture.h"

#include <future>

namespace bridge::asio {
inline void requireVac(bool valid, const char *message) {
    if (!valid) {
        throw std::runtime_error(message);
    }
}

inline void verifyVacEarlyPackets(DWORD previousRate, DWORD nextRate, unsigned prefillMs,
                                  bool supersede = false, WORD containerBits = 24, WORD validBits = 24) {
    using namespace std::chrono_literals;
    TestTarget native(ASIOSTInt32LSB);
    PcmAudit audit(false, false);
    OutputTarget target(native, audit, 0, nullptr, OutputMode::Audible);
    bridge::host::Control control{bridge::host::packFifo(1000, prefillMs)};
    VacOutput output(
        target, native, target, audit, nullptr, control, [] {}, 0ms, VacAudit::Off, false, nullptr, {}, true);
    const capture::Route route{capture::Backend::Vac, L"test"};
    const pcm::fixture::Format signal{nextRate, 24};
    const auto prefill = nextRate * prefillMs / 1000;
    const size_t period = nextRate == 96000 ? 1024 : 512;
    std::vector<Frame> block(period);
    const auto width = containerBits / 8U;
    std::vector<BYTE> input(static_cast<size_t>(prefill) * 2 * width);
    std::vector<pcm::StereoFrame> reference(prefill);
    const unsigned generation = supersede ? 3 : 2;
    auto *destination = input.data();
    for (size_t frame = 0; frame < reference.size(); ++frame) {
        reference[frame] = signal.expected(generation, frame);
        for (auto &sample : reference[frame]) {
            auto word = std::bit_cast<std::uint32_t>(sample);
            if (validBits == 32) {
                word |= 0x53U;
                sample = std::bit_cast<std::int32_t>(word);
            }
            if (containerBits == 24) {
                word >>= 8;
            }
            for (unsigned byte = 0; byte < width; ++byte) {
                *destination++ = static_cast<BYTE>(word >> (byte * 8));
            }
        }
    }
    const auto send = [&](UINT32 start, UINT32 count) {
        output.packet(input.data() + size_t(start) * 2 * width, count, 0, {});
        output.packetReleased();
    };
    output.begin(route, 1, wasapi::pcm(previousRate, 24, 24));
    output.dispatch();
    output.end();
    native.startCapture = block;
    TestTarget::StopBarrier barrier;
    native.stopBarrier = &barrier;
    auto producer = std::async(std::launch::async, [&] {
        requireVac(barrier.entered.try_acquire_for(5s), "ASIO stop barrier was not entered");
        if (supersede) {
            output.begin(route, 2, wasapi::pcm(48000, 24, 24));
            constexpr UINT32 abandoned = 2048;
            std::array<BYTE, abandoned * 6> oldPcm{};
            pcm::fixture::Format{48000, 24}.pack(oldPcm.data(), 2, 0, abandoned);
            output.packet(oldPcm.data(), abandoned, 0, {});
            output.end();
        }
        output.begin(route, generation, wasapi::pcm(nextRate, containerBits, validBits));
        send(0, prefill - 256);
        barrier.resume.release();
    });
    output.dispatch();
    producer.get();
    requireVac(native.bufferCreations == 2 && native.sampleRateSets == 2,
               "A superseded generation must not configure the driver");
    const auto silent = [&] {
        return std::ranges::all_of(block, [](const Frame &frame) { return frame == Frame{}; });
    };
    requireVac(silent(), "VAC inline ASIOStart callback must be silent");
    CallbackTiming timing;
    send(prefill - 256, 255);
    native.tick(0, block, timing);
    requireVac(silent(), "VAC must wait for the full prefill");
    send(prefill - 1, 1);
    for (size_t offset = 0; offset + period <= prefill; offset += period) {
        native.tick((offset / period) % 2, block, timing);
        for (size_t index = 0; index < block.size(); ++index) {
            const auto expected = reference[offset + index];
            requireVac(block[index] == std::bit_cast<Frame>(expected),
                       "VAC early PCM missing or out of order");
        }
    }
    output.end();
    output.dispatch();
    requireVac(output.passed(), "VAC transition did not preserve early PCM");
    std::printf("verified_vac_early_pcm from=%lu to=%lu prefill_ms=%u frames=%zu superseded=%d "
                "container_bits=%u valid_bits=%u\n",
                previousRate, nextRate, prefillMs, prefill / period * period, supersede,
                unsigned(containerBits), unsigned(validBits));
}

inline void verifyWarmupFailure(bool vac, unsigned capacityMs, UINT32 frames, const char *reason) {
    using namespace std::chrono_literals;
    TestTarget native(ASIOSTInt32LSB);
    PcmAudit audit(false, false);
    OutputTarget target(native, audit, 0, nullptr, OutputMode::Audible);
    bridge::host::Control control{bridge::host::packFifo(capacityMs, 5)};
    VacOutput wave(target, native, target, audit, nullptr, control, [] {}, 0ms);
    HiFiOutput hifi(target, native, target, audit, control);
    auto &output = vac ? static_cast<StreamOutput &>(wave) : static_cast<StreamOutput &>(hifi);
    const capture::Route route{vac ? capture::Backend::Vac : capture::Backend::HiFiEtw, L"test"};
    const auto format = wasapi::pcm(48000, 24, 24);
    const auto signal = pcm::fixture::Format{48000, 24};
    std::vector<BYTE> input(static_cast<size_t>(frames) * 6);
    signal.pack(input.data(), 1, 0, frames);
    output.begin(route, 1, format);
    std::array<Frame, 512> block{};
    native.startCapture = block;
    output.dispatch();
    output.packet(input.data(), frames, 0, {});
    output.packet(input.data(), 1, 0, {});
    CallbackTiming timing;
    native.tick(0, block, timing);
    requireVac(std::ranges::all_of(block, [](const Frame &frame) { return frame == Frame{}; }),
               "VAC warmup failure must keep the ASIO gate closed");
    output.end();
    output.dispatch();
    InterlockedExchange(&control.fifoSettings, bridge::host::packFifo(1000, 5));
    output.begin(route, 2, format);
    output.dispatch();
    output.packet(input.data(), 512, 0, {});
    native.tick(1, block, timing);
    const auto expected = signal.expected(1, 0);
    requireVac(block.front() == std::bit_cast<Frame>(expected), "VAC did not recover on the next generation");
    output.end();
    output.dispatch();
    requireVac(!output.passed(), "VAC session with a warmup failure must fail transparency");
    std::printf("verified_vac_warmup_failure case=%s capacity_ms=%u rejected_frames=%u recovered=1\n", reason,
                capacityMs, frames + 1);
}

// The owner is deliberately blocked inside ASIO::start until capture releases
// three packets. Unlike a sleep-based test this proves progress and ordering.
inline void verifyDeferredStart(bool vac, bool replace, bool cancel = false) {
    using namespace std::chrono_literals;
    TestTarget native(ASIOSTInt32LSB);
    PcmAudit audit(false, false);
    OutputTarget target(native, audit, 0, nullptr, OutputMode::Audible);
    host::Control control{host::packFifo(100, 5)};
    VacOutput wave(target, native, target, audit, nullptr, control, [] {}, 0ms);
    HiFiOutput hifi(target, native, target, audit, control);
    auto &out = vac ? static_cast<StreamOutput &>(wave) : static_cast<StreamOutput &>(hifi);
    const capture::Route route{vac ? capture::Backend::Vac : capture::Backend::HiFiEtw, L"fixture"};
    const auto begin = [&](unsigned id, DWORD rate) { out.begin(route, id, wasapi::pcm(rate, 16, 16)); };
    std::array<Frame, 512> block{};
    native.startCapture = block;
    TestTarget::StopBarrier barrier;
    native.startBarrier = &barrier;
    auto send = [&](short value) {
        std::array<short, 1024> samples{};
        samples.fill(value);
        out.packet(reinterpret_cast<const BYTE *>(samples.data()), 512, 0, {});
        out.captureReleased(1us);
        out.packetReleased();
    };
    begin(1, 48000);
    const auto armed = out.captureReadyEvent();
    requireVac(vac ? !armed : armed && WaitForSingleObject(armed, 0) == WAIT_TIMEOUT,
               "Unexpected capture readiness before buffer preparation");
    auto reader = std::async(std::launch::async, [&] {
        requireVac(barrier.entered.try_acquire_for(5s), "No ASIO startup request");
        requireVac(!armed || WaitForSingleObject(armed, 0) == WAIT_OBJECT_0, "Capture blocked on ASIO start");
        send(1);
        send(2);
        send(3);
        if (replace || cancel) {
            out.end();
            if (replace) {
                begin(2, 44100);
            }
        }
        barrier.resume.release();
    });
    out.dispatch();
    reader.get();
    out.dispatch();
    requireVac(native.bufferCreations == (replace ? 2U : 1U), "Unexpected generation count");
    requireVac(std::ranges::all_of(block, [](const Frame &v) { return v == Frame{}; }), "Early PCM escaped");
    if (cancel) {
        requireVac(!out.passed(), "Cancelled segment consumed audio");
        begin(3, 48000);
        out.dispatch();
        out.end(); // stop after start, before prefill
        out.dispatch();
        requireVac(!out.passed() && native.bufferCreations == 2, "Stop during prefill");
        begin(4, 48000);
        out.dispatch();
        requireVac(native.bufferCreations == 3, "Same endpoint restart");
    }
    send(4);
    CallbackTiming timing;
    for (unsigned i = (replace || cancel) ? 4 : 1; i <= 4; ++i) {
        native.tick(i % 2, block, timing);
        requireVac(std::ranges::all_of(block, [i](const Frame &v) {
            return v[0] == (i << 16) && v[1] == (i << 16);
        }), "Missing or stale PCM after delayed ASIO start");
    }
    out.end();
    out.dispatch();
    requireVac(out.passed(), "Delayed startup failed");
    std::printf("verified_deferred_start backend=%s replaced=%d cancelled=%d packets_released=3\n",
                vac ? "vac" : "hifi", replace, cancel);
}

inline int verifyVacCore() {
    for (bool vac : {true, false}) {
        verifyDeferredStart(vac, false);
        verifyDeferredStart(vac, true);
        verifyDeferredStart(vac, false, true);
    }
    using namespace std::chrono_literals;
    const auto now = Clock::time_point{};
    vac::PollCadence cadence;
    requireVac(cadence.interval(now) == 20ms && !cadence.observe(1, now) && cadence.interval(now) == 1ms,
               "VAC active cadence");
    const auto afterSlowPoll = now + 3800us;
    requireVac(now + 1ms < afterSlowPoll && cadence.nextPoll(afterSlowPoll, {}) == afterSlowPoll + 1ms &&
                   cadence.nextPoll(afterSlowPoll, now + 2ms) == afterSlowPoll + 1ms &&
                   cadence.nextPoll(afterSlowPoll, afterSlowPoll + 400us) == afterSlowPoll + 400us,
               "VAC slow poll must leave time to wait for a packet; clamp only future retries");
    requireVac(cadence.observe(0, now) && !cadence.observe(0, now + 500ms) &&
                   cadence.interval(now + 749ms) == 1ms && cadence.interval(now + 750ms) == 20ms &&
                   !cadence.observe(1, now + 751ms) && cadence.interval(now + 751ms) == 1ms,
               "VAC idle hysteresis");

    cadence.unavailable();
    cadence.keepFast(now);
    requireVac(cadence.interval(now + 749ms) == 1ms && cadence.interval(now + 750ms) == 20ms,
               "VAC fast cadence after a paused Playback");
    requireVac(cadence.nextPoll(now + 751ms, {}) == now + 771ms, "VAC hysteresis uses the completion time");

    using capture::classifyWaveRtPosition;
    using capture::WaveRtGap;
    constexpr auto wrapped = classifyWaveRtPosition(90, 10, 100, false, false, false);
    requireVac(wrapped.gap == WaveRtGap::None && wrapped.deltaBytes == 20 && !wrapped.absolute,
               "VAC normal modulo wrap is not a discontinuity");
    constexpr auto reset = classifyWaveRtPosition(190, 10, 100, true, true, true);
    requireVac(reset.gap == WaveRtGap::CursorReset && reset.deltaBytes == 0 && reset.absolute,
               "VAC absolute cursor reset takes precedence over counter increments");
    constexpr auto aged = classifyWaveRtPosition(90, 10, 100, false, true, true);
    requireVac(aged.gap == WaveRtGap::AgedOut && aged.deltaBytes == 20,
               "VAC modulo cursor with an expired ring must discard the packet");
    constexpr auto fullDelta = classifyWaveRtPosition(20, 120, 100, false, true, true);
    requireVac(fullDelta.gap == WaveRtGap::DeltaOverflow && fullDelta.deltaBytes == 100 && fullDelta.absolute,
               "VAC full absolute ring delta is an overflow, even on the first absolute offset");
    constexpr auto vacOverflow = classifyWaveRtPosition(150, 174, 100, true, true, true);
    requireVac(vacOverflow.gap == WaveRtGap::VacOverflow && vacOverflow.deltaBytes == 24,
               "VAC driver overflow with readable audio must mark the packet without discarding the valid delta");
    auto counters = vac::counterDelta({3, 100, 200}, {3, 101, 204});
    counters.add(vac::counterDelta({3, 101, 204}, {3, 0, 205}));
    requireVac(counters.periodMs == 3 && counters.overflows == 1 && counters.underflows == 5,
               "VAC diagnostics use deltas and do not interpret a counter reset as packet loss");

    const auto format = wasapi::pcm(44100, 16, 16);
    const auto other = wasapi::pcm(96000, 24, 24);
    vac::Stream playback{1, vac::Role::Playback, 3, format};
    vac::Snapshot snapshot{vac::Status::Active, S_OK, 1, 1, other,
                           {playback, {2, vac::Role::Recording, 3, format}}};
    requireVac(vac::agreement(snapshot, playback, 2) == vac::Agreement::CurrentMismatch &&
                   vac::agreement(snapshot, playback, 3) == vac::Agreement::RecordingMismatch,
               "VAC Current mismatch or stale Recording identity");
    auto withoutRecording = snapshot;
    withoutRecording.recording = 0;
    withoutRecording.streams.pop_back();
    requireVac(!vac::currentMatches(withoutRecording, playback), "VAC rejects a different Current before capture");
    withoutRecording.current.reset();
    requireVac(!vac::currentMatches(withoutRecording, playback), "VAC waits for a known Current before capture");
    withoutRecording.current = format;
    requireVac(vac::currentMatches(withoutRecording, playback), "VAC can match Current with no Recording");
    snapshot.current = format;
    requireVac(vac::agreement(snapshot, playback, 2) == vac::Agreement::Match, "VAC matching formats");
    const auto original = playback;
    ++playback.id;
    requireVac(!vac::sameStream(original, playback) && vac::sameStream(original, original),
               "VAC Playback change without an observed zero");
    playback.id = original.id;
    playback.format.dwChannelMask = 0;
    requireVac(!vac::sameStream(original, playback), "VAC layout change");
    const vac::Stream packed24{1, vac::Role::Playback, 3, wasapi::pcm(48000, 24, 24)};
    auto integer32 = packed24;
    integer32.format = wasapi::pcm(48000, 32, 24);
    requireVac(!vac::sameStream(packed24, integer32), "VAC must detect a container change at the same rate");
    const auto aligned24 = integer32;
    integer32.format = wasapi::pcm(48000, 32, 32);
    requireVac(!vac::sameStream(aligned24, integer32), "VAC must detect a valid-bit change at the same rate");

    TestTarget native(ASIOSTInt32LSB);
    PcmAudit audit(false, false);
    OutputTarget target(native, audit, 0, nullptr, OutputMode::Audible);
    constexpr size_t period = 512;
    pcm::StereoFifo fifo(period * 3);
    OutputGate gate;
    target.setGate(&gate);
    FifoOutput output(target, fifo, true, &audit, nullptr, &gate);
    requireVac(output.prepare(44100) == period, "VAC test ASIO period");
    std::array<Frame, period> block{};
    native.startCapture = block;
    static_assert(std::endian::native == std::endian::little);
    std::vector<std::array<std::int16_t, 2>> samples(period * 4);
    for (size_t index = 0; index < samples.size(); ++index) {
        const auto sample = static_cast<std::int16_t>(index + 1);
        samples[index] = {sample, static_cast<std::int16_t>(-sample)};
    }
    requireVac(
        fifo.warmup(reinterpret_cast<const BYTE *>(samples.data()), period * 2, pcm::SampleBytes::Int16) &&
            !fifo.warmup(reinterpret_cast<const BYTE *>(samples.data() + period * 2), period * 2,
                         pcm::SampleBytes::Int16) &&
            !fifo.publishWarmup(period + 1),
        "VAC warmup must reject overflow without replacing the first frame");
    output.start();
    requireVac(std::ranges::all_of(block, [](const Frame &frame) { return frame == Frame{}; }) &&
                   gate.firstCallbackNs.load() != 0 && fifo.stats().read == 0 && fifo.stats().overruns == 0 &&
                   fifo.warmupFill() == period * 2,
               "VAC inline ASIOStart callback must leave warmup untouched");
    requireVac(fifo.publishWarmup(period), "VAC exact period reserve");
    gate.ready.store(true, std::memory_order_release);
    CallbackTiming timing;
    for (size_t batch = 0; batch < 2; ++batch) {
        native.tick(batch, block, timing);
        for (size_t index = 0; index < period; ++index) {
            const auto &pair = samples[batch * period + index];
            requireVac(block[index][0] == (static_cast<std::uint32_t>(pair[0]) << 16) &&
                           block[index][1] == (static_cast<std::uint32_t>(pair[1]) << 16),
                       "VAC warmup frame order or channel layout");
        }
    }
    requireVac(fifo.stats().read == 2 * period && fifo.stats().overruns == 0 && fifo.stats().underruns == 0 &&
                   output.close(),
               "VAC warmup and working FIFO counters");
    bridge::host::Control control{bridge::host::packFifo(45, 5)};
    unsigned updates{};
    VacOutput controller(target, native, target, audit, nullptr, control, [&] { ++updates; }, 0ms);
    controller.begin({capture::Backend::Vac, L"test"}, 1, format);
    controller.dispatch();
    controller.packet(reinterpret_cast<const BYTE *>(samples.data()), period, 0, {});
    native.tick(0, block, timing);
    requireVac(block[0][0] == (1U << 16), "VAC first segment PCM");
    InterlockedExchange(&control.fifoSettings, bridge::host::packFifo(50, 5));
    controller.packet(reinterpret_cast<const BYTE *>(samples.data() + period), period, 0, {});
    controller.packetReleased();
    controller.dispatch();
    requireVac(std::ranges::all_of(block, [](const Frame &frame) { return frame == Frame{}; }),
               "VAC FIFO change must close the old gate");
    controller.packet(reinterpret_cast<const BYTE *>(samples.data() + period * 2), period, 0, {});
    native.tick(1, block, timing);
    requireVac(block[0][0] == ((period + 1) << 16), "VAC FIFO change must read only the replacement segment");
    controller.end();
    controller.dispatch();
    requireVac(controller.passed() && updates == 3, "VAC FIFO change and stop dispatch");
    for (unsigned prefillMs : {250U, 500U}) {
        verifyVacEarlyPackets(48000, 48000, prefillMs);
        verifyVacEarlyPackets(44100, 48000, prefillMs);
        verifyVacEarlyPackets(44100, 96000, prefillMs, true);
    }
    verifyVacEarlyPackets(48000, 48000, 30, false, 32, 24);
    verifyVacEarlyPackets(48000, 48000, 30, false, 32, 32);
    for (bool vac : {true, false}) {
        verifyWarmupFailure(vac, 40, 2000, "packet_capacity");
        verifyWarmupFailure(vac, 40, 1409, "period_reserve"); // 1920 - 512 + 1
        verifyWarmupFailure(vac, 20, 600, "prefill_capacity");
    }
    std::puts("verified_vac_core hysteresis=749/750 inline_callback=silent warmup=strict "
              "ordered_frames=1024 overruns=0 current_mismatch=FAIL fifo_change=passed");
    return 0;
}
} // namespace bridge::asio
