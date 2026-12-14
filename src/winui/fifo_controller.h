#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace bridge::ui {
struct FifoConfig {
    std::uint32_t capacityMs = 100;
    std::uint32_t preFillMs = 30;
};

struct StreamFormat {
    std::uint32_t sampleRate = 0;
    std::uint32_t containerBits = 0;
    std::uint32_t asioBufferFrames = 0;
    std::uint32_t capturePacketFrames = 0;
};

enum class EngineState { Idle, Buffering, Running, Reopening, FifoTooSmall, AsioNoClock, UnsupportedRate, Error };

struct EngineSnapshot {
    FifoConfig config;
    StreamFormat format;
    EngineState state = EngineState::Idle;
    std::uint64_t completedRequest = 0;
    std::uint32_t capacityFrames = 0;
    std::uint32_t preFillFrames = 0;
    std::uint64_t currentFrames = 0;
    double fillPercent = 0.0;
    std::uint64_t minFillFrames = 0;
    std::uint64_t maxFillFrames = 0;
    std::uint64_t underruns = 0;
    std::uint64_t overruns = 0;
    std::optional<double> driftPpm;
    std::wstring status;
};

std::wstring_view validate(FifoConfig config, StreamFormat format = {}) noexcept;

class FifoController {
  public:
    explicit FifoController(bool testMode);
    ~FifoController();
    std::shared_ptr<const EngineSnapshot> snapshot() const noexcept;
    std::uint64_t selectProfile(const std::wstring &driverClsid);
    std::uint64_t apply(FifoConfig config);

  private:
    class Worker;
    Worker &worker() noexcept { return *worker_; }
    const Worker &worker() const noexcept { return *worker_; }
    std::unique_ptr<Worker> worker_;
};
} // namespace bridge::ui
