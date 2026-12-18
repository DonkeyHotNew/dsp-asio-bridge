#include "pch.h"
#include "App.xaml.h"
#include "controller_strings.h"
#include "MainWindow.xaml.h"
#include "App.xaml.g.hpp"

#include <shellapi.h>
#include <filesystem>
#include <string_view>
#include <utility>

namespace winrt::DspAsioBridge::implementation {
namespace {
constexpr wchar_t instanceName[] = L"Local\\DSPASIOBridge-56BDB31D-887F-41BD-8742-60DDAB121E99";
constexpr wchar_t activationName[] = L"Local\\DSPASIOBridge-56BDB31D-887F-41BD-8742-60DDAB121E99-Activate";
} // namespace

App::App() {
    bridge::i18n::initialize();
    InitializeComponent();
}

void App::OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const &) {
    winrt::handle activation{CreateEventW(nullptr, FALSE, FALSE, activationName)};
    if (window_) {
        if (activation) {
            SetEvent(activation.get());
        }
        return;
    }

    const auto mutex = CreateMutexW(nullptr, FALSE, instanceName);
    const auto alreadyRunning = GetLastError() == ERROR_ALREADY_EXISTS;
    winrt::handle instance{mutex};
    if (!activation || !instance || alreadyRunning) {
        if (activation && instance && alreadyRunning) {
            SetEvent(activation.get());
        }
        Exit();
        return;
    }
    instance_ = std::move(instance);

    int count = 0;
    auto *arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    bool testMode = false;
    bool fixtureSource = false;
    bool noTray = false;
    bool liveLog = false;
    std::filesystem::path xtPath;
    if (arguments) {
        for (int index = 1; index < count; ++index) {
            const std::wstring_view option(arguments[index]);
            if (option == L"--no-tray") {
                noTray = true;
            } else if (option == L"--fixture-live-log") {
                liveLog = true;
            } else if (option == L"--fifo-test") {
                testMode = true;
            } else if (option == L"--fixture-source") {
                fixtureSource = true;
            } else if (option == L"--xt-path" && index + 1 < count) {
                xtPath = std::filesystem::absolute(arguments[++index]);
            }
        }
        LocalFree(arguments);
    }
    if (xtPath.empty()) {
        std::wstring executable(32768, L'\0');
        executable.resize(GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size())));
        xtPath = std::filesystem::path(executable).parent_path() / L"EqualizerAPOAsio.dll";
    }
    window_ = winrt::make<MainWindow>(testMode, std::move(xtPath), fixtureSource, std::move(activation), noTray,
                                       fixtureSource && liveLog);
    window_.Activate();
}
} // namespace winrt::DspAsioBridge::implementation
