// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>

namespace bridge::ui {
class AsioHostLog {
  public:
    explicit AsioHostLog(const std::filesystem::path &directory);
    void add(std::string_view line);
    void publish(bool force = false);
    bool exportDiagnostics(std::wstring_view version);

  private:
    void write(std::ostream &output, std::size_t firstEvent, std::size_t firstSample) const;
    bool writeSnapshot() const;

    std::filesystem::path file_;
    std::deque<std::string> events_;
    std::deque<std::string> samples_;
    std::size_t writtenEvents_{};
    std::size_t writtenSamples_{};
    bool snapshotNeeded_{};
    std::chrono::steady_clock::time_point nextSnapshot_{};
};
} // namespace bridge::ui
