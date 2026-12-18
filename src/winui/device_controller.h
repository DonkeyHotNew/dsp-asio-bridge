#pragma once

#include "asio_host_log.h"
#include "fifo_controller.h"
#include "../vst3-editor/gui_probe.h"

#include <filesystem>
#include <map>
#include <stop_token>
#include <string_view>
#include <utility>
#include <vector>

namespace bridge::ui {
enum class InputBackend { Unsupported, HiFiEtw, Vac };
std::wstring formatKilohertz(std::uint32_t rate);

struct CaptureDevice {
    std::wstring id;
    std::wstring name;
    InputBackend backend = InputBackend::Unsupported;
    std::wstring vacStatus;
};

struct AsioDriver {
    std::wstring key;
    std::wstring clsid;

    bool matches(std::wstring_view otherKey, std::wstring_view otherClsid) const noexcept {
        return key == otherKey && clsid == otherClsid;
    }
};

struct DeviceRoute {
    std::wstring captureId;
    std::wstring driverKey;
    std::wstring driverClsid;
    int firstChannel = -1;
    InputBackend backend = InputBackend::HiFiEtw;

    bool operator==(const DeviceRoute &) const = default;
};

std::vector<CaptureDevice> captureDevices();
std::vector<AsioDriver> asioDrivers();
std::optional<DeviceRoute> loadRoute();
void saveRoute(const DeviceRoute &route);

enum class DeviceTask { Idle, Inspect, Panel, Streaming, Calibrating, Stopping };

class DeviceController {
  public:
    explicit DeviceController(bool liveFixture = false);
    ~DeviceController();
    bool installed() const;
    DeviceTask task() const noexcept { return task_; }
    const std::vector<int> &pairs() const noexcept { return pairs_; }
    const std::wstring &result() const noexcept { return result_; }
    bool canOpenPanel() const noexcept;
    bool panelPending() const noexcept { return panelPending_; }
    const std::wstring &panelIssue() const noexcept { return panelIssue_; }
    const EngineSnapshot &telemetry() const noexcept { return telemetry_; }
    std::wstring_view statusMessage() const noexcept;
    std::wstring_view statusDetails() const noexcept;
    std::wstring_view negotiatedFormat() const noexcept;
    bool setContinuousLog(bool enabled) { return hostLog_.setContinuous(enabled); }
    bool continuousLog() const noexcept { return hostLog_.continuous(); }
    bool exportDiagnostics(std::wstring_view version) { return hostLog_.exportDiagnostics(version); }
    bool showsVacFormatWarning() const noexcept;
    void detectEditor(const std::filesystem::path &path);
    bool hasEditor(const std::filesystem::path &path) const;
    static std::vector<std::string> measureResponse(const std::filesystem::path &settings, unsigned rate,
                                                    std::stop_token stop);
    bool offlineEditorOpen() const noexcept { return offlineEditor_ != nullptr; }
    bool openEditor(size_t slot, std::uintptr_t owner);
    const std::wstring &editorIssue() const noexcept { return editorIssue_; }
    void inspect(const AsioDriver &driver);
    void panel(const AsioDriver &driver, std::uintptr_t window);
    void start(const DeviceRoute &route, const std::filesystem::path &xtPath, const wchar_t *source,
               FifoConfig config, bool muteOutput, std::uintptr_t window);
    void calibrate(const DeviceRoute &route, const std::filesystem::path &xtPath, std::uintptr_t window);
    void stop() noexcept;
    void configure(FifoConfig config) noexcept;
    void setGlobalBypass(bool bypass) noexcept;
    bool poll();

  private:
    class Child;
    bool hasHost() const noexcept { return static_cast<bool>(child_); }
    void launch(std::vector<std::wstring> arguments, DeviceTask nextTask, std::optional<FifoConfig> config = {});
    void parse(const std::string &line);
    bool pollEditor();
    void collectOfflineLog();
    bool closeOfflineEditor() noexcept;

    std::filesystem::path helper_;
    AsioHostLog hostLog_;
    std::unique_ptr<Child> child_;
    std::filesystem::path editorProgram_;
    std::map<std::filesystem::path, vst3::ProbeResult> probes_;
    std::filesystem::path probing_;
    std::unique_ptr<vst3::GuiProbe> probe_;
    std::wstring editorChannelName_;
    std::unique_ptr<vst3::EditorChannel> editorChannel_;
    std::unique_ptr<Child> offlineEditor_;
    size_t offlineSlot_{};
    bool offlineEditorReady_{};
    std::wstring editorIssue_;
    DeviceTask task_ = DeviceTask::Idle;
    std::vector<int> pairs_;
    EngineSnapshot telemetry_{};
    InputBackend backend_ = InputBackend::Unsupported;
    std::wstring statusDetails_;
    std::wstring negotiatedFormat_;
    std::wstring formatWarningDetails_;
    std::wstring inputFormatIssue_;
    std::wstring clockIssue_;
    std::wstring result_;
    std::wstring panelIssue_;
    bool panelPending_ = false;
};
} // namespace bridge::ui
