// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "asio-driver.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>

namespace bridge::asio {
inline long long monotonicNanoseconds() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

class CallbackLog {
  public:
    struct Event {
        unsigned long long callback{};
        long long ns{}, interval{}, previousExec{}, exec{};
        bool consuming{}, gap{}, overrun{};
    };

    struct DriverMessage {
        long long ns{};
        long selector{}, value{};
    };

    static constexpr std::array selectors{kAsioResyncRequest, kAsioResetRequest, kAsioOverload,
                                          kAsioBufferSizeChange, kAsioLatenciesChanged};

    void reset(unsigned long rate, long frames) noexcept {
        rate_ = rate;
        frames_ = frames;
        nominal_ = rate ? static_cast<long long>(frames) * 1'000'000'000 / rate : 0;
        gapThreshold_ = (std::max)(nominal_ * 3 / 2, nominal_ + 2'000'000);
        previousNs_ = previousExec_ = 0;
        callbacks_ = gaps_ = overruns_ = maxInterval_ = maxExec_ = dropped_ = 0;
        transitions_.reset();
        previousBypass_.reset();
        events_.reset();
        firstOverflow_.reset();
        latestOverflow_.reset();
        lastOverflowReported_ = 0;
        for (auto &count : messages_) {
            count = 0;
        }
        for (auto &slot : driverEvents_) {
            slot.state = 0;
        }
    }

    void applied(long long ns, bool bypass) noexcept {
        if (previousBypass_ && *previousBypass_ != bypass && !transitions_.push({ns, bypass})) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
        previousBypass_ = bypass;
    }

    void observe(long long entered, long long finished, bool consuming) noexcept {
        const auto count = callbacks_.fetch_add(1, std::memory_order_relaxed) + 1;
        const auto interval = count > 1 ? entered - previousNs_ : 0;
        const auto exec = finished - entered;
        const bool gap = nominal_ && interval > gapThreshold_;
        const bool overrun = nominal_ && exec >= nominal_;
        if (interval > maxInterval_.load(std::memory_order_relaxed)) {
            maxInterval_.store(interval, std::memory_order_relaxed);
        }
        if (exec > maxExec_.load(std::memory_order_relaxed)) {
            maxExec_.store(exec, std::memory_order_relaxed);
        }
        if (gap || overrun) {
            gaps_.fetch_add(gap, std::memory_order_relaxed);
            overruns_.fetch_add(overrun, std::memory_order_relaxed);
            const Event event{count, entered, interval, previousExec_, exec, consuming, gap, overrun};
            if (!events_.push(event)) {
                dropped_.fetch_add(1, std::memory_order_relaxed);
                firstOverflow_.push(event);
                latestOverflow_.push(event);
            }
        }
        previousNs_ = entered;
        previousExec_ = exec;
    }

    void message(long selector, long value) noexcept {
        const auto found = std::ranges::find(selectors, selector);
        if (found == selectors.end()) {
            return;
        }
        messages_[static_cast<size_t>(found - selectors.begin())].fetch_add(1, std::memory_order_relaxed);
        const DriverMessage event{monotonicNanoseconds(), selector, value};
        for (auto &slot : driverEvents_) {
            unsigned empty = 0;
            if (slot.state.compare_exchange_strong(empty, 1, std::memory_order_acquire)) {
                slot.event = event;
                slot.state.store(2, std::memory_order_release);
                return;
            }
        }
        dropped_.fetch_add(1, std::memory_order_relaxed);
    }

    template<class OnCallback, class OnMessage>
    void drain(OnCallback onCallback, OnMessage onMessage) noexcept {
        struct Pending {
            Event event;
            bool overflow{};
        };
        std::array<Pending, 34> pending{};
        size_t count = 0;
        if (latestOverflow_.pop(pending[count].event)) {
            pending[count++].overflow = true;
        }
        if (firstOverflow_.pop(pending[count].event)) {
            pending[count++].overflow = true;
        }
        for (size_t index = 0; index < 32 && events_.pop(pending[count].event); ++index) {
            ++count;
        }
        std::sort(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(count),
                  [](const Pending &left, const Pending &right) { return left.event.callback < right.event.callback; });
        for (size_t index = 0; index < count; ++index) {
            const auto &[event, overflow] = pending[index];
            if (!overflow || event.callback > lastOverflowReported_) {
                onCallback(event);
                if (overflow) {
                    lastOverflowReported_ = event.callback;
                }
            }
        }
        std::array<DriverMessage, 32> driverPending{};
        count = 0;
        for (auto &slot : driverEvents_) {
            if (slot.state.load(std::memory_order_acquire) == 2) {
                driverPending[count++] = slot.event;
                slot.state.store(0, std::memory_order_release);
            }
        }
        std::sort(driverPending.begin(), driverPending.begin() + static_cast<std::ptrdiff_t>(count),
                  [](const DriverMessage &left, const DriverMessage &right) { return left.ns < right.ns; });
        for (size_t index = 0; index < count; ++index) {
            onMessage(driverPending[index]);
        }
    }

    void report(bool closing) noexcept {
        Transition change{};
        for (unsigned i = 0; i < 32 && transitions_.pop(change); ++i) {
            std::printf("bypass_changed ns=%lld enabled=%d\n", change.ns, change.bypass);
            std::fflush(stdout);
        }
        bool emitted = false;
        drain([&](const Event &event) {
            emitted = true;
            std::printf("asio callback_gap ns=%lld callback=%llu rate=%lu period=%ld nominal_us=%lld interval_us=%lld "
                        "prev_exec_us=%lld exec_us=%lld consuming=%u reason=%s\n",
                        event.ns, event.callback, rate_, frames_, nominal_ / 1000, event.interval / 1000,
                        event.previousExec / 1000, event.exec / 1000, unsigned(event.consuming),
                        event.gap ? (event.overrun ? "both" : "gap") : "overrun");
        }, [&](const DriverMessage &event) {
            emitted = true;
            std::printf("asio driver_message ns=%lld selector=%ld value=%ld\n", event.ns, event.selector, event.value);
        });
        if (closing || emitted) {
            std::printf("asio callback_stats callbacks=%llu gaps=%llu overruns=%llu max_interval_us=%lld max_exec_us=%lld "
                        "dropped_events=%llu resyncs=%llu resets=%llu overloads=%llu buffer_changes=%llu latency_changes=%llu\n",
                        callbacks_.load(), gaps_.load(), overruns_.load(), maxInterval_.load() / 1000,
                        maxExec_.load() / 1000, dropped_.load(), messages_[0].load(), messages_[1].load(),
                        messages_[2].load(), messages_[3].load(), messages_[4].load());
            std::fflush(stdout);
        }
    }

    unsigned long long dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

  private:
    static_assert(std::atomic<unsigned>::is_always_lock_free && std::atomic<long long>::is_always_lock_free &&
                  std::atomic<unsigned long long>::is_always_lock_free);

    template<unsigned Capacity, typename Item = Event>
    class Ring {
      public:
        void reset() noexcept { head_ = tail_ = 0; }
        bool push(const Item &event) noexcept {
            const auto head = head_.load(std::memory_order_relaxed);
            if (head - tail_.load(std::memory_order_acquire) == Capacity) {
                return false;
            }
            entries_[head % Capacity] = event;
            head_.store(head + 1, std::memory_order_release);
            return true;
        }
        bool pop(Item &event) noexcept {
            const auto tail = tail_.load(std::memory_order_relaxed);
            if (tail == head_.load(std::memory_order_acquire)) {
                return false;
            }
            event = entries_[tail % Capacity];
            tail_.store(tail + 1, std::memory_order_release);
            return true;
        }
      private:
        std::array<Item, Capacity> entries_{};
        std::atomic<unsigned> head_{}, tail_{};
    };

    class Latest {
      public:
        void reset() noexcept { writer_ = 0; middle_ = 1; reader_ = 2; }
        void push(const Event &event) noexcept {
            entries_[writer_] = event;
            writer_ = middle_.exchange(writer_ | dirty, std::memory_order_acq_rel) & ~dirty;
        }
        bool pop(Event &event) noexcept {
            if (!(middle_.load(std::memory_order_acquire) & dirty)) {
                return false;
            }
            reader_ = middle_.exchange(reader_, std::memory_order_acq_rel) & ~dirty;
            event = entries_[reader_];
            return true;
        }
      private:
        // Три слота позволяют читателю удерживать снимок, пока пишущий обновляет последний.
        static constexpr unsigned dirty = 4;
        std::array<Event, 3> entries_{};
        unsigned writer_{}, reader_{2};
        std::atomic<unsigned> middle_{1};
    };

    struct DriverSlot {
        std::atomic<unsigned> state{};
        DriverMessage event;
    };
    struct Transition { long long ns; bool bypass; };
    Ring<32, Transition> transitions_;
    std::optional<bool> previousBypass_;
    Ring<32> events_;
    Ring<1> firstOverflow_;
    Latest latestOverflow_;
    std::array<DriverSlot, 32> driverEvents_{};
    std::array<std::atomic<unsigned long long>, selectors.size()> messages_{};
    std::atomic<unsigned long long> callbacks_{}, gaps_{}, overruns_{}, dropped_{};
    std::atomic<long long> maxInterval_{}, maxExec_{};
    unsigned long long lastOverflowReported_{};
    long long nominal_{}, gapThreshold_{}, previousNs_{}, previousExec_{};
    unsigned long rate_{};
    long frames_{};
};
} // namespace bridge::asio
