#include "response.h"
#include "target.h"
#include "../vst3-chain/vst3_chain.h"

#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <iomanip>
#include <iostream>
#include <locale>
#include <numbers>

namespace bridge::vst3 {
namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
constexpr int32 blockSize = 1024;
constexpr uint32 maxLatency = 65'536;
constexpr double amplitude = 0.0625;
constexpr double lowHz = 20.;
constexpr double highHz = 20'000.;
constexpr double floorDb = -120.;
constexpr size_t gridPoints = 480;

using Spectrum = std::vector<std::complex<double>>;
using Levels = std::array<double, 2>;

unsigned parseRate(std::wstring_view rate) {
    if (rate == L"44100") return 44'100;
    if (rate == L"48000") return 48'000;
    if (rate == L"96000") return 96'000;
    if (rate == L"192000") return 192'000;
    throw std::runtime_error("Supported sample rates: 44100, 48000, 96000, 192000");
}

struct StopTarget {
    void operator()(Target *target) const noexcept {
        target->setProcessing(false);
        delete target;
    }
};
using RunningTarget = std::unique_ptr<Target, StopTarget>;

std::array<Spectrum, 2> renderImpulse(const std::vector<RunningTarget> &targets, unsigned rate,
                                      size_t frames, uint32 latency) {
    std::array<Spectrum, 2> result{Spectrum(frames), Spectrum(frames)};
    using StereoBlock = std::array<std::array<double, blockSize>, 2>;
    std::array<StereoBlock, 2> blocks{};
    ProcessContext context{};
    context.state = ProcessContext::kPlaying | ProcessContext::kContTimeValid;
    context.sampleRate = rate;
    ProcessData data;
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample64;
    data.numInputs = data.numOutputs = 1;
    data.processContext = &context;
    AudioBusBuffers input, output;
    input.numChannels = output.numChannels = 2;
    data.inputs = &input;
    data.outputs = &output;
    const size_t impulseFrame = rate / 4;
    const size_t captureStart = impulseFrame + latency;
    const auto total = captureStart + frames;
    for (size_t start = 0; start < total;) {
        // End the silent preroll on a block boundary at every sample rate.
        const auto end = start < impulseFrame ? impulseFrame : total;
        const auto length = std::min<size_t>(blockSize, end - start);
        data.numSamples = static_cast<int32>(length);
        context.projectTimeSamples = context.continousTimeSamples = static_cast<int64>(start);
        for (auto &channel : blocks[0]) {
            std::fill_n(channel.begin(), length, 0.);
            if (start == impulseFrame) channel.front() = amplitude;
        }
        size_t source = 0;
        for (const auto &target : targets) {
            const size_t destination = 1 - source;
            auto &to = blocks[destination];
            std::array<double *, 2> ins{blocks[source][0].data(), blocks[source][1].data()};
            std::array<double *, 2> outs{to[0].data(), to[1].data()};
            for (auto &channel : to) std::fill_n(channel.begin(), length, 0.);
            input.channelBuffers64 = ins.data();
            output.channelBuffers64 = outs.data();
            output.silenceFlags = 0;
            if (target->process(data) != kResultOk) {
                throw std::runtime_error("VST3 effect rejected offline audio");
            }
            source = destination;
        }
        for (size_t frame = std::max(start, captureStart); frame < start + length; ++frame) {
            for (size_t channel = 0; channel < result.size(); ++channel) {
                const double sample = blocks[source][channel][frame - start];
                if (!std::isfinite(sample)) {
                    throw std::runtime_error("VST3 effect returned a non-finite sample");
                }
                result[channel][frame - captureStart] = sample;
            }
        }
        start += length;
    }
    return result;
}

void fft(Spectrum &samples) {
    for (size_t index = 1, reversed = 0; index < samples.size(); ++index) {
        size_t bit = samples.size() / 2;
        while (reversed & bit) {
            reversed ^= bit;
            bit >>= 1;
        }
        reversed ^= bit;
        if (index < reversed) std::swap(samples[index], samples[reversed]);
    }
    for (size_t width = 2; width <= samples.size(); width *= 2) {
        const auto half = width / 2;
        const auto angle = -2. * std::numbers::pi / static_cast<double>(width);
        const auto step = std::polar(1., angle);
        std::complex<double> phase{1., 0.};
        for (size_t index = 0; index < half; ++index, phase *= step) {
            for (size_t start = 0; start < samples.size(); start += width) {
                const auto even = samples[start + index];
                const auto odd = samples[start + index + half] * phase;
                samples[start + index] = even + odd;
                samples[start + index + half] = even - odd;
            }
        }
    }
}

double toDb(std::complex<double> value) {
    const auto magnitude = std::abs(value) / amplitude;
    if (!std::isfinite(magnitude)) {
        throw std::runtime_error("VST3 spectrum contains non-finite values");
    }
    return magnitude > 1e-6 ? 20. * std::log10(magnitude) : floorDb;
}

struct Point {
    double hz;
    Levels db;
};

struct Response {
    const char *mode = "passthrough";
    size_t activeSlots = 0;
    uint32 latency = 0;
    double peakDb = 0., peakHz = lowHz;
    double minDb = 0., minHz = lowHz;
    double maxDifferenceDb = 0.;
    std::vector<Point> points;
};

double gridFrequency(size_t point) {
    if (point == gridPoints - 1) return highHz;
    return lowHz * std::pow(highHz / lowHz, static_cast<double>(point) / (gridPoints - 1));
}

double interpolateDb(double before, double left, double right, double after, double fraction) {
    // Interpolate over four equally spaced bins and keep the result within the enclosing bin pair.
    const double bend = (1. + fraction) * (after - 2. * right + left) +
                        (2. - fraction) * (right - 2. * left + before);
    const double value = std::lerp(left, right, fraction) + fraction * (fraction - 1.) * bend / 6.;
    return std::clamp(value, std::min(left, right), std::max(left, right));
}

void makeCurve(Response &response, const std::vector<Levels> &bins, double hzPerBin) {
    const auto binFrequency = [hzPerBin](size_t bin) { return static_cast<double>(bin) * hzPerBin; };
    const auto interpolate = [&](double hz) -> Point {
        const auto position = hz / hzPerBin;
        const auto bin = static_cast<size_t>(position);
        const auto fraction = position - static_cast<double>(bin);
        Point point{hz, {}};
        for (size_t channel = 0; channel < point.db.size(); ++channel) {
            point.db[channel] = interpolateDb(bins[bin - 1][channel], bins[bin][channel],
                                               bins[bin + 1][channel], bins[bin + 2][channel], fraction);
        }
        return point;
    };
    auto previous = interpolate(lowHz);
    response.points.push_back(previous);
    for (size_t point = 1; point < gridPoints; ++point) {
        const auto next = interpolate(gridFrequency(point));
        std::array<size_t, 4> extrema{};
        size_t count = 0;
        const auto first = static_cast<size_t>(previous.hz / hzPerBin) + 1;
        const auto end = static_cast<size_t>(std::ceil(next.hz / hzPerBin));
        if (first < end) {
            for (size_t channel = 0; channel < previous.db.size(); ++channel) {
                auto low = first, high = first;
                for (auto bin = first + 1; bin < end; ++bin) {
                    if (bins[bin][channel] < bins[low][channel]) low = bin;
                    if (bins[bin][channel] > bins[high][channel]) high = bin;
                }
                // Preserve narrow extrema that would otherwise lie outside the segment's plotted range.
                constexpr double tolerance = 1e-6;
                if (bins[low][channel] < std::min(previous.db[channel], next.db[channel]) - tolerance) {
                    extrema[count++] = low;
                }
                if (bins[high][channel] > std::max(previous.db[channel], next.db[channel]) + tolerance) {
                    extrema[count++] = high;
                }
            }
        }
        std::sort(extrema.begin(), extrema.begin() + count);
        const auto uniqueEnd = std::unique(extrema.begin(), extrema.begin() + count);
        for (auto bin = extrema.begin(); bin != uniqueEnd; ++bin) {
            response.points.push_back({binFrequency(*bin), bins[*bin]});
        }
        response.points.push_back(next);
        previous = next;
    }
}

void analyze(Response &response, std::array<Spectrum, 2> spectra, unsigned rate) {
    for (auto &spectrum : spectra) fft(spectrum);
    const auto size = spectra.front().size();
    const double hzPerBin = static_cast<double>(rate) / static_cast<double>(size);
    const auto first = static_cast<size_t>(std::ceil(lowHz / hzPerBin));
    const auto last = static_cast<size_t>(highHz / hzPerBin);
    std::vector<Levels> bins(last + 3);
    for (auto bin = first - 2; bin < bins.size(); ++bin) {
        bins[bin] = {toDb(spectra[0][bin]), toDb(spectra[1][bin])};
    }
    response.peakDb = response.minDb = bins[first][0];
    response.peakHz = response.minHz = static_cast<double>(first) * hzPerBin;
    for (auto bin = first; bin <= last; ++bin) {
        const auto [left, right] = bins[bin];
        const auto hz = static_cast<double>(bin) * hzPerBin;
        if (const auto peak = std::max(left, right); peak > response.peakDb) {
            response.peakDb = peak;
            response.peakHz = hz;
        }
        if (const auto minimum = std::min(left, right); minimum < response.minDb) {
            response.minDb = minimum;
            response.minHz = hz;
        }
        response.maxDifferenceDb = std::max(response.maxDifferenceDb, std::abs(left - right));
    }
    makeCurve(response, bins, hzPerBin);
}
} // namespace

void measureResponse(const std::filesystem::path &settings, std::wstring_view sampleRate) {
    const auto rate = parseRate(sampleRate);
    const auto chain = loadForPlayback(settings);
    Response response;
    if (chain.bypass) {
        response.mode = "bypass";
    } else if (std::ranges::any_of(chain.slots, &Slot::enabled)) {
        response.mode = "active";
        std::vector<RunningTarget> targets;
        targets.reserve(chain.size());
        for (const auto &slot : chain.slots) {
            if (!slot.enabled) continue;
            auto target = std::make_unique<Target>(slot.path);
            target->restore(slot.parameters);
            target->setup({kOffline, kSample64, blockSize, static_cast<double>(rate)});
            target->flush();
            if (!target->setProcessing(true)) {
                throw std::runtime_error("Cannot start offline VST3 processing");
            }
            targets.emplace_back(target.release());
            const auto latency = targets.back()->latency();
            if (latency > maxLatency - response.latency) {
                throw std::runtime_error("Total VST3 latency exceeds 65536 frames");
            }
            response.latency += latency;
        }
        response.activeSlots = targets.size();
        const size_t frames = rate == 192'000 ? 131'072 : 65'536;
        analyze(response, renderImpulse(targets, rate, frames, response.latency), rate);
    }
    if (response.points.empty()) {
        for (size_t point = 0; point < gridPoints; ++point) {
            response.points.push_back({gridFrequency(point), {0., 0.}});
        }
    }

    std::cout.imbue(std::locale::classic());
    std::cout << std::setprecision(12)
              << "sample_rate=" << rate << '\n'
              << "mode=" << response.mode << '\n'
              << "active_slots=" << response.activeSlots << '\n'
              << "latency_frames=" << response.latency << '\n'
              << "peak_db=" << response.peakDb << '\n'
              << "peak_freq_hz=" << response.peakHz << '\n'
              << "min_db=" << response.minDb << '\n'
              << "min_freq_hz=" << response.minHz << '\n'
              << "max_lr_diff_db=" << response.maxDifferenceDb << '\n'
              << "freq_hz left_db right_db\n";
    for (const auto &point : response.points) {
        std::cout << point.hz << ' ' << point.db[0] << ' ' << point.db[1] << '\n';
    }
    if (!std::cout.flush()) throw std::runtime_error("Cannot write VST3 response");
}
} // namespace bridge::vst3
