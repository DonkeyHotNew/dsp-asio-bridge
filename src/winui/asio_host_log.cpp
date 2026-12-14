// SPDX-License-Identifier: GPL-3.0-only
#include "asio_host_log.h"
#include "../common/ascii_text.h"
#include "host-control.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <optional>
#include <utility>

namespace bridge::ui {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto sampleLimit = static_cast<std::size_t>(std::chrono::hours(1) / host::telemetryInterval);
constexpr std::size_t eventLimit = 4'000;
constexpr std::size_t timestampLength = 24;
struct DiagnosticPrefix {
    std::string_view prefix;
    std::optional<std::string_view> fields{};
    std::string_view optionalFields{};
};

constexpr auto diagnosticPrefixes = std::to_array<DiagnosticPrefix>({
    {"engine waiting", ""}, {"engine buffering "}, {"engine running "}, {"engine asio_no_clock", ""},
    {"engine unsupported_rate "}, {"asio supported_rates "}, {"asio route "}, {"asio stream_format "},
    {"vac pcm_format "}, {"vac asio_native_format "}, {"hifi asio_native_format "},
    {"vac fifo_startup_failed "}, {"error host exit ", "_"},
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
constexpr auto snapshotInterval = std::chrono::seconds(5);

std::string_view takeWord(std::string_view &fields) {
    const auto end = fields.find(' ');
    const auto word = fields.substr(0, end);
    fields = end == std::string_view::npos ? std::string_view{} : fields.substr(end + 1);
    return word;
}

bool number(std::string_view value) {
    if (value.starts_with('-')) {
        value.remove_prefix(1);
    }
    const bool hex = value.starts_with("0x");
    if (hex) {
        value.remove_prefix(2);
    }
    return !value.empty() && value.find_first_not_of(hex ? "0123456789ABCDEFabcdef" : "0123456789") ==
                                 std::string_view::npos;
}

bool diagnosticValue(std::string_view field, std::string_view value) {
    if (field == "phase") {
        constexpr auto phases = std::to_array<std::string_view>({
            "first_capture_packet", "first_fifo_packet", "prefill_ready", "rate_begin", "rate_end",
            "buffers_begin", "buffers_end", "start_begin", "start_end", "close_begin", "stop_end",
            "dispose_end", "first_callback", "first_fifo_callback",
        });
        return std::ranges::find(phases, value) != phases.end();
    }
    if (field == "reason") {
        return value == "cursor_reset" || value == "aged_out" || value == "delta_overflow" || value == "vac_overflow";
    }
    if (field == "startup_failure") {
        return value == "-" || value == "packet_capacity" || value == "prefill_capacity" || value == "period_reserve";
    }
    return number(value);
}

bool diagnosticFields(std::string_view &message, std::string_view fields) {
    while (!fields.empty()) {
        const auto field = takeWord(fields);
        auto token = takeWord(message);
        if (field != "_") {
            if (!token.starts_with(field) || token.size() <= field.size() || token[field.size()] != '=') {
                return false;
            }
            token.remove_prefix(field.size() + 1);
        }
        if (!diagnosticValue(field, token)) {
            return false;
        }
    }
    return true;
}

bool allowedDiagnostic(std::string_view message) {
    if (message.find_first_of("\\/:") != std::string_view::npos) {
        return false;
    }
    for (const auto &rule : diagnosticPrefixes) {
        if (!message.starts_with(rule.prefix)) {
            continue;
        }
        auto fields = message.substr(rule.prefix.size());
        if (!rule.fields || (diagnosticFields(fields, *rule.fields) &&
            (fields.empty() || (!rule.optionalFields.empty() && diagnosticFields(fields, rule.optionalFields) &&
                                fields.empty())))) {
            return true;
        }
    }
    return false;
}
} // namespace

AsioHostLog::AsioHostLog(const std::filesystem::path &directory) {
    if (directory.empty()) {
        return;
    }
    file_ = directory / L"asio-host.log";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        file_.clear();
        return;
    }
    const auto size = std::filesystem::file_size(file_, error);
    if (error && error != std::errc::no_such_file_or_directory) {
        file_.clear();
        return;
    }
    if (!error && size && !MoveFileExW(file_.c_str(), (directory / L"asio-host.previous.log").c_str(),
                                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        file_.clear();
        return;
    }
    std::ofstream empty(file_, std::ios::trunc);
    empty.close();
    snapshotNeeded_ = !empty;
}

void AsioHostLog::add(std::string_view line) {
    if (file_.empty()) {
        return;
    }
    SYSTEMTIME localTime{};
    GetLocalTime(&localTime);
    auto entry = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} {}",
                             localTime.wYear, localTime.wMonth, localTime.wDay, localTime.wHour,
                             localTime.wMinute, localTime.wSecond, localTime.wMilliseconds, ascii::encode(line));
    if (line.starts_with("engine running ")) {
        samples_.push_back(std::move(entry));
        if (samples_.size() > sampleLimit) {
            samples_.pop_front();
            snapshotNeeded_ = true;
        }
    } else {
        events_.push_back(std::move(entry));
        snapshotNeeded_ |= writtenSamples_ != 0;
        if (events_.size() > eventLimit) {
            events_.pop_front();
            snapshotNeeded_ = true;
        }
    }
}

void AsioHostLog::publish(bool force) {
    if (file_.empty() || (!snapshotNeeded_ && writtenEvents_ == events_.size() && writtenSamples_ == samples_.size())) {
        return;
    }
    const auto now = Clock::now();
    if (snapshotNeeded_ && !force && now < nextSnapshot_) {
        return;
    }
    bool saved{};
    if (snapshotNeeded_) {
        nextSnapshot_ = now + snapshotInterval;
        saved = writeSnapshot();
    } else {
        std::ofstream output(file_, std::ios::app);
        write(output, writtenEvents_, writtenSamples_);
        output.close();
        saved = static_cast<bool>(output);
    }
    if (saved) {
        writtenEvents_ = events_.size();
        writtenSamples_ = samples_.size();
    }
    snapshotNeeded_ = !saved;
}

bool AsioHostLog::exportDiagnostics(std::wstring_view version) {
    if (file_.empty()) {
        return false;
    }
    const auto directory = file_.parent_path();
    const auto destination = directory / L"asio-diagnostics.txt";
    const auto temporary = directory / L"asio-diagnostics.tmp";
    std::ofstream output(temporary, std::ios::trunc);
    output << "DSP ASIO Bridge " << ascii::encode(version) << '\n';
    const auto writeEntry = [&](std::string_view line) {
        if (line.size() <= timestampLength || line.size() > 512 ||
            line.find_first_not_of("0123456789-:. ") < timestampLength) {
            return;
        }
        if (allowedDiagnostic(line.substr(timestampLength))) {
            output << line << '\n';
        }
    };
    output << "[previous session]\n";
    std::ifstream previous(directory / L"asio-host.previous.log");
    for (std::string line; std::getline(previous, line);) {
        writeEntry(line);
    }
    output << "[current session]\n";
    for (const auto &line : events_) {
        writeEntry(line);
    }
    for (const auto &line : samples_) {
        writeEntry(line);
    }
    output.close();
    if (output && MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::error_code error;
    std::filesystem::remove(temporary, error);
    return false;
}

void AsioHostLog::write(std::ostream &output, std::size_t firstEvent, std::size_t firstSample) const {
    for (auto index = firstEvent; index < events_.size(); ++index) {
        output << events_[index] << '\n';
    }
    if (firstSample >= samples_.size()) {
        return;
    }
    if (firstSample == 0) {
        output << "[engine telemetry]\n";
    }
    for (auto index = firstSample; index < samples_.size(); ++index) {
        output << samples_[index] << '\n';
    }
}

bool AsioHostLog::writeSnapshot() const {
    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    if (error) {
        return false;
    }
    auto temporary = file_;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream output(temporary, std::ios::trunc);
    write(output, 0, 0);
    output.close();
    if (output && MoveFileExW(temporary.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    std::filesystem::remove(temporary, error);
    return false;
}
} // namespace bridge::ui
