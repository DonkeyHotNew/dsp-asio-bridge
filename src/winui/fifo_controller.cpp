#include "fifo_controller.h"
#include "controller_strings.h"

#include <windows.h>
#include <objbase.h>

#include "stereo_fifo.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <array>
#include <charconv>
#include <chrono>
#include <fstream>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bridge::ui {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::array testFormats{StreamFormat{96000, 24, 1024, 960}, StreamFormat{44100, 16, 512, 441}};

std::uint32_t toFrames(std::uint32_t ms, std::uint32_t rate) noexcept {
    return static_cast<std::uint32_t>((std::uint64_t{ms} * rate + 999) / 1000);
}

std::filesystem::path settingsPath() {
    const auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    std::wstring path(size, L'\0');
    if (size) {
        const auto written = GetEnvironmentVariableW(L"LOCALAPPDATA", path.data(), size);
        if (written && written < size) {
            path.resize(written);
            return std::filesystem::path(path) / L"dsp_asio_bridge" / L"fifo.ini";
        }
    }
    return {};
}

std::string profileKey(const std::wstring &driverClsid) {
    constexpr std::size_t length = 38;
    if (driverClsid.size() != length || driverClsid.front() != L'{' || driverClsid.back() != L'}') {
        return {};
    }
    CLSID clsid{};
    wchar_t canonical[length + 1]{};
    if (FAILED(CLSIDFromString(driverClsid.c_str(), &clsid)) ||
        !StringFromGUID2(clsid, canonical, static_cast<int>(std::size(canonical)))) {
        return {};
    }
    std::string key(length, '\0');
    std::transform(canonical, canonical + length, key.begin(), [](wchar_t unit) { return static_cast<char>(unit); });
    return key;
}

struct FifoSettings {
    FifoConfig defaults;
    std::map<std::string, FifoConfig> profiles;
    bool invalidDefaults = false;

    FifoConfig forProfile(const std::string &key) const {
        const auto entry = profiles.find(key);
        return entry == profiles.end() ? defaults : entry->second;
    }
};

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r");
    if (first == value.npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

FifoSettings loadSettings(const std::filesystem::path &file) {
    FifoSettings settings;
    std::ifstream input(file);
    if (!input) {
        return settings;
    }

    // The original two top-level settings remain the default for drivers without a profile.
    bool readingDefaults = true;
    std::string key;
    FifoConfig config{0, 0};
    const auto finishSection = [&] {
        const bool valid = validate(config).empty();
        if (readingDefaults) {
            settings.invalidDefaults = !valid;
            if (valid) {
                settings.defaults = config;
            }
        } else if (valid && !key.empty()) {
            settings.profiles.insert_or_assign(key, config);
        }
    };
    for (std::string line; std::getline(input, line);) {
        auto text = trim(line);
        if (text.starts_with("\xef\xbb\xbf")) {
            text.remove_prefix(3);
        }
        if (text.starts_with('[') && text.ends_with(']')) {
            finishSection();
            const auto name = trim(text.substr(1, text.size() - 2));
            key = profileKey(std::wstring(name.begin(), name.end()));
            readingDefaults = false;
            config = {0, 0};
            continue;
        }
        const auto equals = text.find('=');
        if (equals == text.npos) {
            continue;
        }
        const auto field = trim(text.substr(0, equals));
        const auto raw = trim(text.substr(equals + 1));
        if (raw.empty()) {
            continue;
        }
        std::uint32_t value{};
        const auto result = std::from_chars(raw.data(), raw.data() + raw.size(), value);
        if (result.ec != std::errc{} || result.ptr != raw.data() + raw.size()) {
            value = 0;
        }
        if (field == "capacityMs") {
            config.capacityMs = value;
        } else if (field == "preFillMs") {
            config.preFillMs = value;
        }
    }
    finishSection();
    return settings;
}

void saveSettings(const std::filesystem::path &file, const FifoSettings &settings) {
    if (file.empty()) {
        throw std::runtime_error("LOCALAPPDATA is unavailable");
    }
    std::filesystem::create_directories(file.parent_path());
    auto temporary = file;
    temporary += std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream output(temporary, std::ios::trunc);
    const auto writeConfig = [&](FifoConfig config) {
        output << "capacityMs=" << config.capacityMs << "\npreFillMs=" << config.preFillMs << '\n';
    };
    writeConfig(settings.defaults);
    for (const auto &[key, config] : settings.profiles) {
        output << "\n[" << key << "]\n";
        writeConfig(config);
    }
    output.close();
    if (!output ||
        !MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw std::runtime_error("Cannot save FIFO settings");
    }
}

// The diagnostic session uses the same ring as capture/ASIO and writes only silence to memory.
class TestStream {
  public:
    TestStream(FifoConfig config, StreamFormat format)
        : format_(format), capacity_(toFrames(config.capacityMs, format.sampleRate)),
          prefill_((std::max)(toFrames(config.preFillMs, format.sampleRate), format.asioBufferFrames)),
          fifo_(capacity_),
          left_(format.asioBufferFrames), right_(format.asioBufferFrames) {}

    void produce() {
        fifo_.writeSilence(format_.capturePacketFrames);
        if (!consumer_.joinable() && fifo_.fill() >= prefill_) {
            consumer_ = std::jthread([this](std::stop_token stop) {
                const auto period = std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(double(format_.asioBufferFrames) / format_.sampleRate));
                auto next = Clock::now();
                while (!stop.stop_requested()) {
                    fifo_.read(left_.data(), right_.data(), format_.asioBufferFrames);
                    next += period;
                    std::this_thread::sleep_until(next);
                }
            });
        }
    }

    void update(EngineSnapshot &snapshot) const {
        const auto stats = fifo_.stats();
        snapshot.format = format_;
        snapshot.state = consumer_.joinable() ? EngineState::Running : EngineState::Buffering;
        snapshot.capacityFrames = capacity_;
        snapshot.preFillFrames = prefill_;
        snapshot.currentFrames = stats.written - stats.read;
        snapshot.fillPercent =
            (std::min)(100.0, 100.0 * static_cast<double>(snapshot.currentFrames) / capacity_);
        snapshot.minFillFrames = stats.minFill;
        snapshot.maxFillFrames = stats.maxFill;
        snapshot.underruns = stats.underruns;
        snapshot.overruns = stats.overruns;
        snapshot.driftPpm.reset();
    }

  private:
    const StreamFormat format_;
    const std::uint32_t capacity_;
    const std::uint32_t prefill_;
    pcm::StereoFifo fifo_;
    std::vector<std::int32_t> left_;
    std::vector<std::int32_t> right_;
    std::jthread consumer_;
};
} // namespace

std::wstring_view validate(FifoConfig config, StreamFormat format) noexcept {
    if (config.capacityMs < 20 || config.capacityMs > 1000) {
        return bridge::i18n::text(L"FifoCapacityRange");
    }
    if (config.preFillMs < 5 || config.preFillMs > config.capacityMs - 15) {
        return bridge::i18n::text(L"FifoPrefillRange");
    }
    if (format.sampleRate && format.capturePacketFrames) {
        const auto prefill = (std::max)(toFrames(config.preFillMs, format.sampleRate), format.asioBufferFrames);
        const auto packet = format.capturePacketFrames;
        const auto rounded = ((prefill + packet - 1) / packet) * packet;
        const auto reserve = (std::max)(format.asioBufferFrames, packet);
        if (rounded + reserve > toFrames(config.capacityMs, format.sampleRate)) {
            return bridge::i18n::text(L"FifoBufferReserve");
        }
    }
    return {};
}

class FifoController::Worker {
  public:
    explicit Worker(bool testMode);
    std::shared_ptr<const EngineSnapshot> snapshot() const noexcept;
    std::uint64_t selectProfile(const std::wstring &driverClsid);
    std::uint64_t apply(FifoConfig config);

  private:
    struct Command {
        std::optional<FifoConfig> values;
        std::string profile;
        std::uint64_t request = 0;
    };

    std::uint64_t enqueue(Command command);
    void run(std::stop_token stop);

    const bool testMode_;
    const std::filesystem::path settings_;
    FifoSettings data_;
    std::atomic<std::shared_ptr<const EngineSnapshot>> snapshot_;
    std::mutex commandsMutex_;
    std::condition_variable_any wake_;
    std::deque<Command> commands_;
    std::uint64_t nextRequest_ = 0;
    std::jthread thread_;
};

FifoController::Worker::Worker(bool testMode)
    : testMode_(testMode), settings_(settingsPath()),
      data_(loadSettings(settings_)),
      snapshot_([this] {
          EngineSnapshot initial;
          initial.config = data_.defaults;
          initial.status = data_.invalidDefaults ? bridge::i18n::text(L"FifoDefaultsRestored") :
                                                   bridge::i18n::text(L"FifoWaiting");
          return std::make_shared<const EngineSnapshot>(std::move(initial));
      }()),
      thread_([this](std::stop_token stop) { run(stop); }) {}

std::shared_ptr<const EngineSnapshot> FifoController::Worker::snapshot() const noexcept {
    return snapshot_.load(std::memory_order_acquire);
}

std::uint64_t FifoController::Worker::apply(FifoConfig config) {
    return enqueue({config, {}});
}

std::uint64_t FifoController::Worker::selectProfile(const std::wstring &driverClsid) {
    return enqueue({std::nullopt, profileKey(driverClsid)});
}

std::uint64_t FifoController::Worker::enqueue(Command command) {
    const std::scoped_lock lock(commandsMutex_);
    const auto request = ++nextRequest_;
    command.request = request;
    commands_.push_back(std::move(command));
    wake_.notify_one();
    return request;
}

void FifoController::Worker::run(std::stop_token stop) {
    EngineSnapshot state = *snapshot();
    std::string profile;
    std::unique_ptr<TestStream> stream;
    size_t formatIndex = 0;
    auto nextPacket = Clock::now();
    auto nextSnapshot = nextPacket;
    auto nextFormat = nextPacket + 8s;

    const auto publish = [&] {
        snapshot_.store(std::make_shared<const EngineSnapshot>(state), std::memory_order_release);
    };
    const auto openTestStream = [&](FifoConfig config, size_t index) {
        for (const auto testFormat : testFormats) {
            if (const auto error = validate(config, testFormat); !error.empty()) {
                throw std::runtime_error("FIFO settings are invalid for both test formats");
            }
        }
        return std::make_unique<TestStream>(config, testFormats[index]);
    };

    if (testMode_) {
        try {
            stream = openTestStream(state.config, formatIndex);
            state.status = bridge::i18n::text(L"FifoEngineRunning");
        } catch (const std::exception &) {
            state.state = EngineState::Error;
            state.status = bridge::i18n::text(L"FifoFixtureHeadroom");
        }
        publish();
    }

    while (!stop.stop_requested()) {
        std::optional<Command> request;
        {
            std::unique_lock lock(commandsMutex_);
            const auto ready = [&] { return !commands_.empty(); };
            if (stream) {
                wake_.wait_until(lock, stop, nextPacket, ready);
            } else {
                wake_.wait(lock, stop, ready);
            }
            if (stop.stop_requested()) {
                break;
            }
            if (ready()) {
                request = std::move(commands_.front());
                commands_.pop_front();
            }
        }

        const auto now = Clock::now();
        if (request) {
            if (!request->values) {
                profile = std::move(request->profile);
                state.config = data_.forProfile(profile);
                state.status = data_.invalidDefaults && !data_.profiles.contains(profile)
                                   ? bridge::i18n::text(L"FifoDefaultsRestored")
                                   : bridge::i18n::text(L"FifoWaiting");
            } else if (auto error = validate(*request->values, state.format); !error.empty()) {
                state.status = error;
            } else {
                try {
                    const auto config = *request->values;
                    auto replacement = testMode_ ? openTestStream(config, formatIndex) : nullptr;
                    auto next = data_;
                    if (profile.empty()) {
                        next.defaults = config;
                        next.invalidDefaults = false;
                    } else {
                        next.profiles.insert_or_assign(profile, config);
                    }
                    saveSettings(settings_, next);
                    data_ = std::move(next);
                    if (replacement) {
                        state.state = EngineState::Reopening;
                        publish();
                        stream = std::move(replacement);
                        nextPacket = Clock::now();
                        nextFormat = nextPacket + 8s;
                        stream->update(state);
                    }
                    state.config = config;
                    state.status = bridge::i18n::text(L"FifoSettingsSaved");
                } catch (const std::exception &) {
                    state.status = bridge::i18n::text(L"FifoSettingsError");
                }
            }
            state.completedRequest = request->request;
            publish();
        }

        if (stream && now >= nextFormat) {
            try {
                const auto nextIndex = (formatIndex + 1) % testFormats.size();
                auto replacement = openTestStream(state.config, nextIndex);
                state.state = EngineState::Reopening;
                publish();
                stream = std::move(replacement);
                formatIndex = nextIndex;
                state.status = bridge::i18n::text(L"FifoFixtureFormatChanged");
                nextPacket = Clock::now();
            } catch (const std::exception &) {
                state.status = bridge::i18n::text(L"FifoFixtureFormatError");
            }
            nextFormat = Clock::now() + 8s;
        }

        if (stream && Clock::now() >= nextPacket) {
            stream->produce();
            nextPacket += 10ms;
            if (Clock::now() >= nextSnapshot) {
                stream->update(state);
                publish();
                nextSnapshot = Clock::now() + 50ms;
            }
        }
    }
}
FifoController::FifoController(bool testMode) : worker_(std::make_unique<Worker>(testMode)) {}
FifoController::~FifoController() = default;

std::shared_ptr<const EngineSnapshot> FifoController::snapshot() const noexcept {
    return worker().snapshot();
}

std::uint64_t FifoController::selectProfile(const std::wstring &driverClsid) {
    return worker().selectProfile(driverClsid);
}

std::uint64_t FifoController::apply(FifoConfig config) { return worker().apply(config); }
} // namespace bridge::ui
