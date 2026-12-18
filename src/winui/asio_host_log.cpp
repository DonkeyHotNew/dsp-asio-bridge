// SPDX-License-Identifier: GPL-3.0-only
#include "asio_host_log.h"
#include "../common/ascii_text.h"
#include "host-control.h"
#include "host-diagnostics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace bridge::ui {
namespace {
using Clock = AsioHostLog::Clock;
using namespace std::chrono_literals;
constexpr std::size_t sampleLimit = 36'000;
constexpr std::size_t eventLimit = 4'000;
constexpr std::size_t incidentLimit = 24;
constexpr std::size_t incidentLineLimit = 3'600;
constexpr std::size_t timestampLength = 24;
constexpr auto saveInterval = 5min;
constexpr auto context = 5s;
constexpr auto maximumPostWindow = 60s;
constexpr auto engineFields = "_ _ _ _ _ _ _ _ _ _ _ ~";
constexpr auto nativeFields = "rate period left_channel left_type left_name left_bytes "
                              "right_channel right_type right_name right_bytes";

struct DiagnosticPrefix {
    std::string_view prefix;
    std::string_view fields{};
    std::string_view optionalFields{};
};

constexpr auto diagnosticPrefixes = std::to_array<DiagnosticPrefix>({
    {"engine waiting"}, {"engine stopped"}, {"engine asio_no_clock"},
    {"engine buffering ", engineFields}, {"engine running ", engineFields, "ns"},
    {"incident sample engine running ", engineFields, "ns"},
    {"engine unsupported_rate ", "_ _ _ #"}, {"asio supported_rates ", "#"},
    {"asio route ", "backend driver_version first_channel second_channel"},
    {"asio stream_format ", "_ _ _ @ @ _ _"},
    {"vac pcm_format ", "capture rate container_bits valid_bits"},
    {"vac asio_native_format ", "capture output rate period left_channel left_type left_name left_bytes "
                                "right_channel right_type right_name right_bytes"},
    {"hifi asio_native_format ", nativeFields},
    {"hifi asio_native_format ", "capture output rate period left_channel left_type left_name left_bytes "
                                 "right_channel right_type right_name right_bytes"},
    {"hifi pcm_format ", "capture rate container_bits valid_bits"},
    {"hifi fifo_startup_failed ", "capture output reason received_frames packet_frames queued_frames"},
    {"hifi output_stage ", "capture output phase ns rate prefill_frames result"},
    {"hifi asio_started ", "capture output rate period"},
    {"hifi asio_closed ", "capture output first_callback_ns callbacks fifo_consumed_frames native_bytes "
                          "native_nonzero_bytes ns"},
    {"vac fifo_startup_failed ", "capture output reason received_frames packet_frames queued_frames"},
    {"error host exit ", "_"},
    {"host_error ", "op code"},
    {"host_log ", "dropped"},
    {"fifo underrun ", "ns count"}, {"fifo overrun ", "ns count"},
    {"asio launch ", "daemon latency_frames"},
    {"bypass_changed ", "ns enabled"}, {"bypass ", "_ _ _"},
    {"hifi discontinuity ", "ns packet rate frames flags delta_frames elapsed_us started prev_elapsed_us "
                            "prev_position position fill"},
    {"hifi timing ", "rate packets start_us owner_roundtrip_us max_hold_us"},
    {"segment ", "_ _ _ _ _ _ _ _ _"},
    {"asio callback_gap ", "ns callback rate period nominal_us interval_us prev_exec_us exec_us consuming reason"},
    {"asio driver_message ", "ns selector value"},
    {"asio callback_stats ", "callbacks gaps overruns max_interval_us max_exec_us dropped_events "
                             "resyncs resets overloads buffer_changes latency_changes"},
    {"incident begin ", "id trigger cause op code pre_samples dropped sys_cpu_pct"},
    {"incident end ", "id post_samples merged dropped sys_cpu_pct reason"},
    {"vac fifo ", "capture output startup_received_frames startup_retained_frames startup_discarded_frames "
                  "overruns_before_first_callback underruns overruns discontinuities timestamp_errors "
                  "superseded_frames unsupported_frames startup_failure",
                  "vac_period_ms vac_overflows vac_underflows"},
    {"capture_mmcss registered Pro Audio", ""}, {"capture_mmcss reverted", ""},
    {"capture_mmcss unavailable ", "_"}, {"capture_mmcss revert_failed ", "_"},
    {"vac wavert_buffer ", "capture ns requested_bytes actual_bytes buffer_frames notified "
                           "vac_period_ms vac_overflows vac_underflows"},
    {"vac wavert_discontinuity ", "capture ns reason delta_frames capacity_frames elapsed_ms "
                                  "vac_period_ms vac_overflows vac_underflows"},
    {"vac clock_applied ", "capture ns rate factor result"},
    {"vac clock_error ", "capture ns rate factor result"},
    {"vac clock_error ", "capture ns restore"},
    {"vac pb_observed ", "capture ns status pb rc pb_id ks rate bits channels current_match previous_poll_ns "
                          "read_begin_ns result"},
    {"vac recording_open ", "capture ns attempt next_capture pb_id poll_ns open_begin_ns filter_ready_ns "
                             "pin_ready_ns clock_ready_ns result"},
    {"vac output_stage ", "capture output phase ns rate prefill_frames result"},
    {"vac asio_started ", "capture output rate period"},
    {"vac asio_closed ", "capture output first_callback_ns callbacks fifo_consumed_frames native_bytes "
                         "native_nonzero_bytes ns"},
    {"hifi unsupported_input_format ", "_ _ _"},
    {"hifi input_format_match", ""},
    {"etw_selected=", "_ duplicates other_endpoints wrong_source unrecognized lost flush_status"},
});
std::string_view takeWord(std::string_view &fields) {
    const auto end = fields.find(' ');
    const auto word = fields.substr(0, end);
    fields = end == std::string_view::npos ? std::string_view{} : fields.substr(end + 1);
    return word;
}

template<class Integer>
std::optional<Integer> number(std::string_view value, int base = 10) noexcept {
    if (value.empty()) {
        return {};
    }
    Integer result{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result, base);
    return error == std::errc{} && end == value.data() + value.size() ? std::optional{result} : std::nullopt;
}

bool nativeType(std::string_view value) {
    return value == "ASIOSTInt16LSB" || value == "ASIOSTInt24LSB" || value == "ASIOSTInt32LSB" || value == "unknown";
}

bool diagnosticValue(std::string_view prefix, std::string_view field, std::string_view value) {
    if (field == "@") {
        return nativeType(value);
    }
    if (field == "#") {
        if (value == "-") {
            return true;
        }
        for (;;) {
            const auto comma = value.find(',');
            if (!number<unsigned>(value.substr(0, comma))) {
                return false;
            }
            if (comma == std::string_view::npos) {
                return true;
            }
            value.remove_prefix(comma + 1);
        }
    }
    if (field == "~") {
        const auto point = value.find('.');
        return value == "-" || (point != std::string_view::npos && point + 2 == value.size() &&
            (value.substr(0, point) == "-0" || number<int>(value.substr(0, point))) &&
            number<unsigned>(value.substr(point + 1)));
    }
    if (field == "op") {
        return (prefix == "incident begin " && value == "-") ||
            std::ranges::find(host::errorOperations, value) != host::errorOperations.end();
    }
    if (field == "backend") {
        return value == "vac" || value == "hifi";
    }
    if (field == "driver_version") {
        if (value == "unknown") {
            return true;
        }
        for (int part = 0; part < 4; ++part) {
            const auto dot = value.find('.');
            const auto component = value.substr(0, dot);
            if (!number<std::uint16_t>(component) || (component.size() > 1 && component.front() == '0')) {
                return false;
            }
            if (dot == std::string_view::npos) {
                return part == 3;
            }
            value.remove_prefix(dot + 1);
        }
        return false;
    }
    if (field == "left_name" || field == "right_name") {
        return nativeType(value);
    }
    if (field == "trigger") {
        constexpr auto triggers = std::to_array<std::string_view>({
            "hifi_discontinuity", "fifo_underrun", "fifo_overrun", "wavert_discontinuity", "asio_callback_gap",
            "asio_driver_message", "host_error", "host_exit",
        });
        return std::ranges::find(triggers, value) != triggers.end();
    }
    if (field == "cause") {
        constexpr auto causes = std::to_array<std::string_view>({
            "input_discontinuity", "asio_late_callback", "dsp_overrun", "driver_signal", "win32_error", "undetermined",
        });
        return std::ranges::find(causes, value) != causes.end();
    }
    if (field == "sys_cpu_pct") {
        const auto cpu = number<int>(value);
        return cpu && *cpu >= -1 && *cpu <= 100;
    }
    if (field == "phase") {
        constexpr auto phases = std::to_array<std::string_view>({
            "first_capture_packet", "first_fifo_packet", "prefill_ready", "rate_begin", "rate_end",
            "buffers_begin", "buffers_end", "start_begin", "start_end", "close_begin", "stop_end",
            "dispose_end", "first_callback", "first_fifo_callback",
        });
        return std::ranges::find(phases, value) != phases.end();
    }
    if (field == "reason") {
        if (prefix == "asio callback_gap ") {
            return value == "gap" || value == "overrun" || value == "both";
        }
        if (prefix == "incident end ") {
            return value == "complete" || value == "stopped" || value == "limit";
        }
        if (prefix == "vac fifo_startup_failed " || prefix == "hifi fifo_startup_failed ") {
            return value == "packet_capacity" || value == "prefill_capacity" || value == "period_reserve";
        }
        return value == "cursor_reset" || value == "aged_out" || value == "delta_overflow" || value == "vac_overflow";
    }
    if (field == "startup_failure") {
        return value == "-" || value == "packet_capacity" || value == "prefill_capacity" || value == "period_reserve";
    }
    if ((field == "code" || field == "result" || field == "restore") && value.starts_with("0x")) {
        return number<std::uint32_t>(value.substr(2), 16).has_value();
    }
    if (field == "code") {
        return number<std::uint32_t>(value).has_value() || number<std::int32_t>(value).has_value();
    }
    if (field == "started" || field == "enabled" || field == "daemon") {
        return value == "0" || value == "1";
    }
    if (prefix == "hifi discontinuity " || prefix == "hifi timing " || prefix == "bypass_changed " ||
        prefix == "asio launch " || prefix == "bypass ") {
        if (field == "delta_frames") {
            return value == "-" || number<long long>(value).has_value();
        }
        if ((field == "position" || field == "prev_position") && value == "-") {
            return true;
        }
        if (field == "elapsed_us" || field == "prev_elapsed_us" || field == "start_us" ||
            field == "owner_roundtrip_us") {
            return value == "-1" || number<std::uint64_t>(value).has_value();
        }
        return number<std::uint64_t>(value).has_value();
    }
    if (field == "consuming" || field == "notified") {
        return value == "0" || value == "1";
    }
    return number<std::uint64_t>(value).has_value() || number<std::int64_t>(value).has_value();
}

bool diagnosticFields(std::string_view &message, std::string_view prefix, std::string_view fields) {
    while (!fields.empty()) {
        const auto field = takeWord(fields);
        auto token = takeWord(message);
        if (field != "_" && field != "#" && field != "@" && field != "~") {
            if (!token.starts_with(field) || token.size() <= field.size() || token[field.size()] != '=') {
                return false;
            }
            token.remove_prefix(field.size() + 1);
        }
        if (!diagnosticValue(prefix, field, token)) {
            return false;
        }
    }
    return true;
}

bool allowedDiagnostic(std::string_view message) {
    if (message.empty() || message.back() == ' ' || message.size() > 512 - timestampLength ||
        message.find_first_of("\\/:%\r\n\t") != std::string_view::npos) {
        return false;
    }
    for (const auto &rule : diagnosticPrefixes) {
        if (!message.starts_with(rule.prefix)) {
            continue;
        }
        auto fields = message.substr(rule.prefix.size());
        if (diagnosticFields(fields, rule.prefix, rule.fields) &&
            (fields.empty() || (!rule.optionalFields.empty() && diagnosticFields(fields, rule.prefix,
                                                                               rule.optionalFields) &&
                                fields.empty()))) {
            return true;
        }
    }
    return false;
}

std::string_view named(std::string_view line, std::string_view field) {
    while (!line.empty()) {
        const auto token = takeWord(line);
        if (token.starts_with(field) && token.size() > field.size() && token[field.size()] == '=') {
            return token.substr(field.size() + 1);
        }
    }
    return {};
}

Clock::time_point hostTime(std::string_view line, Clock::time_point arrival) {
    const auto stamp = number<long long>(named(line, "ns"));
    if (!stamp || *stamp < 0 || std::chrono::nanoseconds{*stamp} > arrival.time_since_epoch() + 1s) {
        return arrival;
    }
    return Clock::time_point{std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds{*stamp})};
}

std::string date(SYSTEMTIME time = {}) {
    if (!time.wYear) {
        GetLocalTime(&time);
    }
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} ",
                       time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
}

bool validDate(std::string_view line) {
    constexpr std::string_view shape = "0000-00-00 00:00:00.000 ";
    if (line.size() <= shape.size()) {
        return false;
    }
    for (std::size_t index = 0; index < shape.size(); ++index) {
        if (shape[index] == '0' ? (line[index] < '0' || line[index] > '9') : line[index] != shape[index]) {
            return false;
        }
    }
    return true;
}

struct Entry {
    Clock::time_point time;
    std::string stamp, message;
    bool safe = true;

    bool sample() const noexcept { return safe && message.starts_with("engine running "); }
};

struct Trigger {
    std::string_view name, cause;
    std::string_view operation = "-";
    std::uint32_t code{};
};

std::optional<Trigger> triggerFor(std::string_view message) {
    if (message.starts_with("fifo underrun ")) {
        return Trigger{"fifo_underrun", "undetermined"};
    }
    if (message.starts_with("fifo overrun ")) {
        return Trigger{"fifo_overrun", "undetermined"};
    }
    if (message.starts_with("hifi discontinuity ")) {
        return Trigger{"hifi_discontinuity", "input_discontinuity"};
    }
    if (message.starts_with("vac wavert_discontinuity ")) {
        return Trigger{"wavert_discontinuity", "input_discontinuity"};
    }
    if (message.starts_with("asio callback_gap ")) {
        return Trigger{"asio_callback_gap", named(message, "reason") == "overrun" ? "dsp_overrun" : "asio_late_callback"};
    }
    if (message.starts_with("asio driver_message ")) {
        return Trigger{"asio_driver_message", "driver_signal"};
    }
    if (message.starts_with("host_error ")) {
        const auto code = named(message, "code");
        const auto value = code.starts_with("0x") ? number<std::uint32_t>(code.substr(2), 16).value_or(0)
            : static_cast<std::uint32_t>(number<std::int64_t>(code).value_or(0));
        return Trigger{"host_error", "win32_error", named(message, "op"), value};
    }
    if (message.starts_with("error host exit ")) {
        return Trigger{"host_exit", "undetermined"};
    }
    return {};
}

struct FifoCounters {
    std::uint64_t underruns{}, overruns{};
};

using VacSegment = std::pair<std::uint64_t, std::uint64_t>;

VacSegment vacSegment(std::string_view line) {
    return {number<std::uint64_t>(named(line, "capture")).value_or(0),
            number<std::uint64_t>(named(line, "output")).value_or(0)};
}

FifoCounters positionalCounters(std::string_view fields, unsigned skip) {
    for (unsigned index = 0; index < skip; ++index) {
        takeWord(fields);
    }
    return {number<std::uint64_t>(takeWord(fields)).value_or(0),
            number<std::uint64_t>(takeWord(fields)).value_or(0)};
}

class CpuUsage {
  public:
    int percent() const noexcept { return percent_; }

    void update() noexcept {
        const auto now = Clock::now();
        if (now < next_) {
            return;
        }
        next_ = now + 1s;
        FILETIME idle{}, kernel{}, user{};
        if (!GetSystemTimes(&idle, &kernel, &user)) {
            percent_ = -1;
            return;
        }
        const auto idleTicks = ticks(idle);
        const auto totalTicks = ticks(kernel) + ticks(user);
        if (totalTicks > total_ && total_ && idleTicks >= idle_) {
            const auto elapsed = totalTicks - total_;
            const auto idleElapsed = (std::min)(elapsed, idleTicks - idle_);
            percent_ = static_cast<int>(100 * (elapsed - idleElapsed) / elapsed);
        }
        idle_ = idleTicks;
        total_ = totalTicks;
    }

  private:
    static std::uint64_t ticks(FILETIME time) noexcept {
        return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
    }

    Clock::time_point next_{};
    std::uint64_t idle_{}, total_{};
    int percent_ = -1;
};
} // namespace

class AsioHostLog::Writer {
  public:
    Writer(std::filesystem::path file, WriterOptions options, bool snapshotNeeded)
        : file_(std::move(file)), options_(std::move(options)), snapshotNeeded_(snapshotNeeded),
          worker_([this] { run(); }) {}

    ~Writer() {
        request(Action::Shutdown, Clock::now());
        worker_.join();
    }

    void add(std::string_view line, Clock::time_point now) {
        SYSTEMTIME local{};
        GetLocalTime(&local);
        const std::lock_guard lock(mutex_);
        if (queue_.size() == options_.queueLimit) {
            ++queueDrops_;
            return;
        }
        queue_.push_back({now, local, std::string{line}});
    }

    void publish(Clock::time_point now) {
        {
            const std::lock_guard lock(mutex_);
            wakeTime_ = now;
        }
        ready_.notify_one();
    }

    enum class Action { Flush, Finish, Export, Shutdown, Enable, Disable };
    bool continuous() const noexcept { return continuous_.load(); }

    bool request(Action action, Clock::time_point now, std::wstring_view version = {}) {
        Request request{action, now, version};
        std::unique_lock lock(mutex_);
        complete_.wait(lock, [&] { return request_ == nullptr; });
        request_ = &request;
        ready_.notify_one();
        complete_.wait(lock, [&] { return request.done; });
        return request.saved;
    }

  private:
    struct QueuedLine {
        Clock::time_point arrival;
        SYSTEMTIME local;
        std::string line;
    };

    struct Request {
        Action action;
        Clock::time_point time;
        std::wstring_view version;
        bool done{}, saved{};
    };

    struct Incident {
        Clock::time_point start, until;
        std::string stamp, trigger, cause, operation;
        std::uint32_t code;
        int initialCpu;
        std::uint64_t initialDrops;
        std::vector<Entry> records;
        std::size_t merged{}, omitted{};
    };

    void run() {
        for (;;) {
            std::deque<QueuedLine> batch;
            Request *request{};
            std::uint64_t drops{};
            Clock::time_point now;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return wakeTime_ || request_; });
                batch.swap(queue_);
                drops = queueDrops_;
                request = request_;
                now = request ? request->time : *wakeTime_;
                wakeTime_.reset();
            }
            bool saved{};
            try {
                // Anchor both appends and rewrites to the first queued line, not to a format change.
                if (!nextSave_ && !batch.empty()) nextSave_ = batch.front().arrival + saveInterval;
                cpu_.update();
                if (drops != dropped_) {
                    dropped_ = drops;
                    appendEvent(date() + std::format("host_log dropped={}", dropped_));
                }
                if (continuous() && !batch.empty()) {
                    try {
                        if (!appendContinuous(batch)) continuous_ = false;
                    } catch (...) {
                        continuous_ = false; // Never drop the main log on a sidecar failure.
                    }
                }
                consume(batch);
                const bool toggle = request && (request->action == Action::Enable || request->action == Action::Disable);
                if (request && !toggle && request->action != Action::Flush) {
                    closeIncident("stopped");
                    if (request->action == Action::Finish) {
                        recentSamples_.clear();
                        recentEvents_.clear();
                        counters_ = {};
                        activeVacSegment_.reset();
                    }
                } else if (incident_ && now > incident_->until + 2 * host::telemetryInterval) {
                    closeElapsedIncident();
                }
                // The last launch-header line makes the route available immediately.
                const bool startup = std::exchange(launchReady_, false);
                saved = save(now, (request && !toggle) || options_.liveFixture || startup);
                if (toggle) {
                    continuous_ = request->action == Action::Enable && prepareContinuous();
                    saved = continuous() == (request->action == Action::Enable);
                }
                if (request && request->action == Action::Finish && saved) nextSave_.reset();
                if (saved && request && request->action == Action::Export) {
                    saved = exportFile(request->version);
                }
            } catch (...) {
                snapshotNeeded_ = true;
                saved = false;
            }
            if (request) {
                const bool shutdown = request->action == Action::Shutdown;
                {
                    const std::lock_guard lock(mutex_);
                    request->saved = saved;
                    request->done = true;
                    request_ = nullptr;
                }
                complete_.notify_all();
                if (shutdown) {
                    return;
                }
            } else if (options_.afterPublish) {
                options_.afterPublish();
            }
        }
    }

    void consume(const std::deque<QueuedLine> &batch) {
        constexpr std::string_view running = "engine running ";
        std::vector<Entry> entries;
        entries.reserve(batch.size());
        for (const auto &row : batch) {
            const auto stamp = date(row.local);
            if (!allowedDiagnostic(row.line)) {
                entries.push_back({row.arrival, stamp, ascii::encode(std::string_view{row.line}), false});
                continue;
            }
            // Preserve launch groups in pipe order, independently of the rolling event queue.
            const std::string_view header = row.line;
            if (header.starts_with("asio launch ") || header.starts_with("asio route ") ||
                header.starts_with("asio supported_rates ")) {
                if (headers_.empty() || header.starts_with("asio launch ") ||
                    (header.starts_with("asio route ") && !headers_.back().endsWithLaunch) ||
                    (header.starts_with("asio supported_rates ") && headers_.back().hasRates)) {
                    headers_.emplace_back();
                    if (headers_.size() > 32) {
                        headers_.pop_front();
                    }
                }
                auto &group = headers_.back();
                group.endsWithLaunch = header.starts_with("asio launch ");
                group.hasRates |= header.starts_with("asio supported_rates ");
                group.lines.push_back(stamp + row.line);
                launchReady_ |= group.hasRates && group.lines.size() == 3;
                snapshotNeeded_ = true;
                continue;
            }
            const auto time = hostTime(row.line, row.arrival);
            entries.push_back({time, stamp, row.line});
            std::optional<FifoCounters> fifo;
            const auto line = std::string_view{row.line};
            if (line.starts_with(running)) {
                fifo = positionalCounters(line.substr(running.size()), 9);
            } else if (line.starts_with("segment ")) {
                activeVacSegment_.reset();
                fifo = positionalCounters(line.substr(8), 5);
            } else if (line.starts_with("vac asio_started ")) {
                activeVacSegment_ = vacSegment(line);
            } else if (line.starts_with("vac fifo ")) {
                if (activeVacSegment_ && *activeVacSegment_ != vacSegment(line)) {
                    continue;
                }
                fifo = FifoCounters{number<std::uint64_t>(named(line, "underruns")).value_or(0),
                                    number<std::uint64_t>(named(line, "overruns")).value_or(0)};
            } else if (line.starts_with("asio stream_format ")) {
                counters_ = {};
            }
            if (fifo) {
                const auto emit = [&](std::string_view direction, std::uint64_t count, std::uint64_t previous) {
                    if (count > previous || (count && count < previous)) {
                        const auto stampNs = std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch());
                        entries.push_back({time, stamp, std::format("fifo {} ns={} count={}", direction,
                            stampNs.count(), count > previous ? count - previous : count)});
                    }
                };
                emit("underrun", fifo->underruns, counters_.underruns);
                emit("overrun", fifo->overruns, counters_.overruns);
                counters_ = *fifo;
            }
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [](const Entry &left, const Entry &right) { return left.time < right.time; });
        for (auto &entry : entries) {
            record(std::move(entry));
        }
    }

    void record(Entry entry) {
        const auto trigger = entry.safe ? triggerFor(entry.message) : std::nullopt;
        if (incident_ && (entry.time > incident_->until + 2 * host::telemetryInterval ||
                          (trigger && entry.time > incident_->until))) {
            closeElapsedIncident();
        }
        if (!entry.safe) {
            appendEvent(entry.stamp + entry.message);
            return;
        }
        if (trigger) {
            if (incident_) {
                ++incident_->merged;
                if (incident_->cause == "undetermined" && trigger->cause != "undetermined") {
                    incident_->cause = trigger->cause;
                }
                if (trigger->cause == "win32_error") {
                    if (incident_->operation == "-" && trigger->operation != "-") {
                        incident_->operation = trigger->operation;
                    }
                    if (incident_->code == 0 && trigger->code != 0) {
                        incident_->code = trigger->code;
                    }
                }
                const auto previousEnd = incident_->until;
                incident_->until = (std::min)(incident_->start + maximumPostWindow,
                                              (std::max)(incident_->until, entry.time + context));
                if (incident_->until > previousEnd) {
                    for (const auto *history : {&recentSamples_, &recentEvents_}) {
                        for (const auto &previous : *history) {
                            if (previous.time > previousEnd) {
                                retain(previous);
                            }
                        }
                    }
                }
            } else {
                openIncident(entry, *trigger);
            }
        }
        if (incident_) {
            retain(entry);
        }
        if (entry.sample()) {
            const auto second = std::chrono::floor<std::chrono::seconds>(entry.time);
            if (!lastSample_ || second > *lastSample_) {
                lastSample_ = second;
                samples_.push_back(entry.stamp + entry.message);
                if (samples_.size() > sampleLimit) {
                    samples_.pop_front();
                    snapshotNeeded_ = true;
                }
            }
            remember(recentSamples_, std::move(entry), 52);
        } else {
            appendEvent(entry.stamp + entry.message);
            remember(recentEvents_, std::move(entry), 256);
        }
    }

    static void remember(std::deque<Entry> &history, Entry entry, std::size_t limit) {
        const auto after = std::upper_bound(history.begin(), history.end(), entry.time,
            [](auto time, const Entry &previous) { return time < previous.time; });
        history.insert(after, std::move(entry));
        const auto earliest = history.back().time - context;
        while (history.size() > limit || history.front().time < earliest) {
            history.pop_front();
        }
    }

    void openIncident(const Entry &entry, const Trigger &trigger) {
        incident_.emplace(Incident{entry.time, entry.time + context, entry.stamp, std::string{trigger.name},
            std::string{trigger.cause}, std::string{trigger.operation}, trigger.code, cpu_.percent(), dropped_, {}});
        for (const auto *history : {&recentSamples_, &recentEvents_}) {
            for (const auto &previous : *history) {
                retain(previous);
            }
        }
    }

    void retain(const Entry &entry) {
        if (entry.time < incident_->start - context || entry.time > incident_->until) {
            return;
        }
        if (incident_->records.size() < incidentLineLimit - 2) {
            incident_->records.push_back(entry);
        } else {
            ++incident_->omitted;
        }
    }

    void closeElapsedIncident() {
        closeIncident(incident_->until == incident_->start + maximumPostWindow ? "limit" : "complete");
    }

    void closeIncident(std::string_view reason) {
        if (!incident_) {
            return;
        }
        auto incident = std::move(*incident_);
        incident_.reset();
        std::stable_sort(incident.records.begin(), incident.records.end(),
                         [](const Entry &left, const Entry &right) { return left.time < right.time; });
        std::size_t pre{}, post{};
        std::vector<std::string> block(1);
        for (auto &entry : incident.records) {
            if (entry.sample()) {
                if (entry.time < incident.start) {
                    ++pre;
                } else {
                    ++post;
                }
                block.push_back(entry.stamp + "incident sample " + entry.message);
            } else {
                block.push_back(entry.stamp + entry.message);
            }
        }
        const auto id = ++incidentId_;
        block.front() = incident.stamp + std::format(
            "incident begin id={} trigger={} cause={} op={} code={} pre_samples={} dropped={} sys_cpu_pct={}",
            id, incident.trigger, incident.cause, incident.operation,
            incident.code ? std::format("0x{:08X}", incident.code) : "0", pre, incident.initialDrops, incident.initialCpu);
        block.push_back(date() + std::format(
            "incident end id={} post_samples={} merged={} dropped={} sys_cpu_pct={} reason={}",
            id, post, incident.merged, dropped_ + incident.omitted, cpu_.percent(), reason));
        incidentLines_ += block.size();
        incidents_.push_back(std::move(block));
        snapshotNeeded_ |= writtenSamples_ != 0;
        while (incidents_.size() > incidentLimit || incidentLines_ > incidentLineLimit) {
            incidentLines_ -= incidents_.front().size();
            incidents_.pop_front();
            snapshotNeeded_ = true;
        }
    }

    void appendEvent(std::string line) {
        events_.push_back(std::move(line));
        snapshotNeeded_ |= writtenIncidents_ != 0 || writtenSamples_ != 0;
        if (events_.size() > eventLimit) {
            events_.pop_front();
            snapshotNeeded_ = true;
        }
    }

    bool save(Clock::time_point now, bool force) {
        if (!snapshotNeeded_ && writtenEvents_ == events_.size() && writtenIncidents_ == incidents_.size() &&
            writtenSamples_ == samples_.size()) {
            return true;
        }
        if (!force && nextSave_ && now < *nextSave_) return true;
        if (!nextSave_ || now >= *nextSave_) {
            // Keep the original cadence even if a publish tick arrives late.
            const auto due = nextSave_.value_or(now);
            nextSave_ = due + ((now - due) / saveInterval + 1) * saveInterval;
        }
        const bool snapshot = snapshotNeeded_;
        auto target = file_;
        std::uintmax_t priorSize{};
        if (snapshot) {
            target += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        } else if (options_.afterWrite) {
            std::error_code error;
            priorSize = std::filesystem::file_size(file_, error);
            if (error) {
                snapshotNeeded_ = true;
                return false;
            }
        }
        if (options_.beforeWrite) {
            options_.beforeWrite();
        }
        std::ofstream output(target, std::ios::binary | (snapshot ? std::ios::trunc : std::ios::app));
        write(output, snapshot ? 0 : writtenEvents_, snapshot ? 0 : writtenIncidents_, snapshot ? 0 : writtenSamples_);
        output.close();
        if (output && options_.afterWrite) {
            std::error_code error;
            const auto size = std::filesystem::file_size(target, error);
            if (!error && size >= priorSize) {
                options_.afterWrite(size - priorSize);
            }
        }
        const bool saved = output && (!snapshot ||
            MoveFileExW(target.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        if (saved) {
            writtenEvents_ = events_.size();
            writtenIncidents_ = incidents_.size();
            writtenSamples_ = samples_.size();
        } else if (snapshot) {
            std::error_code error;
            std::filesystem::remove(target, error);
        }
        snapshotNeeded_ = !saved;
        return saved;
    }

    void write(std::ostream &output, std::size_t firstEvent, std::size_t firstIncident, std::size_t firstSample) const {
        if (snapshotNeeded_) {
            for (const auto &group : headers_) {
                for (const auto &line : group.lines) {
                    output << line << '\n';
                }
            }
        }
        for (auto index = firstEvent; index < events_.size(); ++index) {
            output << events_[index] << '\n';
        }
        for (auto index = firstIncident; index < incidents_.size(); ++index) {
            for (const auto &line : incidents_[index]) {
                output << line << '\n';
            }
        }
        if (firstSample == 0 && !samples_.empty()) {
            output << "[engine telemetry]\n";
        }
        for (auto index = firstSample; index < samples_.size(); ++index) {
            output << samples_[index] << '\n';
        }
    }

    // A separate append-only trace keeps the last packets even if the UI exits
    // without finishing the segment. Only the writer thread touches the files.
    bool prepareContinuous() {
        const auto path = file_.parent_path() / L"asio-continuous.log";
        std::ofstream output(path, std::ios::binary | std::ios::app);
        if (!output) return false;
        output.close();
        std::error_code error;
        continuousBytes_ = std::filesystem::file_size(path, error);
        if (error || continuousBytes_ > options_.continuousPartLimit) return false;
        // A crash may leave a syntactically valid prefix (e.g. a truncated error code).
        // Discard only the unfinished tail, never turn it into a complete record.
        if (continuousBytes_) {
            std::ifstream input(path, std::ios::binary);
            const auto length = static_cast<std::size_t>((std::min)(continuousBytes_, std::uintmax_t{513}));
            std::string tail(length, '\0');
            input.seekg(-static_cast<std::streamoff>(length), std::ios::end);
            if (!input.read(tail.data(), static_cast<std::streamsize>(length))) return false;
            input.close();
            if (tail.back() != '\n') {
                const auto pos = tail.rfind('\n');
                if (pos == std::string::npos && length < continuousBytes_) return false;
                continuousBytes_ -= length - (pos == std::string::npos ? 0 : pos + 1);
                std::filesystem::resize_file(path, continuousBytes_, error);
                if (error) return false;
            }
        }
        return true;
    }

    bool appendContinuous(const std::deque<QueuedLine> &batch) {
        const auto path = file_.parent_path() / L"asio-continuous.log";
        std::ofstream output;
        for (const auto &row : batch) {
            if (!allowedDiagnostic(row.line) || row.line.find_first_of("\r\n") != std::string::npos) continue;
            const auto line = date(row.local) + row.line + '\n';
            if (line.size() > options_.continuousPartLimit) return false;
            if (continuousBytes_ + line.size() > options_.continuousPartLimit) {
                if (output.is_open()) output.close();
                const auto previous = file_.parent_path() / L"asio-continuous.previous.log";
                if (!output || !MoveFileExW(path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
                continuousBytes_ = 0;
            }
            if (!output.is_open()) output.open(path, std::ios::binary | std::ios::app);
            if (!(output << line)) return false;
            continuousBytes_ += line.size();
        }
        if (output.is_open()) output.close();
        return static_cast<bool>(output);
    }

    bool exportFile(std::wstring_view version) const {
        const auto directory = file_.parent_path();
        const auto destination = directory / L"asio-diagnostics.txt";
        const auto temporary = directory / L"asio-diagnostics.tmp";
        std::ofstream output(temporary, std::ios::trunc);
        output << "DSP ASIO Bridge " << ascii::encode(version) << '\n';
        const auto copy = [&](const auto &file, bool previous, bool trace = false) {
            std::ifstream input(file);
            for (std::string line; std::getline(input, line);) {
                if ((trace && input.eof()) || !validDate(line)) {
                    continue;
                }
                // Preserve the previous route across upgrades, but never present an old
                // driver-specific ASIO integer as a DLL file version.
                const auto message = std::string_view{line}.substr(timestampLength);
                if (previous && message.starts_with("asio route ")) {
                    const auto legacy = named(message, "driver_version");
                    if (number<std::int32_t>(legacy)) {
                        line.replace(legacy.data() - line.data(), legacy.size(), "unknown");
                    }
                }
                if (allowedDiagnostic(std::string_view{line}.substr(timestampLength))) {
                    output << line << '\n';
                }
            }
        };
        for (const auto *name : {L"asio-continuous.previous.log", L"asio-continuous.log"}) {
            const auto part = directory / name;
            std::error_code error;
            const auto length = std::filesystem::file_size(part, error);
            if (error || !length || length > options_.continuousPartLimit) continue;
            output << (name == std::wstring_view{L"asio-continuous.log"} ?
                       "[continuous latest]\n" : "[continuous earlier]\n");
            copy(part, false, true);
        }
        output << "[previous session]\n";
        copy(directory / L"asio-host.previous.log", true);
        output << "[current session]\n";
        copy(file_, false);
        output.close();
        if (output && MoveFileExW(temporary.c_str(), destination.c_str(),
                                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return true;
        }
        std::error_code error;
        std::filesystem::remove(temporary, error);
        return false;
    }

    const std::filesystem::path file_;
    const WriterOptions options_;
    std::mutex mutex_;
    std::condition_variable ready_, complete_;
    std::deque<QueuedLine> queue_;
    std::uint64_t queueDrops_{};
    std::optional<Clock::time_point> wakeTime_;
    Request *request_{};

    CpuUsage cpu_;
    FifoCounters counters_;
    std::optional<VacSegment> activeVacSegment_;
    struct LaunchHeader {
        std::vector<std::string> lines;
        bool endsWithLaunch{}, hasRates{};
    };
    std::deque<LaunchHeader> headers_;
    std::deque<std::string> events_, samples_;
    std::deque<std::vector<std::string>> incidents_;
    std::deque<Entry> recentSamples_, recentEvents_;
    std::optional<Incident> incident_;
    std::optional<std::chrono::time_point<Clock, std::chrono::seconds>> lastSample_;
    std::optional<Clock::time_point> nextSave_;
    std::size_t writtenEvents_{}, writtenIncidents_{}, writtenSamples_{};
    std::size_t incidentLines_{}, incidentId_{};
    std::uint64_t dropped_{};
    std::atomic_bool continuous_{};
    std::uintmax_t continuousBytes_{};
    bool snapshotNeeded_{}, launchReady_{};
    std::thread worker_;
};

AsioHostLog::AsioHostLog(const std::filesystem::path &directory) : AsioHostLog(directory, WriterOptions{}) {}

AsioHostLog::AsioHostLog(const std::filesystem::path &directory, WriterOptions options) {
    if (directory.empty()) {
        return;
    }
    const auto file = directory / L"asio-host.log";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        return;
    }
    const auto size = std::filesystem::file_size(file, error);
    if (error && error != std::errc::no_such_file_or_directory) {
        return;
    }
    if (!error && size && !MoveFileExW(file.c_str(), (directory / L"asio-host.previous.log").c_str(),
                                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return;
    }
    std::ofstream empty(file, std::ios::trunc);
    empty.close();
    writer_ = std::make_unique<Writer>(file, std::move(options), !empty);
}

AsioHostLog::~AsioHostLog() = default;

void AsioHostLog::add(std::string_view line, Clock::time_point now) {
    if (writer_) {
        writer_->add(line, now);
    }
}

void AsioHostLog::publish(bool force, Clock::time_point now) {
    if (writer_) {
        if (force) {
            writer_->request(Writer::Action::Flush, now);
        } else {
            writer_->publish(now);
        }
    }
}

void AsioHostLog::finish(Clock::time_point now) {
    if (writer_) {
        writer_->request(Writer::Action::Finish, now);
    }
}

bool AsioHostLog::setContinuous(bool enabled) {
    return writer_ && writer_->request(enabled ? Writer::Action::Enable : Writer::Action::Disable, Clock::now());
}

bool AsioHostLog::continuous() const noexcept {
    return writer_ && writer_->continuous();
}

bool AsioHostLog::exportDiagnostics(std::wstring_view version, Clock::time_point now) {
    return writer_ && writer_->request(Writer::Action::Export, now, version);
}
} // namespace bridge::ui
