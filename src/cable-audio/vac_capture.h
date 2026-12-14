#pragma once

#include "vac_audio.h"

#include <algorithm>
#include <chrono>

namespace bridge::vac {
class PollCadence {
  public:
    using Clock = std::chrono::steady_clock;

    bool observe(unsigned playback, Clock::time_point now) noexcept {
        const bool ended = active_ && playback == 0;
        if (ended) {
            keepFast(now);
        }
        active_ = playback != 0;
        return ended;
    }

    void keepFast(Clock::time_point now) noexcept {
        fastUntil_ = now + std::chrono::milliseconds(750);
    }

    std::chrono::milliseconds interval(Clock::time_point now) const noexcept {
        return active_ || now < fastUntil_ ? std::chrono::milliseconds(1) : std::chrono::milliseconds(20);
    }

    Clock::time_point nextPoll(Clock::time_point after, Clock::time_point retryAt) const noexcept {
        const auto deadline = after + interval(after);
        return retryAt > after ? (std::min)(deadline, retryAt) : deadline;
    }

    void unavailable() noexcept {
        active_ = false;
        fastUntil_ = Clock::time_point::min();
    }

  private:
    bool active_{};
    Clock::time_point fastUntil_ = Clock::time_point::min();
};

inline const Stream *uniqueStream(const Snapshot &snapshot, Role role) noexcept {
    if ((role == Role::Playback ? snapshot.playback : snapshot.recording) != 1) {
        return nullptr;
    }
    const auto found = std::ranges::find(snapshot.streams, role, &Stream::role);
    return found == snapshot.streams.end() ? nullptr : &*found;
}

inline bool sameStream(const Stream &left, const Stream &right) noexcept {
    return left.id == right.id && left.role == right.role && sameFormat(left.format, right.format);
}

inline bool currentMatches(const Snapshot &snapshot, const Stream &playback) noexcept {
    return snapshot.current && sameFormat(*snapshot.current, playback.format);
}

enum class Agreement { RecordingMismatch, CurrentMismatch, Match };

inline Agreement agreement(const Snapshot &snapshot, const Stream &playback,
                           std::optional<unsigned> recordingId) noexcept {
    const auto *recording = uniqueStream(snapshot, Role::Recording);
    if (!recording || (recordingId && recording->id != *recordingId) ||
        !sameFormat(recording->format, playback.format)) {
        return Agreement::RecordingMismatch;
    }
    return currentMatches(snapshot, playback) ?
           Agreement::Match : Agreement::CurrentMismatch;
}
} // namespace bridge::vac
