#include "vac_wavert_capture.h"
#include "vac_capture.h"
#include "format_capture.h"
#include "vac_clock.h"

#include <winioctl.h>
#include <ks.h>

#include <array>
#include <string>

namespace bridge::capture {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using namespace bridge::wasapi;

bool usable(const vac::Snapshot &snapshot) {
    return snapshot.status == vac::Status::Active || snapshot.status == vac::Status::Idle ||
           snapshot.status == vac::Status::UnsupportedFormat;
}

long long stamp(Clock::time_point time) noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}

struct PlaybackObservation {
    vac::Status status;
    unsigned count;
    unsigned id;
    int state;
    unsigned rate;
    unsigned bits;
    unsigned channels;
    bool currentMatches;
    bool operator==(const PlaybackObservation &) const = default;
};

class VacSession {
  public:
    VacSession(Route route, HANDLE stop, Sink &sink, const vac::ClockProfile *clockProfile)
        : route_(route), stop_(stop), sink_(sink), clockProfile_(clockProfile), devices_(enumerateDevices()),
          timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE)) {
        if (!timer_) {
            throw Failure{"Create VAC poll timer", HRESULT_FROM_WIN32(GetLastError())};
        }
    }
    ~VacSession() {
        stream_.reset();
        if (begun_) {
            sink_.end();
        }
    }

    Result run() {
        sink_.ready();
        auto nextPoll = Clock::now();
        while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
            const auto now = Clock::now();
            if (now >= nextPoll) {
                poll(now);
                nextPoll = now + cadence_.interval(now);
                if (retryAt_ > now) {
                    nextPoll = (std::min)(nextPoll, retryAt_);
                }
                continue;
            }
            LARGE_INTEGER due{};
            using TimerTick = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
            due.QuadPart = -std::chrono::ceil<TimerTick>(nextPoll - now).count();
            if (!SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
                throw Failure{"Set VAC poll timer", HRESULT_FROM_WIN32(GetLastError())};
            }
            const auto event = stream_ ? stream_->event() : nullptr;
            const std::array<HANDLE, 3> handles{stop_, timer_.get(), event};
            const auto wait = WaitForMultipleObjects(event ? 3 : 2, handles.data(), FALSE, INFINITE);
            if (wait == WAIT_OBJECT_0 + 2) {
                // The WaveRT notification event is auto-reset. Check Playback before using this packet.
                poll(Clock::now(), true);
                nextPoll = Clock::now() + cadence_.interval(Clock::now());
            } else {
                checkWait(wait);
            }
        }
        close(false);
        restoreClock();
        if (reader_ && awaitingIdle_) {
            const auto snapshot = reader_->read();
            if (usable(snapshot) && snapshot.recording == 0) {
                report(State::RecordingIdle);
            }
        }
        return result_;
    }

  private:
    void report(State state, std::wstring_view message = {}, Clock::time_point time = Clock::now()) {
        sink_.status({state, segment_, message, time});
    }

    void blocked(std::wstring message, State state = State::Blocked) {
        if (reason_ != message) {
            reason_ = std::move(message);
            report(state, reason_);
        }
    }

    void failed(const Failure &failure) {
        wchar_t code[12]{};
        swprintf_s(code, L"0x%08lX", static_cast<unsigned long>(failure.result));
        const std::string operation(failure.operation);
        blocked(std::wstring(operation.begin(), operation.end()) + L" " + code);
    }

    void close(bool ended, Clock::time_point detected = Clock::now()) {
        if (!stream_) {
            if (ended) {
                report(State::PlaybackEnded, {}, detected);
            }
            return;
        }
        report(State::RecordingCloseBegin);
        stream_.reset();
        const auto released = Clock::now();
        awaitingIdle_ = true;
        if (std::exchange(begun_, false)) {
            sink_.end();
        }
        if (ended) {
            report(State::PlaybackEnded, {}, detected);
        }
        report(State::RecordingStopped, {}, released);
        report(State::RecordingReleased, {}, released);
        recording_.reset();
        firstPacket_ = true;
    }

    void readPacket() {
        try {
            if (stream_->read(begun_ ? &sink_ : nullptr) && begun_ &&
                std::exchange(firstPacket_, false)) {
                report(State::FirstPacket);
            }
        } catch (const Failure &error) {
            close(false);
            if (error.result == AUDCLNT_E_DEVICE_INVALIDATED || error.result == AUDCLNT_E_RESOURCES_INVALIDATED ||
                !endpointActive()) {
                endpointLost();
            } else {
                failed(error);
            }
            retryAt_ = Clock::now() + 250ms;
        }
    }

    bool endpointActive() const noexcept {
        ComPtr<IMMDevice> endpoint;
        DWORD state{};
        return SUCCEEDED(devices_->GetDevice(route_.captureId, &endpoint)) &&
               SUCCEEDED(endpoint->GetState(&state)) && state == DEVICE_STATE_ACTIVE;
    }

    void endpointLost() {
        blocked(L"Selected VAC capture endpoint is unavailable");
        cadence_.unavailable();
        restoreClock();
        clock_.reset();
        reader_.reset();
        playbackObservation_.reset();
        previousPoll_ = {};
        filter_.reset();
        expected_.reset();
        mismatch_ = false;
        busyRetries_ = 0;
    }

    void poll(Clock::time_point now, bool packetReady = false) {
        if (!reader_) {
            if (now >= retryAt_) {
                try {
                    const auto lines = vac::discover(*devices_.Get());
                    const auto line = std::ranges::find_if(lines, [&](const vac::Line &entry) {
                        return _wcsicmp(entry.captureId.c_str(), route_.captureId) == 0;
                    });
                    if (line != lines.end()) {
                        reader_.emplace(*line);
                        if (clockProfile_) {
                            clock_.emplace(*line);
                        }
                    } else {
                        blocked(L"Selected VAC capture endpoint does not have a complete pair");
                    }
                } catch (const Failure &error) {
                    failed(error);
                }
                if (!reader_) {
                    retryAt_ = now + 250ms;
                }
            }
            if (!reader_) {
                return;
            }
        }
        if (now >= endpointCheckAt_) {
            endpointCheckAt_ = now + 250ms;
            if (!endpointActive()) {
                close(false);
                endpointLost();
                retryAt_ = endpointCheckAt_;
                return;
            }
        }
        const auto readBegin = Clock::now();
        const auto snapshot = reader_->read();
        const auto observed = Clock::now();
        const auto *playback = vac::uniqueStream(snapshot, vac::Role::Playback);
        tracePlayback(snapshot, playback, readBegin, observed);
        if (!usable(snapshot)) {
            close(false);
            blocked(vac::statusName(snapshot.status));
            if (snapshot.status != vac::Status::Changing) {
                cadence_.unavailable();
            }
            if (snapshot.status == vac::Status::Unavailable) {
                endpointLost();
                retryAt_ = observed + 250ms;
            }
            return;
        }
        const bool ended = cadence_.observe(snapshot.playback, observed);
        if (awaitingIdle_ && snapshot.recording == 0) {
            awaitingIdle_ = false;
            report(State::RecordingIdle, {}, observed);
        }
        if (!playback || !vac::supportsCapture(playback->format)) {
            close(ended, observed);
            expected_.reset();
            mismatch_ = false;
            if (snapshot.playback == 0) {
                if (ended || !reason_.empty()) {
                    reason_.clear();
                    report(State::Waiting);
                }
            } else {
                restoreClock();
                if (snapshot.playback > 1) {
                    blocked(L"Multiple VAC Playback streams", State::MultiplePlaybackStreams);
                } else {
                    blocked(L"Unsupported VAC Playback PCM", State::UnsupportedInputFormat);
                }
            }
            return;
        }
        if (playback->state != KSSTATE_RUN) {
            if (stream_) {
                report(State::PlaybackPaused, {}, observed);
                close(false);
            }
            cadence_.keepFast(observed);
            expected_.reset();
            return;
        }
        if (!vac::currentMatches(snapshot, *playback)) {
            close(false);
            result_.transparent = false;
            if (!mismatch_ || currentChanged(snapshot.current) ||
                !expected_ || !vac::sameStream(*expected_, *playback)) {
                current_ = snapshot.current;
                sink_.status({State::CurrentMismatch, segment_, vac::describe(snapshot), observed,
                              current_ ? &current_->Format : nullptr, &playback->format.Format});
            }
            mismatch_ = true;
            expected_ = *playback;
            return;
        }
        mismatch_ = false;
        if (!expected_ || !vac::sameStream(*expected_, *playback)) {
            close(false);
            expected_ = *playback;
            retryAt_ = {};
            busyRetries_ = 0;
            // Refresh the snapshot after releasing our old Recording.
            if (snapshot.recording != 0) {
                return;
            }
        }
        if (!stream_) {
            if (snapshot.recording != 0) {
                blocked(L"VAC line has an existing Recording stream");
            } else if (now >= retryAt_ && WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
                open(*playback, snapshot.counters.overflows, observed);
            }
            return;
        }
        stream_->observeOverflows(snapshot.counters.overflows);
        const auto agreement = vac::agreement(snapshot, *playback, recording_);
        if (agreement == vac::Agreement::RecordingMismatch) {
            if (!begun_ && snapshot.recording == 0 && now < confirmUntil_) {
                if (packetReady) {
                    readPacket();
                }
                return;
            }
            const bool previouslyOpen = begun_;
            close(false);
            if (previouslyOpen && !endpointActive()) {
                endpointLost();
            } else {
                blocked(L"VAC Recording could not be verified in the Playback format");
            }
            retryAt_ = now + 250ms;
            return;
        }
        if (!begun_) {
            sink_.begin(route_, segment_, playback->format);
            begun_ = true;
            recording_ = vac::uniqueStream(snapshot, vac::Role::Recording)->id;
            ++result_.segments;
            reason_.clear();
            report(State::FormatsMatch, vac::describe(snapshot), observed);
        }
        if (packetReady || !stream_->event()) {
            readPacket();
        }
    }

    void tracePlayback(const vac::Snapshot &snapshot, const vac::Stream *playback,
                       Clock::time_point readBegin, Clock::time_point observed) {
        const auto previous = std::exchange(previousPoll_, observed);
        const PlaybackObservation next{
            snapshot.status, snapshot.playback, playback ? playback->id : 0,
            playback ? static_cast<int>(playback->state) : -1,
            playback ? playback->format.Format.nSamplesPerSec : 0,
            playback ? playback->format.Format.wBitsPerSample : 0U,
            playback ? playback->format.Format.nChannels : 0U,
            playback && vac::currentMatches(snapshot, *playback),
        };
        if (playbackObservation_ == next) {
            return;
        }
        playbackObservation_ = next;
        wchar_t details[280]{};
        swprintf_s(details, L"status=%u pb=%u rc=%u pb_id=%u ks=%d rate=%u bits=%u channels=%u "
                            L"current_match=%d previous_poll_ns=%lld read_begin_ns=%lld result=0x%08lX",
                   static_cast<unsigned>(next.status), next.count, snapshot.recording, next.id, next.state,
                   next.rate, next.bits, next.channels, next.currentMatches, stamp(previous), stamp(readBegin),
                   static_cast<unsigned long>(snapshot.error));
        report(State::PlaybackObserved, details, observed);
    }

    bool currentChanged(const std::optional<WAVEFORMATEXTENSIBLE> &current) const {
        return current_.has_value() != current.has_value() ||
               (current && current_ && !vac::sameFormat(*current, *current_));
    }

    void applyClock(unsigned rate) {
        if (!clock_) {
            return;
        }
        const auto factor = clockProfile_->forRate(rate);
        if (!factor) {
            restoreClock();
            return;
        }
        const auto result = clock_->apply(factor);
        wchar_t details[100]{};
        swprintf_s(details, L"rate=%u factor=%u result=0x%08lX", rate, factor, static_cast<unsigned long>(result));
        report(SUCCEEDED(result) ? State::ClockApplied : State::ClockError, details);
    }

    void restoreClock() {
        if (clock_) {
            if (const auto result = clock_->restore(); FAILED(result)) {
                wchar_t details[60]{};
                swprintf_s(details, L"restore=0x%08lX", static_cast<unsigned long>(result));
                report(State::ClockError, details);
            }
        }
    }

    void open(const vac::Stream &playback, unsigned overflows, Clock::time_point observed) {
        const auto attempt = ++openAttempt_;
        const auto begin = Clock::now();
        Clock::time_point filterReady{}, pinReady{}, clockReady{};
        const auto trace = [&](HRESULT result, Clock::time_point end) {
            wchar_t details[320]{};
            swprintf_s(details, L"attempt=%llu next_capture=%llu pb_id=%u poll_ns=%lld open_begin_ns=%lld "
                                L"filter_ready_ns=%lld pin_ready_ns=%lld clock_ready_ns=%lld result=0x%08lX",
                       static_cast<unsigned long long>(attempt), static_cast<unsigned long long>(segment_ + 1),
                       playback.id, stamp(observed), stamp(begin), stamp(filterReady), stamp(pinReady),
                       stamp(clockReady), static_cast<unsigned long>(result));
            report(State::RecordingOpen, details, end);
        };
        try {
            if (!filter_) {
                ComPtr<IMMDevice> endpoint;
                check(devices_->GetDevice(route_.captureId, &endpoint), "Get selected VAC capture endpoint");
                filter_ = openVacWaveRtFilter(*endpoint.Get());
            }
            filterReady = Clock::now();
            auto capture = std::make_unique<WaveRtCapture>(filter_.get(), playback.format, overflows);
            pinReady = Clock::now();
            applyClock(playback.format.Format.nSamplesPerSec);
            clockReady = Clock::now();
            capture->start();
            const auto started = Clock::now();
            stream_ = std::move(capture);
            trace(S_OK, started);
            ++segment_;
            busyRetries_ = 0;
            confirmUntil_ = Clock::now() + 20ms;
        } catch (const Failure &error) {
            trace(error.result, Clock::now());
            if (error.result == AUDCLNT_E_DEVICE_IN_USE && busyRetries_ < 4) {
                ++busyRetries_;
                retryAt_ = Clock::now() + 2ms;
                return;
            }
            if (error.result == AUDCLNT_E_DEVICE_INVALIDATED || !endpointActive()) {
                endpointLost();
            } else {
                failed(error);
            }
            busyRetries_ = 0;
            retryAt_ = Clock::now() + 250ms;
        }
    }

    Route route_;
    HANDLE stop_;
    Sink &sink_;
    const vac::ClockProfile *clockProfile_;
    ComPtr<IMMDeviceEnumerator> devices_;
    std::unique_ptr<void, EventCloser> timer_;
    std::optional<vac::Reader> reader_;
    std::optional<vac::ClockControl> clock_;
    KsHandle filter_;
    std::unique_ptr<WaveRtCapture> stream_;
    vac::PollCadence cadence_;
    std::optional<PlaybackObservation> playbackObservation_;
    Clock::time_point previousPoll_{};
    std::optional<vac::Stream> expected_;
    std::optional<unsigned> recording_;
    std::optional<WAVEFORMATEXTENSIBLE> current_;
    bool mismatch_{};
    Clock::time_point retryAt_{}, confirmUntil_{}, endpointCheckAt_{};
    std::uint64_t segment_{}, openAttempt_{};
    unsigned busyRetries_{};
    bool firstPacket_ = true;
    bool awaitingIdle_{};
    bool begun_{};
    std::wstring reason_;
    Result result_;
};
} // namespace

Result observeVac(Route route, HANDLE stop, Sink &sink, const vac::ClockProfile *clock) {
    if (!stop || !route.captureId || !*route.captureId) {
        throw Failure{"VAC requires an explicit capture endpoint and stop event", E_INVALIDARG};
    }
    return VacSession(route, stop, sink, clock).run();
}
} // namespace bridge::capture
