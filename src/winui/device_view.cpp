#include "pch.h"
#include "MainWindow.xaml.h"
#include "controller_strings.h"
#include <algorithm>
#include <limits>
#include <winrt/Microsoft.UI.Xaml.Input.h>

namespace winrt::DspAsioBridge::implementation {
namespace {
using bridge::ui::DeviceRoute;
using bridge::ui::DeviceTask;
using bridge::ui::EngineState;
using bridge::ui::InputBackend;
using Microsoft::UI::Xaml::Visibility;

constexpr auto dacOutputInactive = L"MessageDACOutputInactive";
constexpr auto dacOutputSilent = L"MessageSilentDACOutput";
constexpr auto dacOutputActive = L"MessageDACOutputActive";

template <class T, class Predicate> int findIndex(const std::vector<T> &items, Predicate matches) {
    const auto item = std::ranges::find_if(items, matches);
    return item == items.end() ? -1 : static_cast<int>(item - items.begin());
}

bool isLive(DeviceTask task) {
    return task == DeviceTask::Streaming || task == DeviceTask::Calibrating || task == DeviceTask::Stopping;
}
} // namespace

void MainWindow::initializeDevices() {
    // Keep the adjacent status at the same position when the localized DAC label changes.
    Microsoft::UI::Xaml::Controls::TextBlock measure;
    measure.Style(DacOutputStatus().Style());
    measure.Language(DacOutputStatus().Language());
    const auto unlimited = std::numeric_limits<float>::infinity();
    float width = 0;
    for (const auto key : {dacOutputInactive, dacOutputSilent, dacOutputActive}) {
        measure.Text(bridge::i18n::text(key));
        measure.Measure({unlimited, unlimited});
        width = std::max(width, measure.DesiredSize().Width);
    }
    DacOutputStatus().MinWidth(width);
    FifoDacOutputStatus().MinWidth(width);

    startButtonStyle_ = ToggleEngine().Style();
    stopButtonStyle_ = RootLayout().Resources().Lookup(winrt::box_value(L"StopButtonStyle")).as<Microsoft::UI::Xaml::Style>();
    for (const auto &target : {DeviceMessageTarget(), FifoStatusTarget()}) {
        target.PointerEntered([this](auto const &sender, auto const &) {
            if (!devices_.statusDetails().empty()) {
                VacFormatDetails().PlacementTarget(sender.template as<Microsoft::UI::Xaml::FrameworkElement>());
                VacFormatDetails().IsOpen(true);
            }
        });
        target.PointerExited([this](auto const &, auto const &) { VacFormatDetails().IsOpen(false); });
    }
    Sections().SelectionChanged([this](auto const &bar, auto const &) {
        VacFormatDetails().IsOpen(false);
        const auto selected = bar.SelectedItem();
        DevicesPage().Visibility(selected == DevicesSection() ? Visibility::Visible : Visibility::Collapsed);
        FifoPage().Visibility(selected == FifoSection() ? Visibility::Visible : Visibility::Collapsed);
        Vst3Page().Visibility(selected == Vst3Section() ? Visibility::Visible : Visibility::Collapsed);
        AboutPage().Visibility(selected == AboutSection() ? Visibility::Visible : Visibility::Collapsed);
    });
    Sections().SelectedItem(testMode_ ? FifoSection() : DevicesSection());
    CaptureInput().SelectionChanged([this](auto const &, auto const &) {
        if (!loadingDevices_ && CaptureInput().SelectedIndex() >= 0 &&
            captureDevices_[CaptureInput().SelectedIndex()].backend != InputBackend::Unsupported) {
            reselectCapture_ = false;
        }
        saveDeviceSelection();
    });
    PairInput().SelectionChanged([this](auto const &, auto const &) { saveDeviceSelection(); });
    DriverInput().SelectionChanged([this](auto const &, auto const &) { inspectDriver(); });
    RefreshDevices().Click([this](auto const &, auto const &) { loadDevices(); });
    DriverPanel().Click([this](auto const &, auto const &) {
        const auto index = DriverInput().SelectedIndex();
        if (index >= 0) {
            devices_.panel(asioDrivers_[index], hwnd_);
            updateDeviceControls();
        }
    });
    ToggleEngine().Click([this](auto const &, auto const &) { toggleEngine(); });
    VacCalibration().Click([this](auto const &, auto const &) { startVacCalibration(); });
    if (!testMode_) {
        try {
            savedRoute_ = bridge::ui::loadRoute();
        } catch (...) {
            deviceIssue_ = bridge::i18n::text(L"MessageCouldNotReadTheInputSettings");
        }
        loadDevices();
    } else {
        updateDeviceControls();
    }
}

winrt::fire_and_forget MainWindow::loadDevices() {
    if (loadingDevices_ || devices_.task() != DeviceTask::Idle) {
        co_return;
    }
    const auto selectedInput = CaptureInput().SelectedIndex();
    const auto captureId = selectedInput >= 0 ? captureDevices_[selectedInput].id : std::wstring{};
    loadingDevices_ = true;
    updateDeviceControls();
    const auto weak = get_weak();
    const winrt::apartment_context ui;
    co_await winrt::resume_background();
    std::vector<bridge::ui::CaptureDevice> inputs;
    std::vector<bridge::ui::AsioDriver> drivers;
    std::exception_ptr failure;
    try {
        inputs = bridge::ui::captureDevices();
        drivers = bridge::ui::asioDrivers();
    } catch (...) {
        failure = std::current_exception();
    }
    co_await ui;
    const auto self = weak.get();
    if (!self) {
        co_return;
    }
    try {
        CaptureInput().Items().Clear();
        DriverInput().Items().Clear();
        if (failure) {
            std::rethrow_exception(failure);
        }
        captureDevices_ = std::move(inputs);
        asioDrivers_ = std::move(drivers);
        for (const auto &device : captureDevices_) {
            CaptureInput().Items().Append(winrt::box_value(winrt::hstring{device.name}));
        }
        for (const auto &driver : asioDrivers_) {
            DriverInput().Items().Append(winrt::box_value(winrt::hstring{driver.key}));
        }
        const auto currentIndex = findIndex(captureDevices_, [&](const auto &device) {
            return _wcsicmp(device.id.c_str(), captureId.c_str()) == 0;
        });
        if (currentIndex >= 0) {
            reselectCapture_ = false;
            CaptureInput().SelectedIndex(currentIndex);
        } else {
            const auto savedIndex = findIndex(captureDevices_, [&](const auto &device) {
                return savedRoute_ ? device.backend != InputBackend::Unsupported &&
                                         device.backend == savedRoute_->backend &&
                                         _wcsicmp(device.id.c_str(), savedRoute_->captureId.c_str()) == 0
                                   : device.backend == InputBackend::HiFiEtw;
            });
            reselectCapture_ |= savedRoute_ && savedIndex < 0;
            CaptureInput().SelectedIndex(reselectCapture_ ? -1 : savedIndex);
        }
        const auto driverIndex = findIndex(asioDrivers_, [&](const auto &driver) {
            return savedRoute_ ? driver.matches(savedRoute_->driverKey, savedRoute_->driverClsid) :
                                 driver.key == L"miniDSP ASIO Driver";
        });
        DriverInput().SelectedIndex(asioDrivers_.size() == 1 ? 0 : driverIndex);
        if (const auto *issue = std::get_if<std::wstring>(&deviceIssue_);
            issue && *issue == bridge::i18n::text(L"MessageCouldNotRefreshTheAudioDevices")) {
            deviceIssue_ = std::wstring{};
        }
    } catch (...) {
        CaptureInput().Items().Clear();
        DriverInput().Items().Clear();
        captureDevices_.clear();
        asioDrivers_.clear();
        deviceIssue_ = bridge::i18n::text(L"MessageCouldNotRefreshTheAudioDevices");
    }
    loadingDevices_ = false;
    inspectDriver();
}

void MainWindow::inspectDriver() {
    if (loadingDevices_ || devices_.task() != DeviceTask::Idle) {
        return;
    }
    const auto index = DriverInput().SelectedIndex();
    const std::wstring clsid = index >= 0 ? asioDrivers_[index].clsid : std::wstring{};
    if (fifoDriverClsid_ != clsid) {
        pendingRequest_ = controller_.selectProfile(clsid);
        fifoDriverClsid_ = clsid;
        loadingFifoProfile_ = true;
        StatusText().Text(bridge::i18n::text(L"MessageLoadingFIFOSettings"));
        validateInputs();
    }
    loadingDevices_ = true;
    PairInput().Items().Clear();
    loadingDevices_ = false;
    if (index >= 0 && devices_.installed()) {
        devices_.inspect(asioDrivers_[index]);
    }
    updateDeviceControls();
}

void MainWindow::showPairs() {
    loadingDevices_ = true;
    const auto driver = DriverInput().SelectedIndex();
    const auto &pairs = devices_.pairs();
    PairInput().Items().Clear();
    for (const auto channel : pairs) {
        const std::wstring name = bridge::i18n::text(L"MessageChannels") + std::to_wstring(channel + 1) + L"–" + std::to_wstring(channel + 2);
        PairInput().Items().Append(winrt::box_value(winrt::hstring{name}));
    }
    if (driver >= 0 && !pairs.empty()) {
        const bool restorePair = savedRoute_ &&
                                 asioDrivers_[driver].matches(savedRoute_->driverKey, savedRoute_->driverClsid);
        const auto selected = restorePair
                                  ? findIndex(pairs, [&](int channel) { return channel == savedRoute_->firstChannel; })
                                  : 0;
        PairInput().SelectedIndex(selected);
    }
    loadingDevices_ = false;
    saveDeviceSelection();
}

std::optional<DeviceRoute> MainWindow::selectedRoute() {
    const auto input = CaptureInput().SelectedIndex();
    const auto driver = DriverInput().SelectedIndex();
    const auto pair = PairInput().SelectedIndex();
    if (input < 0 || driver < 0 || pair < 0 || reselectCapture_ ||
        static_cast<size_t>(input) >= captureDevices_.size() || static_cast<size_t>(driver) >= asioDrivers_.size() ||
        captureDevices_[input].backend == InputBackend::Unsupported ||
        static_cast<size_t>(pair) >= devices_.pairs().size()) {
        return {};
    }
    return DeviceRoute{captureDevices_[input].id, asioDrivers_[driver].key, asioDrivers_[driver].clsid,
                       devices_.pairs()[pair], captureDevices_[input].backend};
}

void MainWindow::saveDeviceSelection() {
    if (loadingDevices_ || devices_.task() != DeviceTask::Idle) {
        return;
    }
    if (const auto route = selectedRoute(); route && route != savedRoute_) {
        try {
            bridge::ui::saveRoute(*route);
            savedRoute_ = route;
            deviceIssue_ = std::wstring{};
        } catch (...) {
            deviceIssue_ = bridge::i18n::text(L"MessageCouldNotSaveTheInputSettings");
        }
    }
    updateDeviceControls();
}

void MainWindow::toggleEngine() {
    if (devices_.task() == DeviceTask::Streaming || devices_.task() == DeviceTask::Calibrating) {
        devices_.stop();
    } else if (devices_.task() == DeviceTask::Idle && !loadingDevices_ && pendingRequest_ == 0) {
        if (const auto route = selectedRoute()) {
            deviceIssue_ = std::wstring{};
            const auto config = controller_.snapshot()->config;
            const auto source = fixtureSource_ ? L"wasapi_render_check.exe" : L"TIDALPlayer.exe";
            if (canStartVst3()) {
                devices_.start(*route, xtPath_, source, config, fixtureSource_, hwnd_);
            }
        }
    }
    updateDeviceControls();
}

winrt::fire_and_forget MainWindow::startVacCalibration() {
    using namespace Microsoft::UI::Xaml::Controls;
    const auto route = selectedRoute();
    if (devices_.task() != DeviceTask::Idle || loadingDevices_ || !route || route->backend != InputBackend::Vac) {
        co_return;
    }
    const auto self = get_strong();
    ContentDialog dialog;
    dialog.XamlRoot(DevicesPage().XamlRoot());
    dialog.Title(winrt::box_value(bridge::i18n::text(L"MessageVACCalibration")));
    TextBlock text;
    text.Text(bridge::i18n::text(L"MessageStopPlaybackOnTheSelectedLineThe"));
    text.TextWrapping(Microsoft::UI::Xaml::TextWrapping::Wrap);
    dialog.Content(text);
    dialog.PrimaryButtonText(bridge::i18n::text(L"MessageStart"));
    dialog.CloseButtonText(bridge::i18n::text(L"MessageCancel"));
    dialog.DefaultButton(ContentDialogButton::Close);
    try {
        if (co_await dialog.ShowAsync() == ContentDialogResult::Primary && devices_.task() == DeviceTask::Idle &&
            selectedRoute() == route) {
            deviceIssue_ = std::wstring{};
            devices_.calibrate(*route, xtPath_, hwnd_);
            updateDeviceControls();
        }
    } catch (const winrt::hresult_error &) {
        deviceIssue_ = bridge::i18n::text(L"MessageCouldNotOpenVACCalibration");
        updateDeviceControls();
    }
}

void MainWindow::updateDeviceControls() {
    const auto task = devices_.task();
    const bool idle = task == DeviceTask::Idle && !loadingDevices_;
    const auto stateOfStream = devices_.telemetry().state;
    const bool starting = task == DeviceTask::Streaming &&
                          (stateOfStream == EngineState::Reopening || stateOfStream == EngineState::Buffering);
    const auto route = selectedRoute();
    const bool ready = route.has_value();
    const bool selectedVac = route && route->backend == InputBackend::Vac;
    const bool calibrating = task == DeviceTask::Calibrating;
    const auto driver = DriverInput().SelectedIndex();
    std::error_code error;
    const bool hasXt = std::filesystem::is_regular_file(xtPath_, error);
    const bool installed = devices_.installed();
    CaptureInput().IsEnabled(idle && !captureDevices_.empty());
    DriverInput().IsEnabled(idle && !asioDrivers_.empty());
    PairInput().IsEnabled(idle && PairInput().Items().Size() != 0);
    DriverPanel().IsEnabled(!loadingDevices_ && devices_.canOpenPanel() && driver >= 0 && installed);
    RefreshDevices().IsEnabled(idle && !testMode_);
    VacCalibration().Visibility(selectedVac ? Visibility::Visible : Visibility::Collapsed);
    VacCalibration().IsEnabled(idle && selectedVac && installed && hasXt && pendingRequest_ == 0);
    ToggleEngine().IsEnabled(task == DeviceTask::Streaming || calibrating ||
                             (idle && ready && installed && hasXt && pendingRequest_ == 0));
    const auto actionStyle = task == DeviceTask::Streaming ? stopButtonStyle_ :
                             isLive(task) ? Microsoft::UI::Xaml::Style{nullptr} : startButtonStyle_;
    if (ToggleEngine().Style() != actionStyle) {
        ToggleEngine().Style(actionStyle);
    }
    const wchar_t *command = task == DeviceTask::Stopping ? bridge::i18n::text(L"MessageStopping") : calibrating ? bridge::i18n::text(L"MessageCancelCalibration") :
                             task == DeviceTask::Streaming ? bridge::i18n::text(L"MessageStopEngine") : bridge::i18n::text(L"MessageStartEngine");
    ToggleEngine().Content(winrt::box_value(winrt::hstring{command}));

    std::wstring state;
    std::wstring message;
    if (isLive(task)) {
        state = task == DeviceTask::Stopping ? bridge::i18n::text(L"MessageStopping") :
                stateOfStream == EngineState::AsioNoClock ? bridge::i18n::text(L"AsioNoClock") :
                stateOfStream == EngineState::FifoTooSmall ? bridge::i18n::text(L"FifoTooSmall") :
                stateOfStream == EngineState::UnsupportedRate ? bridge::i18n::text(L"UnsupportedRateTitle") :
                calibrating ? bridge::i18n::text(L"MessageCalibration") : starting ? bridge::i18n::text(L"MessagePreparing") :
                stateOfStream == EngineState::Running ? bridge::i18n::text(L"MessageEngineRunning") :
                selectedVac ? bridge::i18n::text(L"MessageWaitingForVAC") : bridge::i18n::text(L"MessageWaitingForHiFiCable");
        message = devices_.statusMessage();
        if (message.empty() && calibrating) {
            message = devices_.telemetry().status;
        }
    } else if (task == DeviceTask::Inspect || task == DeviceTask::Panel) {
        state = task == DeviceTask::Inspect ? bridge::i18n::text(L"MessageCheckingChannels") : bridge::i18n::text(L"MessageDriverControlPanelOpen");
    } else {
        state = loadingDevices_ ? bridge::i18n::text(L"MessageRefreshingDevices") :
                ready && installed && hasXt ? bridge::i18n::text(L"MessageReadyToStart") : bridge::i18n::text(L"MessageWaitingForSetup");
        const auto input = CaptureInput().SelectedIndex();
        if (std::holds_alternative<DeviceIssue>(deviceIssue_)) {
            message = bridge::i18n::text(L"LegacyVst2Message");
        } else if (const auto *issue = std::get_if<std::wstring>(&deviceIssue_); issue && !issue->empty()) {
            message = *issue;
        } else if (input >= 0 && static_cast<size_t>(input) < captureDevices_.size() &&
                   captureDevices_[input].backend == InputBackend::Unsupported) {
            message = bridge::i18n::text(L"MessageThisAudioInputIsNotSupported");
        } else if (reselectCapture_ && savedRoute_) {
            message = savedRoute_->backend == InputBackend::Unsupported ? bridge::i18n::text(L"MessageInvalidInputSettingsSelectAnInput") :
                      savedRoute_->backend == InputBackend::Vac ? bridge::i18n::text(L"SelectAvailableVacLine") :
                                                                  bridge::i18n::text(L"MessageHiFiCableIsUnavailableSelectAn");
        } else if (!devices_.result().empty()) {
            message = devices_.result();
        } else if (!devices_.panelIssue().empty()) {
            message = devices_.panelIssue();
        } else if (testMode_) {
            message = bridge::i18n::text(L"MessageInMemoryFIFOTest");
        } else if (!installed) {
            message = bridge::i18n::text(L"MessageASIOHostNotFound");
        } else if (!hasXt) {
            message = bridge::i18n::text(L"MessageEqualizerAPOXTWrapperNotFound");
        } else if (!loadingDevices_ && std::ranges::none_of(captureDevices_, [](const auto &device) {
                       return device.backend != InputBackend::Unsupported;
                   })) {
            message = bridge::i18n::text(L"MessageInstallHiFiCableOrVAC");
        } else if (!ready) {
            message = bridge::i18n::text(L"MessageSelectAnInputDriverAndStereoPair");
        } else if (input >= 0) {
            message = captureDevices_[input].vacStatus;
        }
    }
    if (devices_.panelPending() && message.empty()) {
        message = task == DeviceTask::Stopping ? bridge::i18n::text(L"MessageCloseTheControlPanelToStopThe") :
                                                 bridge::i18n::text(L"MessageOpeningTheDriverControlPanel");
    } else if (!devices_.panelIssue().empty() && message.empty()) {
        message = devices_.panelIssue();
    }
    DeviceStateText().Text(state);
    const bool outputActive = task == DeviceTask::Streaming && stateOfStream == EngineState::Running && !fixtureSource_;
    const bool outputSilent = fixtureSource_ || calibrating;
    const auto outputText = bridge::i18n::text(outputActive ? dacOutputActive :
                                              outputSilent ? dacOutputSilent : dacOutputInactive);
    const auto outputIconStyle = outputActive ? activeDacIconStyle_ :
                                 outputSilent ? mutedDacIconStyle_ : inactiveDacIconStyle_;
    const double outputTextOpacity = outputActive || outputSilent ? 1.0 : 0.6;
    const auto outputStyle = outputActive ? activeBadgeStyle_ : statusBadgeStyle_;
    DacOutputStatus().Text(outputText);
    DacOutputStatus().Opacity(outputTextOpacity);
    DacOutputIcon().Style(outputIconStyle);
    DacOutputBadge().Style(outputStyle);
    FifoDacOutputStatus().Text(outputText);
    FifoDacOutputStatus().Opacity(outputTextOpacity);
    FifoDacOutputIcon().Style(outputIconStyle);
    FifoDacOutputBadge().Style(outputStyle);
    const auto captureIndex = CaptureInput().SelectedIndex();
    const bool hasCapture = captureIndex >= 0 && static_cast<size_t>(captureIndex) < captureDevices_.size();
    if (hasCapture) {
        const auto backend = captureDevices_[captureIndex].backend;
        const bool waveRt = backend == InputBackend::Vac;
        const bool hiFi = backend == InputBackend::HiFiEtw;
        const auto captureText = waveRt ? L"VAC · WaveRT KS" :
                                 hiFi ? L"Hi-Fi Cable · WASAPI" : bridge::i18n::text(L"MessageUnsupportedInput");
        const auto captureTip = waveRt ? bridge::i18n::text(L"MessageDirectCaptureFromTheVACLineThrough") :
                                hiFi ? bridge::i18n::text(L"MessageWASAPIExclusiveCaptureWithStreamStartAnd") :
                                       bridge::i18n::text(L"MessageSelectAnActiveVACOrHiFi");
        const auto badgeKey = waveRt ? L"CaptureVacBadgeStyle" :
                              hiFi ? L"CaptureHiFiBadgeStyle" : L"CaptureUnsupportedBadgeStyle";
        const auto iconKey = waveRt ? L"CaptureVacIconStyle" :
                             hiFi ? L"CaptureHiFiIconStyle" : L"CaptureUnsupportedIconStyle";
        const auto resources = RootLayout().Resources();
        CaptureModeBadge().Style(resources.Lookup(winrt::box_value(winrt::hstring{badgeKey})).as<Microsoft::UI::Xaml::Style>());
        CaptureModeIcon().Style(resources.Lookup(winrt::box_value(winrt::hstring{iconKey})).as<Microsoft::UI::Xaml::Style>());
        CaptureModeStatus().Text(captureText);
        CaptureModeTip().Content(winrt::box_value(winrt::hstring{captureTip}));
    }
    CaptureModeBadge().Visibility(hasCapture ? Visibility::Visible : Visibility::Collapsed);
    DeviceMessage().Style(devices_.showsVacFormatWarning() ? vacWarningStatusTextStyle_ : deviceMessageStyle_);
    DeviceMessage().Text(message);
    DeviceMessageTarget().Visibility(message.empty() ? Visibility::Collapsed : Visibility::Visible);
    const winrt::hstring tooltip{message};
    DeviceMessageTip().IsEnabled(devices_.statusDetails().empty());
    if (winrt::unbox_value_or<winrt::hstring>(DeviceMessageTip().Content(), {}) != tooltip) {
        DeviceMessageTip().Content(winrt::box_value(tooltip));
    }
    updateVst3Controls();
}

bridge::ui::StreamFormat MainWindow::activeFormat() const {
    return isLive(devices_.task()) ? devices_.telemetry().format : controller_.snapshot()->format;
}
} // namespace winrt::DspAsioBridge::implementation
