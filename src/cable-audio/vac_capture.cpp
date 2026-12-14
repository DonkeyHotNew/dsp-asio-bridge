#include "vac_wavert_capture.h"
#include "vac_capture.h"
#include "format_capture.h"
#include "vac_clock.h"

#include <winioctl.h>
#include <ks.h>
#include <wrl/implements.h>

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

// A disabled Windows endpoint can leave an existing KS pin and VAC API handle working.
// Latch just the selected endpoint's loss from the COM callback; recovery stays on the capture thread.
class EndpointLossWatch final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                         IMMNotificationClient> {
  public:
    explicit EndpointLossWatch(const wchar_t *id) : id_(id), event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!event_) {
            throw Failure{"Create VAC endpoint loss event", HRESULT_FROM_WIN32(GetLastError())};
        }
    }

    HANDLE event() const noexcept { return event_.get(); }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) noexcept override {
        return state != DEVICE_STATE_ACTIVE ? OnDeviceRemoved(id) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) noexcept override {
        if (id && _wcsicmp(id, id_.c_str()) == 0) {
            SetEvent(event_.get());
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) noexcept override { return S_OK; }

  private:
    const std::wstring id_;
    const std::unique_ptr<void, EventCloser> event_;
};

const wchar_t *gapReason(WaveRtGap reason) noexcept {
    switch (reason) {
    case WaveRtGap::CursorReset: return L"cursor_reset";
    case WaveRtGap::AgedOut: return L"aged_out";
    case WaveRtGap::DeltaOverflow: return L"delta_overflow";
    case WaveRtGap::VacOverflow: return L"vac_overflow";
    case WaveRtGap::None: return L"";
    }
    return L"";
}

class VacSession {
  public:
    VacSession(Route route, HANDLE stop, Sink &sink, const vac::ClockProfile *clockProfile)
        : route_(route), stop_(stop), sink_(sink), clockProfile_(clockProfile),
          endpointWatch_(Microsoft::WRL::Make<EndpointLossWatch>(route.captureId)), devices_(enumerateDevices()),
          timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE)) {
        if (!timer_) {
            throw Failure{"Create VAC poll timer", HRESULT_FROM_WIN32(GetLastError())};
        }
        check(endpointWatch_ ? S_OK : E_OUTOFMEMORY, "Create VAC endpoint watcher");
        check(devices_->RegisterEndpointNotificationCallback(endpointWatch_.Get()), "Watch VAC endpoint state");
    }
    ~VacSession() {
        devices_->UnregisterEndpointNotificationCallback(endpointWatch_.Get());
        stream_.reset();
        if (begun_) {
            sink_.end();
        }
    }

    Result run() {
        sink_.ready();
        auto nextPoll = Clock::now();
        const auto lossEvent = endpointWatch_->event();
        while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
            auto now = Clock::now();
            bool packetReady = false;
            bool lost = false;
            if (now < nextPoll) {
                LARGE_INTEGER due{};
                using TimerTick = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
                due.QuadPart = -std::chrono::ceil<TimerTick>(nextPoll - now).count();
                if (!SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
                    throw Failure{"Set VAC poll timer", HRESULT_FROM_WIN32(GetLastError())};
                }
                const auto event = stream_ ? stream_->event() : nullptr;
                const std::array<HANDLE, 4> handles{stop_, lossEvent, event ? event : timer_.get(), timer_.get()};
                const auto wait = WaitForMultipleObjects(event ? 4 : 3, handles.data(), FALSE, INFINITE);
                checkWait(wait);
                if (wait == WAIT_OBJECT_0) {
                    break;
                }
                lost = wait == WAIT_OBJECT_0 + 1;
                // A packet wins over the poll timer; the auto-reset event was consumed by the wait.
                packetReady = event && wait == WAIT_OBJECT_0 + 2;
                now = Clock::now();
            }
            if (lost || WaitForSingleObject(lossEvent, 0) == WAIT_OBJECT_0) {
                handleEndpointLoss();
            } else {
                poll(now, packetReady);
            }
            // Reading the VAC API can take longer than the active poll interval.
            const auto after = Clock::now();
            nextPoll = cadence_.nextPoll(after, retryAt_);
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
            const auto read = stream_->read(begun_ ? &sink_ : nullptr);
            if (read.discontinuity) {
                const auto &gap = *read.discontinuity;
                wchar_t details[256]{};
                swprintf_s(details, L"reason=%ls delta_frames=%llu capacity_frames=%u elapsed_ms=%lld "
                                    L"vac_period_ms=%u vac_overflows=%llu vac_underflows=%llu",
                           gapReason(gap.reason), static_cast<unsigned long long>(gap.deltaFrames),
                           gap.capacityFrames, static_cast<long long>(gap.elapsed.count()), gap.counters.periodMs,
                           static_cast<unsigned long long>(gap.counters.overflows),
                           static_cast<unsigned long long>(gap.counters.underflows));
                report(State::WaveRtDiscontinuity, details);
            }
            if (read.packet && begun_ && std::exchange(firstPacket_, false)) {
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

    void readPacketIfReady(bool packetReady) {
        const auto event = stream_->event();
        if (packetReady || !event || WaitForSingleObject(event, 0) == WAIT_OBJECT_0 || stream_->readDue(Clock::now())) {
            readPacket();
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

    void handleEndpointLoss() {
        close(false);
        endpointLost();
        retryAt_ = Clock::now() + 250ms;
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
        if (!stream_ && now >= endpointCheckAt_) {
            endpointCheckAt_ = now + 250ms;
            if (!endpointActive()) {
                handleEndpointLoss();
                return;
            }
        }
        const auto readBegin = Clock::now();
        const auto snapshot = reader_->read();
        const auto observed = Clock::now();
        if (WaitForSingleObject(endpointWatch_->event(), 0) == WAIT_OBJECT_0) {
            handleEndpointLoss();
            return;
        }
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
        if (stream_) {
            sink_.vacCounters(stream_->observeCounters(snapshot.counters));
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
                open(*playback, snapshot.counters, observed);
            }
            return;
        }
        const auto agreement = vac::agreement(snapshot, *playback, recording_);
        if (agreement == vac::Agreement::RecordingMismatch) {
            if (!begun_ && snapshot.recording == 0 && now < confirmUntil_) {
                readPacketIfReady(packetReady);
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
        readPacketIfReady(packetReady);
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

    void open(const vac::Stream &playback, vac::CableCounters counters, Clock::time_point observed) {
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
            auto capture = std::make_unique<WaveRtCapture>(filter_.get(), playback.format, counters);
            pinReady = Clock::now();
            applyClock(playback.format.Format.nSamplesPerSec);
            clockReady = Clock::now();
            capture->start();
            const auto started = Clock::now();
            stream_ = std::move(capture);
            trace(S_OK, started);
            ++segment_;
            const auto buffer = stream_->bufferInfo();
            wchar_t details[192]{};
            swprintf_s(details, L"requested_bytes=%u actual_bytes=%u buffer_frames=%u notified=%d "
                                L"vac_period_ms=%u vac_overflows=0 vac_underflows=0",
                       buffer.requestedBytes, buffer.actualBytes, buffer.frames, buffer.notified, counters.periodMs);
            report(State::WaveRtBuffer, details, started);
            sink_.vacCounters({counters.periodMs});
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
    // Keep the callback alive until after the enumerator, including error unwinding.
    ComPtr<EndpointLossWatch> endpointWatch_;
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
