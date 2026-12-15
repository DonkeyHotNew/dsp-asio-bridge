// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace bridge::ui {
class AsioHostLog {
  public:
    using Clock = std::chrono::steady_clock;
    struct WriterOptions {
        std::size_t queueLimit = 8192;
        std::function<void()> beforeWrite;
        std::function<void(std::uintmax_t)> afterWrite;
        std::function<void()> afterPublish;
    };

    explicit AsioHostLog(const std::filesystem::path &directory);
    AsioHostLog(const std::filesystem::path &directory, WriterOptions options);
    ~AsioHostLog();

    void add(std::string_view line, Clock::time_point now = Clock::now());
    void publish(bool force = false, Clock::time_point now = Clock::now());
    void finish(Clock::time_point now = Clock::now());
    bool exportDiagnostics(std::wstring_view version, Clock::time_point now = Clock::now());

  private:
    class Writer;
    std::unique_ptr<Writer> writer_;
};
} // namespace bridge::ui
