#include "pch.h"
#include "controller_strings.h"
#include "ResponseWindow.xaml.h"
#include "resource.h"
#include "ResponseWindow.g.cpp"
#include "ResponseWindow.xaml.g.hpp"
#include <endpointvolume.h>
#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Input.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace winrt::DspAsioBridge::implementation {
using namespace Microsoft::UI::Xaml;
using namespace std::chrono_literals;
namespace {
constexpr std::array<unsigned, 4> rates{44100, 48000, 96000, 192000};
constexpr float volumeThresholdDb = 0.05f;
std::filesystem::file_time_type fileStamp(const std::filesystem::path &path) {
    std::error_code error;
    return std::filesystem::last_write_time(path, error);
}

bool hasActiveChain(const std::filesystem::path &path) {
    try {
        const auto chain = bridge::vst3::loadForPlayback(path);
        return !chain.bypass && std::ranges::any_of(chain.slots, &bridge::vst3::Slot::enabled);
    } catch (const std::exception &) {
        return false;
    }
}
}

ResponseWindow::ResponseWindow(HWND parent, unsigned rate) : settings_(bridge::vst3::settingsPath()), parent_(parent) {
    InitializeComponent();
    Title(bridge::i18n::text(L"ResponseWindowTitle"));
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(WindowTitleBar());
    auto app = AppWindow();
    app.TitleBar().PreferredHeightOption(Microsoft::UI::Windowing::TitleBarHeightOption::Tall);
    auto presenter = app.Presenter().as<Microsoft::UI::Windowing::OverlappedPresenter>();
    presenter.IsResizable(false);
    presenter.IsMaximizable(false);
    presenter.IsMinimizable(true);
    HWND hwnd{};
    check_hresult(m_inner.as<::IWindowNative>()->get_WindowHandle(&hwnd));
    const UINT dpi = GetDpiForWindow(parent ? parent : hwnd);
    resize(dpi / 96.);
    const auto icon = [&](int cx, int cy) {
        return reinterpret_cast<LPARAM>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_BRIDGE_APP),
            IMAGE_ICON, GetSystemMetricsForDpi(cx, dpi), GetSystemMetricsForDpi(cy, dpi), LR_SHARED));
    };
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, icon(SM_CXICON, SM_CYICON));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, icon(SM_CXSMICON, SM_CYSMICON));

    rate_ = std::ranges::find(rates, rate) != rates.end() ? rate : 96000u;
    Rates().SelectedIndex(static_cast<int>(std::ranges::find(rates, rate_) - rates.begin()));
    // XAML can still deliver pointer and layout events while dismantling the visual tree.
    const auto whileOpen = [weak = get_weak()](auto action) {
        return [weak, action](auto const &, auto const &args) {
            if (auto self = weak.get(); self && !self->stop_.stop_requested()) action(*self, args);
        };
    };
    Rates().SelectionChanged(whileOpen([](ResponseWindow &self, auto const &) {
        const auto index = self.Rates().SelectedIndex();
        if (index >= 0 && index < static_cast<int>(rates.size())) {
            self.rate_ = rates[index];
            self.request();
        }
    }));
    const auto segment = [&](Controls::Button button, bool ResponseWindow::*field, bool value) {
        button.Click(whileOpen([field, value](ResponseWindow &self, auto const &) {
            if (self.*field != value) {
                self.*field = value;
                self.styleSegments();
                self.draw();
            }
        }));
    };
    segment(Mono(), &ResponseWindow::stereo_, false);
    segment(Stereo(), &ResponseWindow::stereo_, true);
    segment(AutoScale(), &ResponseWindow::fixed_, false);
    segment(FixedScale(), &ResponseWindow::fixed_, true);
    Refresh().Click(whileOpen([](ResponseWindow &self, auto const &) { self.request(); }));
    Plot().SizeChanged(whileOpen([](ResponseWindow &self, auto const &) { self.draw(); }));
    Plot().PointerMoved(whileOpen([](ResponseWindow &self, Input::PointerRoutedEventArgs const &args) {
        self.pointer_ = args.GetCurrentPoint(self.Plot()).Position();
        self.showCursor();
    }));
    Plot().PointerExited(whileOpen([](ResponseWindow &self, auto const &) {
        self.pointer_.reset();
        self.showCursor();
    }));
    Layout().ActualThemeChanged(whileOpen([](ResponseWindow &self, auto const &) {
        self.styleSegments();
        self.draw();
    }));
    Layout().Loaded(whileOpen([](ResponseWindow &self, auto const &) { self.onLoaded(); }));
    Closed([weak = get_weak()](auto const &, auto const &) {
        if (auto self = weak.get()) {
            self->stop_.request_stop();
            if (self->timer_) self->timer_.Stop();
            self->volumeEnumerator_ = nullptr;
            self->dpiChanged_.revoke();
        }
    });
}

void ResponseWindow::onLoaded() {
    if (timer_) return;
    const auto root = Layout().XamlRoot();
    resize(root.RasterizationScale());
    dpiChanged_ = root.Changed(auto_revoke, [weak = get_weak()](auto const &sender, auto const &) {
        if (auto self = weak.get(); self && !self->stop_.stop_requested()) self->resize(sender.RasterizationScale());
    });
    styleSegments();
    stamp_ = fileStamp(settings_);
    activeChain_ = hasActiveChain(settings_);
    timer_ = DispatcherQueue().CreateTimer();
    timer_.Interval(100ms);
    timer_.Tick([weak = get_weak()](auto const &, auto const &) {
        if (auto self = weak.get(); self && !self->stop_.stop_requested()) self->tick();
    });
    timer_.Start();
    request();
}

void ResponseWindow::resize(double scale) {
    if (appliedScale_ == scale) return;
    appliedScale_ = scale;
    Windows::Graphics::SizeInt32 size{static_cast<int>(std::lround(780 * scale)), static_cast<int>(std::lround(480 * scale))};
    auto window = AppWindow();
    window.Resize(size);
    MONITORINFO monitor{sizeof(MONITORINFO)};
    RECT parent{};
    if (GetWindowRect(parent_, &parent) &&
        GetMonitorInfoW(MonitorFromWindow(parent_, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto &work = monitor.rcWork;
        const auto x = (parent.left + parent.right - size.Width) / 2;
        const auto y = (parent.top + parent.bottom - size.Height) / 2;
        window.Move({std::clamp(x, work.left, std::max(work.left, work.right - size.Width)),
                     std::clamp(y, work.top, std::max(work.top, work.bottom - size.Height))});
    }
}

void ResponseWindow::request() {
    due_ = {};
    pending_ = true;
    if (!running_) startMeasurement();
}

void ResponseWindow::tick() {
    const auto stamp = fileStamp(settings_);
    const auto now = std::chrono::steady_clock::now();
    if (stamp != stamp_) {
        stamp_ = stamp;
        activeChain_ = hasActiveChain(settings_);
        pending_ = true;
        due_ = now + 400ms;
    }
    if (activeChain_) {
        if (const auto level = multimediaVolumeDb()) {
            const bool moved = !observedVolumeDb_ || std::abs(*level - *observedVolumeDb_) >= volumeThresholdDb;
            if (moved) observedVolumeDb_ = level;
            const bool stale = !measuredVolumeDb_ || std::abs(*level - *measuredVolumeDb_) >= volumeThresholdDb;
            if (stale && (!pending_ || (moved && due_ != std::chrono::steady_clock::time_point{}))) {
                pending_ = true;
                due_ = now + 400ms;
            }
        }
    }
    if (pending_ && !running_ && now >= due_) startMeasurement();
}

std::optional<float> ResponseWindow::multimediaVolumeDb() {
    if (!volumeEnumerator_ && FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                                      IID_PPV_ARGS(volumeEnumerator_.put())))) return {};

    winrt::com_ptr<IMMDevice> device;
    winrt::com_ptr<IAudioEndpointVolume> volume;
    float current{}, minimum{}, maximum{}, step{};
    if (FAILED(volumeEnumerator_->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put())) ||
        FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr, volume.put_void())) ||
        FAILED(volume->GetMasterVolumeLevel(&current)) ||
        FAILED(volume->GetVolumeRange(&minimum, &maximum, &step)) || !std::isfinite(current - maximum)) return {};
    return current - maximum;
}

void ResponseWindow::startMeasurement() {
    pending_ = false;
    running_ = true;
    measuredVolumeDb_ = activeChain_ ? multimediaVolumeDb() : std::nullopt;
    observedVolumeDb_ = measuredVolumeDb_;
    Busy().Visibility(Visibility::Visible);
    measure(get_weak(), DispatcherQueue(), settings_, rate_, stop_.get_token());
}

fire_and_forget ResponseWindow::measure(weak_ref<ResponseWindow> weak, Microsoft::UI::Dispatching::DispatcherQueue queue,
                                      std::filesystem::path settings, unsigned rate, std::stop_token stop) {
    co_await resume_background();
    std::optional<bridge::ui::ChainResponse> result;
    try {
        auto lines = bridge::ui::DeviceController::measureResponse(settings, rate, stop);
        if (!stop.stop_requested()) result = bridge::ui::parseResponse(lines, rate);
    } catch (const std::exception &) {}
    if (stop.stop_requested()) co_return;
    queue.TryEnqueue([weak, stop, result = std::move(result)]() mutable {
        if (stop.stop_requested()) return;
        if (auto self = weak.get()) {
            self->running_ = false;
            if (self->pending_) {
                self->tick();
            } else {
                self->data_ = std::move(result);
                self->Busy().Visibility(Visibility::Collapsed);
                self->draw();
            }
        }
    });
}
} // namespace winrt::DspAsioBridge::implementation
