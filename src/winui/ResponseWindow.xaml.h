#pragma once
#include "ResponseWindow.g.h"
#include "response_data.h"
#include <mmdeviceapi.h>
#include <chrono>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace winrt::DspAsioBridge::implementation {
struct ResponseWindow : ResponseWindowT<ResponseWindow> {
    explicit ResponseWindow(HWND parent = nullptr, unsigned rate = 96000);
  private:
    void onLoaded();
    void resize(double scale);
    void request();
    void tick();
    void startMeasurement();
    std::optional<float> multimediaVolumeDb();
    void styleSegments();
    void draw();
    void showCursor();
    double plotY(double db, double height) const;
    static winrt::fire_and_forget measure(weak_ref<ResponseWindow> weak, Microsoft::UI::Dispatching::DispatcherQueue queue,
        std::filesystem::path settings, unsigned rate, std::stop_token stop);
    std::filesystem::path settings_;
    std::filesystem::file_time_type stamp_{};
    std::chrono::steady_clock::time_point due_{};
    Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    Microsoft::UI::Xaml::XamlRoot::Changed_revoker dpiChanged_;
    winrt::com_ptr<IMMDeviceEnumerator> volumeEnumerator_;
    std::optional<float> observedVolumeDb_, measuredVolumeDb_;
    std::stop_source stop_;
    bool running_{}, pending_{}, activeChain_{}, stereo_{}, fixed_{};
    unsigned rate_{};
    HWND parent_{};
    double appliedScale_{}, lower_{-2}, upper_{2};
    std::optional<Windows::Foundation::Point> pointer_;
    std::optional<bridge::ui::ChainResponse> data_;
};
}
namespace winrt::DspAsioBridge::factory_implementation {
struct ResponseWindow : ResponseWindowT<ResponseWindow, implementation::ResponseWindow> {};
}
