// SPDX-License-Identifier: GPL-3.0-only
#include "vac-calibration.h"

#include <avrt.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <thread>

namespace bridge::asio {
namespace {
using namespace std::chrono_literals;
using wasapi::check;
using Handle = std::unique_ptr<void, wasapi::EventCloser>;

bool stopping(HANDLE stop) noexcept { return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0; }

class RenderScheduling {
  public:
    explicit RenderScheduling(HANDLE registration) noexcept : registration_(registration) {
        if (registration_) {
            std::puts("calibration_render_mmcss registered Pro Audio");
        } else {
            std::printf("calibration_render_mmcss unavailable %lu\n", GetLastError());
        }
        std::fflush(stdout);
    }

    ~RenderScheduling() {
        if (registration_) {
            if (AvRevertMmThreadCharacteristics(registration_)) {
                std::puts("calibration_render_mmcss reverted");
            } else {
                std::printf("calibration_render_mmcss revert_failed %lu\n", GetLastError());
            }
            std::fflush(stdout);
        }
    }

    RenderScheduling(const RenderScheduling &) = delete;
    RenderScheduling &operator=(const RenderScheduling &) = delete;

  private:
    HANDLE registration_{};
};

void renderSilence(const vac::Line &line, unsigned rate, HANDLE stop, HANDLE completed, const ClockTrial &trial) {
    const wasapi::Apartment apartment;
    check(apartment.result, "Initialize VAC calibration source");
    const auto devices = wasapi::enumerateDevices();
    wasapi::ComPtr<IMMDevice> endpoint;
    check(devices->GetDevice(line.renderId.c_str(), &endpoint), "Get VAC calibration endpoint");
    auto format = wasapi::pcm(rate, 16, 16);
    HRESULT supported = E_PENDING;
    DWORD taskIndex{};
    const RenderScheduling scheduling(AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex));
    const wasapi::ExclusiveStream stream(endpoint.Get(), &format.Format, supported);
    wasapi::ComPtr<IAudioRenderClient> render;
    check(stream.client->GetService(IID_PPV_ARGS(&render)), "Get VAC calibration render service");
    wasapi::writeSilence(render.Get(), stream.frames);
    check(stream.client->Start(), "Start VAC calibration source");
    const auto started = FifoDrift::Clock::now();
    const auto deadline = started + 6min + 15s;
    const std::array<HANDLE, 3> handles{stop, completed, stream.eventHandle()};
    try {
        while (FifoDrift::Clock::now() < deadline) {
            const auto event = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 1500);
            if (event == WAIT_OBJECT_0 || event == WAIT_OBJECT_0 + 1) {
                check(stream.client->Stop(), "Stop VAC calibration source");
                return;
            }
            if (event != WAIT_OBJECT_0 + 2) {
                wasapi::checkWait(event);
            }
            if (!trial.started() && FifoDrift::Clock::now() >= started + 10s) {
                throw std::runtime_error("VAC calibration could not start the ASIO output");
            }
            wasapi::writeSilence(render.Get(), stream.frames);
        }
        throw std::runtime_error("VAC calibration timed out");
    } catch (...) {
        stream.client->Stop();
        throw;
    }
}

std::optional<ClockReading> measure(const vac::Line &line, unsigned rate, HANDLE stop, const ClockTrialOutput &output) {
    if (stopping(stop)) {
        return {};
    }
    const auto snapshot = vac::read(line);
    if (snapshot.status != vac::Status::Idle) {
        throw std::runtime_error("VAC calibration requires an idle line");
    }
    const Handle completed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!completed) {
        throw wasapi::Failure{"Create VAC calibration event", HRESULT_FROM_WIN32(GetLastError())};
    }
    ClockTrial trial(rate, completed.get());
    std::exception_ptr renderError;
    std::jthread source([&](std::stop_token token) {
        const std::stop_callback cancel(token, [&] { SetEvent(completed.get()); });
        try {
            if (!stopping(stop) && !stopping(completed.get())) {
                renderSilence(line, rate, stop, completed.get(), trial);
            }
        } catch (...) {
            renderError = std::current_exception();
        }
        SetEvent(completed.get());
    });
    const bool outputPassed = output(completed.get(), trial);
    SetEvent(completed.get());
    source.join();
    if (stopping(stop)) {
        return {};
    }
    if (renderError) {
        std::rethrow_exception(renderError);
    }
    if (!outputPassed) {
        throw std::runtime_error("VAC calibration capture or ASIO output failed");
    }
    const auto reading = trial.reading();
    if (!reading) {
        throw std::runtime_error("VAC calibration needs three stable drift windows");
    }
    std::printf("vac calibration_reading rate=%u median=%.3f p95=%.3f rejected=%u\n",
                rate, reading->median, reading->p95, reading->rejected);
    return reading;
}
} // namespace

void ClockTrial::sample(FifoDrift::Clock::time_point now, std::uint64_t fill, std::optional<std::uint64_t> position,
                        std::uint64_t playback, DWORD flags, std::uint64_t underruns, std::uint64_t overruns) noexcept {
    if (!playback || used_ == windows_.size() || used_ + rejected_ == 5) {
        return;
    }
    if (!nextWindow_) {
        nextWindow_ = now + 2min;
        started_.store(true, std::memory_order_relaxed);
    }
    constexpr auto invalid = AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY | AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR;
    if (!position || (flags & invalid) || underruns != underruns_ || overruns != overruns_) {
        meter_.reset();
    } else {
        meter_.sample(now, fill, *position, playback);
    }
    underruns_ = underruns;
    overruns_ = overruns;
    if (now >= *nextWindow_) {
        if (const auto drift = meter_.ppm(rate_, 60)) {
            windows_[used_++] = *drift;
        } else {
            ++rejected_;
        }
        *nextWindow_ += 1min;
        if (used_ == windows_.size() || used_ + rejected_ == 5) {
            SetEvent(completed_);
        }
    }
}

std::optional<ClockReading> ClockTrial::reading() const noexcept {
    if (used_ != windows_.size()) {
        return {};
    }
    auto sorted = windows_;
    std::ranges::sort(sorted);
    // The 95th percentile of three windows is the largest absolute reading.
    return ClockReading{sorted[1], (std::max)(std::abs(sorted.front()), std::abs(sorted.back())), rejected_};
}

unsigned correctedClock(double drift) {
    if (std::abs(drift) <= 5.0) {
        return vac::nominalClock;
    }
    const auto corrected = vac::nominalClock / (1.0 + drift / 1'000'000.0);
    if (!std::isfinite(corrected) || corrected < 1 || corrected > (std::numeric_limits<unsigned>::max)()) {
        throw std::runtime_error("Invalid VAC calibration drift");
    }
    return static_cast<unsigned>(std::llround(corrected));
}

bool agreesWithCalibration(const ClockReading &baseline, const ClockReading &corrected) noexcept {
    return std::abs(corrected.median) <= 5.0 && corrected.p95 <= 10.0 &&
           corrected.rejected <= (std::max)(baseline.rejected, 1U);
}

bool calibrateVac(const vac::Line &line, const std::filesystem::path &file, const wchar_t *driver,
                  HANDLE stop, const ClockTrialOutput &output) {
    vac::ClockControl clock(line);
    vac::ClockProfile profile;
    unsigned pass = 0;
    const auto run = [&](unsigned rate, unsigned factor) -> std::optional<ClockReading> {
        if (stopping(stop)) {
            return {};
        }
        if (vac::read(line).status != vac::Status::Idle) {
            throw std::runtime_error("VAC calibration requires an idle line");
        }
        check(clock.apply(factor), "Set VAC calibration correction");
        std::printf("vac calibration_phase %u %u %u\n", ++pass, rate, factor);
        std::fflush(stdout);
        return measure(line, rate, stop, output);
    };
    for (const auto rate : {44100U, 48000U}) {
        const auto baseline = run(rate, vac::nominalClock);
        if (!baseline) {
            check(clock.restore(), "Restore VAC correction");
            return false;
        }
        const auto factor = correctedClock(baseline->median);
        const auto corrected = run(rate, factor);
        if (!corrected) {
            check(clock.restore(), "Restore VAC correction");
            return false;
        }
        if (!agreesWithCalibration(*baseline, *corrected)) {
            throw std::runtime_error("VAC calibration verification did not meet the drift limits");
        }
        (rate == 44100 ? profile.family44100 : profile.family48000) = factor;
    }
    check(clock.restore(), "Restore VAC correction");
    if (stopping(stop)) {
        return false;
    }
    vac::saveClockProfile(file, driver, profile);
    std::printf("vac calibration_saved %u %u\n", profile.family44100, profile.family48000);
    return true;
}

void verifyClockCalibration() {
    const auto require = [](bool condition, const char *message) {
        if (!condition) {
            throw std::runtime_error(message);
        }
    };
    const vac::ClockProfile profile{999'960'536, 999'943'589};
    require(profile.forRate(44100) == profile.family44100 && profile.forRate(176400) == profile.family44100 &&
            profile.forRate(48000) == profile.family48000 && profile.forRate(96000) == profile.family48000 &&
            !profile.forRate(32000) && !profile.forRate(0), "VAC clock family selection failed");
    require(correctedClock(56.414) == profile.family48000 && correctedClock(0.4) == vac::nominalClock,
            "VAC clock precision check failed");

    struct RejectedWindowCase {
        unsigned baseline;
        unsigned corrected;
        bool accepted;
    };
    for (const auto &test :
         std::array{RejectedWindowCase{0, 1, true}, RejectedWindowCase{0, 2, false},
                    RejectedWindowCase{1, 2, false}, RejectedWindowCase{2, 2, true}}) {
        require(agreesWithCalibration({0.0, 0.0, test.baseline}, {3.0, 4.0, test.corrected}) == test.accepted,
                "VAC clock calibration rejected-window tolerance failed");
    }
    require(agreesWithCalibration({}, {-5.0, 10.0, 0}) &&
                !agreesWithCalibration({}, {5.1, 9.0, 0}) && !agreesWithCalibration({}, {-5.1, 9.0, 0}) &&
                !agreesWithCalibration({}, {3.0, 10.1, 0}),
            "VAC clock calibration drift limits failed");

    const auto simulate = [&](unsigned drift, std::initializer_list<unsigned> discontinuities) {
        const Handle finished(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        require(static_cast<bool>(finished), "Create VAC clock verification event");
        ClockTrial trial(48000, finished.get());
        for (unsigned block = 1; block <= 1450; ++block) {
            const auto frames = std::uint64_t{block} * 12000;
            const auto adjustment = frames * drift / 1'000'000;
            const DWORD flags = std::ranges::find(discontinuities, block) != discontinuities.end()
                                    ? AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY
                                    : 0;
            trial.sample(FifoDrift::Clock::time_point{} + block * 250ms, 2000 + adjustment,
                         frames + adjustment, frames, flags, 0, 0);
        }
        require(stopping(finished.get()), "VAC clock verification did not complete");
        return trial.reading();
    };
    const auto baseline = simulate(56, {});
    const auto corrected = simulate(4, {});
    require(baseline && corrected && std::abs(baseline->median - 56) < 0.1 &&
            agreesWithCalibration(*baseline, *corrected), "VAC clock calibration windows failed");
    const auto correctedWithGap = simulate(4, {360});
    require(correctedWithGap && correctedWithGap->rejected == 1 && agreesWithCalibration(*baseline, *correctedWithGap),
            "VAC clock calibration did not retain three windows after one rejection");
    require(!simulate(4, {360, 600, 840}), "VAC clock calibration accepted fewer than three valid windows");
    std::puts("VAC clock families, correction precision and calibration windows passed");
}
} // namespace bridge::asio
