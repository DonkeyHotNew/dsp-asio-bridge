#pragma once

#include "MainWindow.g.h"
#include "device_controller.h"
#include "fifo_controller.h"
#include "tray_icon.h"
#include "../vst3-chain/vst3_chain.h"

#include <string_view>
#include <variant>
#include <winrt/Windows.Graphics.h>

namespace winrt::DspAsioBridge::implementation {
struct MainWindow : MainWindowT<MainWindow> {
    explicit MainWindow(bool testMode = false, std::filesystem::path xtPath = {}, bool fixtureSource = false,
                        winrt::handle activation = {}, bool noTray = false, bool liveLog = false);
    ~MainWindow();

  private:
    void render();
    void updateWindowSize(double scale);
    void updateWindowMetrics(const Microsoft::UI::Xaml::XamlRoot &root);
    void validateInputs();
    std::optional<bridge::ui::FifoConfig> editedConfig();
    bridge::ui::StreamFormat activeFormat() const;
    void initializeDevices();
    winrt::fire_and_forget loadDevices();
    void inspectDriver();
    void showPairs();
    void updateDeviceControls();
    void saveDeviceSelection();
    void toggleEngine();
    winrt::fire_and_forget startVacCalibration();
    std::optional<bridge::ui::DeviceRoute> selectedRoute();
    void initializeVst3();
    void updateVst3Controls();
    void refreshVst3Slots();
    void refreshVst3Status();
    void refreshVst3Migration();
    void reloadVst3State();
    bool canStartVst3();
    void addVst3(bool folder);
    winrt::fire_and_forget clearVst3();
    void openResponse();
    void toggleGlobalBypass();
    bool saveVst3(bridge::vst3::Chain chain);
    void initializeAbout();
    void showAboutSettingsPath();
    void openAboutLink(std::wstring target, std::wstring_view errorKey);
    void openAboutDocument(const wchar_t *file);
    bool openSettingsFolder() const;

    const bool testMode_;
    bridge::ui::FifoController controller_;
    bridge::ui::DeviceController devices_;
    const std::filesystem::path xtPath_;
    const bool fixtureSource_;
    std::uintptr_t hwnd_{};
    bridge::ui::TrayIcon tray_;
    winrt::handle activation_;
    std::vector<bridge::ui::CaptureDevice> captureDevices_;
    std::vector<bridge::ui::AsioDriver> asioDrivers_;
    std::optional<bridge::ui::DeviceRoute> savedRoute_;
    enum class DeviceIssue { LegacyVst2Enabled };
    std::variant<std::wstring, DeviceIssue> deviceIssue_;
    bool loadingDevices_ = false;
    bool reselectCapture_ = false;
    std::optional<bridge::vst3::Chain> vst3Chain_;
    bridge::vst3::Migration vst3Migration_;
    std::optional<std::filesystem::file_time_type> vst3WriteTime_;
    std::vector<Microsoft::UI::Xaml::Controls::Button> vst3EditorButtons_;
    std::wstring vst3Issue_;
    bool updatingVst3Ui_ = false;
    bool editingVst3_ = false;
    Microsoft::UI::Xaml::Window responseWindow_{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    Microsoft::UI::Xaml::XamlRoot::Changed_revoker badgeRootChanged_;
    Microsoft::UI::Xaml::Style startButtonStyle_{nullptr};
    Microsoft::UI::Xaml::Style stopButtonStyle_{nullptr};
    Microsoft::UI::Xaml::Style statusBadgeStyle_{nullptr};
    Microsoft::UI::Xaml::Style activeBadgeStyle_{nullptr};
    Microsoft::UI::Xaml::Style inactiveDacIconStyle_{nullptr};
    Microsoft::UI::Xaml::Style mutedDacIconStyle_{nullptr};
    Microsoft::UI::Xaml::Style activeDacIconStyle_{nullptr};
    Microsoft::UI::Xaml::Style errorBadgeStyle_{nullptr};
    Microsoft::UI::Xaml::Style waitingBadgeStyle_{nullptr};
    Microsoft::UI::Xaml::Style normalStatusDotStyle_{nullptr};
    Microsoft::UI::Xaml::Style activeStatusDotStyle_{nullptr};
    Microsoft::UI::Xaml::Style waitingStatusDotStyle_{nullptr};
    Microsoft::UI::Xaml::Style errorStatusDotStyle_{nullptr};
    Microsoft::UI::Xaml::Style deviceMessageStyle_{nullptr};
    Microsoft::UI::Xaml::Style vacWarningStatusTextStyle_{nullptr};
    Microsoft::UI::Xaml::Style counterStyle_{nullptr};
    Microsoft::UI::Xaml::Style criticalCounterStyle_{nullptr};
    std::shared_ptr<const bridge::ui::EngineSnapshot> shown_;
    std::uint64_t pendingRequest_ = 0;
    std::wstring fifoDriverClsid_;
    bool loadingFifoProfile_ = false;
    Windows::Graphics::SizeInt32 fixedWindowSize_{};
};
} // namespace winrt::DspAsioBridge::implementation

namespace winrt::DspAsioBridge::factory_implementation {
struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
} // namespace winrt::DspAsioBridge::factory_implementation
