// SPDX-License-Identifier: GPL-3.0-only
#include "asio_host_log.h"
#include "../common/ascii_text.h"
#include "host-control.h"

#include <array>
#include <format>
#include <fstream>
#include <utility>

namespace bridge::ui {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto sampleLimit = static_cast<std::size_t>(std::chrono::hours(1) / host::telemetryInterval);
constexpr std::size_t eventLimit = 4'000;
constexpr std::size_t timestampLength = 24;
constexpr auto diagnosticPrefixes = std::to_array<std::string_view>({
    "engine waiting", "engine buffering ", "engine running ", "engine asio_no_clock",
    "engine unsupported_rate ", "asio supported_rates ", "asio route ",
    "asio stream_format ",
    "vac pcm_format ", "vac asio_native_format ", "hifi asio_native_format ",
    "vac fifo_startup_failed ", "vac fifo ", "error host exit "
});
constexpr auto snapshotInterval = std::chrono::seconds(5);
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
        const auto message = line.substr(timestampLength);
        for (const auto prefix : diagnosticPrefixes) {
            if (message.starts_with(prefix) && message.find_first_of("\\/:") == std::string_view::npos) {
                output << line << '\n';
                return;
            }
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
