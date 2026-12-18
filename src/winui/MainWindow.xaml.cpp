#include "pch.h"
#include "MainWindow.xaml.h"
#include "controller_strings.h"
#include "resource.h"

#include "MainWindow.g.cpp"
#include "MainWindow.xaml.g.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <microsoft.ui.xaml.window.h>
#include <string>

namespace winrt::DspAsioBridge::implementation {
namespace {
namespace i18n = bridge::i18n;
using bridge::ui::EngineState;
using bridge::ui::FifoConfig;
using bridge::ui::formatKilohertz;
using namespace std::chrono_literals;

const wchar_t *stateText(EngineState state) noexcept {
    switch (state) {
    case EngineState::Idle:
        return bridge::i18n::text(L"MessageWaiting");
    case EngineState::Buffering:
        return bridge::i18n::text(L"MessageBuffering");
    case EngineState::Running:
        return bridge::i18n::text(L"MessageStreamActive");
    case EngineState::Reopening:
        return bridge::i18n::text(L"MessageReconfiguring");
    case EngineState::AsioNoClock:
        return bridge::i18n::text(L"AsioNoClock");
    case EngineState::FifoTooSmall:
        return bridge::i18n::text(L"FifoTooSmall");
    case EngineState::UnsupportedRate:
        return bridge::i18n::text(L"UnsupportedRateTitle");
    case EngineState::Error:
        return bridge::i18n::text(L"MessageError");
    }
    return bridge::i18n::text(L"MessageUnknown");
}

bool isIntegerInRange(double value) noexcept {
    return std::isfinite(value) && value >= 0 && value <= 1000 && std::floor(value) == value;
}

std::wstring fixedOne(double value) {
    wchar_t text[32]{};
    std::swprintf(text, std::size(text), L"%.1f", value);
    std::wstring result{text};
    if (const auto point = result.find(L'.'); point != std::wstring::npos) {
        result[point] = bridge::i18n::decimalSeparator();
    }
    return result;
}

std::wstring grouped(std::uint64_t value) {
    auto text = std::to_wstring(value);
    for (size_t offset = text.size(); offset > 3;) {
        offset -= 3;
        text.insert(offset, 1, bridge::i18n::digitGroupSeparator());
    }
    return text;
}

} // namespace

MainWindow::MainWindow(bool testMode, std::filesystem::path xtPath, bool fixtureSource,
                       winrt::handle activation, bool noTray, bool liveLog)
    : testMode_(testMode), controller_(testMode), devices_(liveLog), xtPath_(std::move(xtPath)), fixtureSource_(fixtureSource),
      activation_(std::move(activation)) {
    InitializeComponent();
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(WindowTitleBar());
    const auto window = AppWindow();
    window.TitleBar().PreferredHeightOption(Microsoft::UI::Windowing::TitleBarHeightOption::Tall);
    const auto presenter = window.Presenter().as<Microsoft::UI::Windowing::OverlappedPresenter>();
    presenter.IsResizable(false);
    presenter.IsMaximizable(false);
    presenter.IsMinimizable(true);
    HWND hwnd{};
    winrt::check_hresult(m_inner.as<::IWindowNative>()->get_WindowHandle(&hwnd));
    hwnd_ = reinterpret_cast<std::uintptr_t>(hwnd);
    const auto dpi = GetDpiForWindow(hwnd);
    updateWindowSize(static_cast<double>(dpi) / USER_DEFAULT_SCREEN_DPI);
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto &work = monitor.rcWork;
        const auto size = window.Size();
        window.Move({work.left + ((work.right - work.left) - size.Width) / 2,
                     work.top + ((work.bottom - work.top) - size.Height) / 2});
    }
    const auto icon = [&](int width, int height) {
        return LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_BRIDGE_APP), IMAGE_ICON,
                          GetSystemMetricsForDpi(width, dpi), GetSystemMetricsForDpi(height, dpi), LR_SHARED);
    };
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon(SM_CXICON, SM_CYICON)));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon(SM_CXSMICON, SM_CYSMICON)));
    RootLayout().Loaded([this](auto const &, auto const &) {
        const auto root = RootLayout().XamlRoot();
        updateWindowMetrics(root);
        badgeRootChanged_ =
            root.Changed(winrt::auto_revoke, [weak = get_weak()](auto const &sender, auto const &) {
                if (const auto window = weak.get()) {
                    window->updateWindowMetrics(sender);
                }
            });
    });
    const auto resources = RootLayout().Resources();
    const auto style = [&](const wchar_t *key) {
        return resources.Lookup(winrt::box_value(winrt::hstring{key})).as<Microsoft::UI::Xaml::Style>();
    };
    statusBadgeStyle_ = style(L"StatusBadge");
    activeBadgeStyle_ = style(L"ActiveStatusBadge");
    inactiveDacIconStyle_ = style(L"DacOutputInactiveIconStyle");
    mutedDacIconStyle_ = style(L"DacOutputMutedIconStyle");
    activeDacIconStyle_ = style(L"DacOutputActiveIconStyle");
    errorBadgeStyle_ = style(L"ErrorStatusBadge");
    waitingBadgeStyle_ = style(L"WaitingStatusBadge");
    normalStatusDotStyle_ = StreamStatusDot().Style();
    activeStatusDotStyle_ = style(L"ActiveStatusDot");
    waitingStatusDotStyle_ = style(L"WaitingStatusDot");
    errorStatusDotStyle_ = style(L"ErrorStatusDot");
    deviceMessageStyle_ = DeviceMessage().Style();
    vacWarningStatusTextStyle_ = style(L"VacWarningStatusText");
    counterStyle_ = style(L"FifoMetricValue");
    criticalCounterStyle_ = style(L"FifoCriticalCounter");
    const auto saved = controller_.snapshot()->config;
    DepthInput().Value(saved.capacityMs);
    PrefillInput().Value(saved.preFillMs);
    const auto change = [this](auto const &, auto const &) { validateInputs(); };
    DepthInput().ValueChanged(change);
    PrefillInput().ValueChanged(change);
    ApplyButton().Click([this](auto const &, auto const &) {
        const auto config = editedConfig();
        if (!config || pendingRequest_ != 0 ||
            !bridge::ui::validate(*config, activeFormat()).empty()) {
            validateInputs();
            return;
        }
        pendingRequest_ = controller_.apply(*config);
        ApplyButton().IsEnabled(false);
        if (devices_.statusMessage().empty()) {
            StatusText().Text(bridge::i18n::text(L"MessageApplyingFIFOSettings"));
        }
        updateDeviceControls();
    });
    initializeVst3();
    initializeAbout();
    initializeDevices();
    Closed([this](auto const &, auto const &) {
        hwnd_ = 0;
        if (auto window = responseWindow_) window.Close();
        devices_.stop();
    });
    tray_.attach(hwnd, !noTray);
    render();
    timer_ = DispatcherQueue().CreateTimer();
    timer_.Interval(50ms);
    timer_.Tick([weak = get_weak()](auto const &, auto const &) {
        if (const auto window = weak.get()) {
            window->render();
        }
    });
    timer_.Start();
}

MainWindow::~MainWindow() {
    if (timer_) {
        timer_.Stop();
    }
}

void MainWindow::updateWindowSize(double scale) {
    const Windows::Graphics::SizeInt32 size{static_cast<std::int32_t>(std::lround(840 * scale)),
                                            static_cast<std::int32_t>(std::lround(490 * scale))};
    if (size.Width <= 0 || size.Height <= 0 ||
        (size.Width == fixedWindowSize_.Width && size.Height == fixedWindowSize_.Height)) {
        return;
    }
    fixedWindowSize_ = size;
    AppWindow().Resize(size);
}

void MainWindow::updateWindowMetrics(const Microsoft::UI::Xaml::XamlRoot &root) {
    updateWindowSize(root.RasterizationScale());
    const auto titleBar = AppWindow().TitleBar();
    const auto inset = (std::max)(titleBar.LeftInset(), titleBar.RightInset()) / root.RasterizationScale();
    const auto availableWidth = (std::max)(0.0, root.Size().Width - 2 * (inset + 8));
    StreamBadge().MaxWidth(availableWidth);
    StreamBadge().Visibility(availableWidth >= 52 ? Microsoft::UI::Xaml::Visibility::Visible
                                                  : Microsoft::UI::Xaml::Visibility::Collapsed);
}

std::optional<FifoConfig> MainWindow::editedConfig() {
    const double depth = DepthInput().Value();
    const double prefill = PrefillInput().Value();
    if (!isIntegerInRange(depth) || !isIntegerInRange(prefill)) {
        return {};
    }
    return FifoConfig{static_cast<std::uint32_t>(depth), static_cast<std::uint32_t>(prefill)};
}

void MainWindow::validateInputs() {
    const auto config = editedConfig();
    const std::wstring_view error =
        config ? bridge::ui::validate(*config, activeFormat())
               : std::wstring_view{bridge::i18n::text(L"MessageEnterWholeMillisecondsFrom0To1000")};
    ValidationText().Text(winrt::hstring{error});
    ValidationText().Visibility(error.empty() ? Microsoft::UI::Xaml::Visibility::Collapsed
                                              : Microsoft::UI::Xaml::Visibility::Visible);
    FifoStatusTarget().Visibility(error.empty() ? Microsoft::UI::Xaml::Visibility::Visible
                                                : Microsoft::UI::Xaml::Visibility::Collapsed);
    ApplyButton().IsEnabled(error.empty() && pendingRequest_ == 0 && devices_.task() != bridge::ui::DeviceTask::Calibrating);
}

void MainWindow::render() {
    if (activation_ && WaitForSingleObject(activation_.get(), 0) == WAIT_OBJECT_0) {
        tray_.show();
    }

    if (AboutContinuousLog().IsChecked() && !devices_.continuousLog()) {
        AboutContinuousLog().IsChecked(false);
        AboutStatusText().Text(bridge::i18n::text(L"ContinuousLogFailed"));
    }
    const auto task = devices_.task();
    const bool deviceChange = devices_.poll();
    if (deviceChange) {
        reloadVst3State();
        if (task == bridge::ui::DeviceTask::Inspect && devices_.task() == bridge::ui::DeviceTask::Idle) {
            showPairs();
        }
        updateDeviceControls();
    }
    const auto saved = controller_.snapshot();
    if (saved == shown_ && !deviceChange) {
        return;
    }
    shown_ = saved;
    if (pendingRequest_ != 0 && saved->completedRequest >= pendingRequest_) {
        if (loadingFifoProfile_) {
            DepthInput().Value(saved->config.capacityMs);
            PrefillInput().Value(saved->config.preFillMs);
            loadingFifoProfile_ = false;
        } else {
            devices_.configure(saved->config);
        }
        pendingRequest_ = 0;
        updateDeviceControls();
    }
    const bool calibrating = devices_.task() == bridge::ui::DeviceTask::Calibrating;
    const bool live = devices_.task() == bridge::ui::DeviceTask::Streaming || calibrating ||
                      devices_.task() == bridge::ui::DeviceTask::Stopping;
    const auto *snapshot = live ? &devices_.telemetry() : saved.get();
    const auto &format = snapshot->format;
    const auto period = format.asioBufferFrames ? grouped(format.asioBufferFrames) : L"—";
    if (live && format.sampleRate) {
        DeviceRate().Text(grouped(format.sampleRate) + bridge::i18n::text(L"HertzUnit"));
        DeviceBits().Text(grouped(format.containerBits));
        DevicePeriod().Text(period);
    } else {
        DeviceRate().Text(L"—");
        DeviceBits().Text(L"—");
        DevicePeriod().Text(L"—");
    }
    const auto negotiated = devices_.negotiatedFormat();
    DeviceFormatTip().IsEnabled(!negotiated.empty());
    if (DeviceFormatTipText().Text() != negotiated) {
        DeviceFormatTipText().Text(winrt::hstring{negotiated});
    }
    const auto percent = snapshot->fillPercent;
    const bool unsupportedRate = snapshot->state == EngineState::UnsupportedRate;
    const bool vacFormatWarning = live && devices_.showsVacFormatWarning();
    const bool stopped = !live && snapshot->state == EngineState::Idle;
    auto state = std::wstring(vacFormatWarning ? bridge::i18n::text(L"MessageWaitingForVAC") :
                             calibrating && !unsupportedRate ? bridge::i18n::text(L"MessageCalibration") :
                             stopped ? bridge::i18n::text(L"MessageEngineStopped") : stateText(snapshot->state));
    if (!vacFormatWarning && !stopped && format.sampleRate) {
        state += L" · " + formatKilohertz(format.sampleRate) + bridge::i18n::text(L"KilohertzUnit");
    }
    StreamState().Text(state);
    auto badgeStyle = statusBadgeStyle_;
    auto dotStyle = normalStatusDotStyle_;
    if (vacFormatWarning) {
        badgeStyle = waitingBadgeStyle_;
        dotStyle = waitingStatusDotStyle_;
    } else if (snapshot->state == EngineState::Running) {
        badgeStyle = activeBadgeStyle_;
        dotStyle = activeStatusDotStyle_;
    } else if (snapshot->state == EngineState::Error || snapshot->state == EngineState::FifoTooSmall || unsupportedRate) {
        badgeStyle = errorBadgeStyle_;
        dotStyle = errorStatusDotStyle_;
    }
    StreamBadge().Style(badgeStyle);
    StreamStatusDot().Style(dotStyle);
    const auto details = devices_.statusDetails();
    if (const auto message = devices_.statusMessage(); !message.empty()) {
        StatusText().Text(winrt::hstring{message});
    } else if (pendingRequest_ == 0) {
        StatusText().Text(testMode_ ? bridge::i18n::text(L"MessageInMemoryTest") + snapshot->status : snapshot->status);
    }
    VacFormatDetailsText().Text(winrt::hstring{details});
    if (details.empty()) {
        VacFormatDetails().IsOpen(false);
    }
    FillBar().Value(percent / 100.0);
    const auto threshold = snapshot->capacityFrames
                               ? 100.0 * snapshot->preFillFrames / snapshot->capacityFrames
                               : 100.0 * saved->config.preFillMs / saved->config.capacityMs;
    BeforePrefill().Width({threshold, Microsoft::UI::Xaml::GridUnitType::Star});
    AfterPrefill().Width({100.0 - threshold, Microsoft::UI::Xaml::GridUnitType::Star});
    const auto prefillMs = saved->config.preFillMs;
    const auto requestedFrames = (std::uint64_t{format.sampleRate} * prefillMs + 999) / 1000;
    const auto thresholdMs = format.sampleRate && snapshot->preFillFrames > requestedFrames
                                 ? fixedOne(1000.0 * snapshot->preFillFrames / format.sampleRate)
                                 : grouped(prefillMs);
    PrefillText().Text(bridge::i18n::text(L"MessageStartupThreshold") + thresholdMs + bridge::i18n::text(L"MillisecondsUnit") + L" (" +
                       fixedOne(threshold) + L"\u00a0%)");
    if (snapshot->capacityFrames) {
        FillText().Text(grouped(snapshot->currentFrames) + L" / " + grouped(snapshot->capacityFrames) +
                        bridge::i18n::text(L"FramesUnit") + L" (" + fixedOne(percent) + L"\u00a0%)");
        RangeText().Text(grouped(snapshot->minFillFrames) + L" / " + grouped(snapshot->maxFillFrames));
    } else {
        FillText().Text(L"—");
        RangeText().Text(L"—");
    }
    FormatText().Text(format.sampleRate ? formatKilohertz(format.sampleRate) + bridge::i18n::text(L"KilohertzUnit") + L" · " +
                      grouped(format.containerBits) + bridge::i18n::text(L"BitsUnit") : L"—");
    AsioText().Text(period);
    UnderrunsText().Text(grouped(snapshot->underruns));
    OverrunsText().Text(grouped(snapshot->overruns));
    UnderrunsText().Style(snapshot->underruns ? criticalCounterStyle_ : counterStyle_);
    OverrunsText().Style(snapshot->overruns ? criticalCounterStyle_ : counterStyle_);
    const auto drift = snapshot->driftPpm;
    DriftText().Text(drift ? (*drift > 0 ? L"+" : L"") + fixedOne(*drift == 0 ? 0.0 : *drift) : L"—");
    validateInputs();
}
} // namespace winrt::DspAsioBridge::implementation
