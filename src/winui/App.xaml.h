#pragma once

#include "App.xaml.g.h"

namespace winrt::DspAsioBridge::implementation {
struct App : AppT<App> {
    App();
    void OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const &);

  private:
    winrt::handle instance_;
    Microsoft::UI::Xaml::Window window_{nullptr};
};
} // namespace winrt::DspAsioBridge::implementation
