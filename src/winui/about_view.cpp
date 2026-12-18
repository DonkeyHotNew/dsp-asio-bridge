#include "pch.h"
#include "controller_strings.h"
#include "ui_language.h"

#include <utility>

#include "../common/desktop_shell.h"
#include "BridgeBuildInfo.h"

namespace winrt::DspAsioBridge::implementation {
namespace {
constexpr auto repository = L"https://github.com/DonkeyHotNew/dsp-asio-bridge";

} // namespace

void MainWindow::initializeAbout() {
    AboutVersionText().Text(std::wstring(bridge::i18n::text(L"MessageVersion")) + BRIDGE_APP_VERSION L" · x64");
    std::wstring build = BRIDGE_BUILD_REVISION;
    if (build.ends_with(L"-dirty")) {
        build.resize(build.size() - std::wstring_view{L"-dirty"}.size());
        build += bridge::i18n::text(L"MessageModified");
    }
    AboutBuildText().Text(build + L" · " BRIDGE_BUILD_CONFIGURATION);
    AboutEnvironmentText().Text(L"Windows 11 x64 · WinUI 3 · C++20");
    AboutSdkText().Text(L"Windows App SDK " BRIDGE_WINDOWS_APP_SDK_VERSION);
    AboutCopyrightText().Text(L"\u00a9 2026 Yevgeniy Dundukov");
    showAboutSettingsPath();
    AboutRepositoryButton().Click([this](auto const &, auto const &) {
        openAboutLink(repository, L"MessageCouldNotOpenTheLinkInA");
    });
    AboutContinuousLog().Click([this](auto const &, auto const &) {
        const bool enabled = AboutContinuousLog().IsChecked();
        const auto ok = devices_.setContinuousLog(enabled);
        AboutContinuousLog().IsChecked(devices_.continuousLog());
        const auto key = !ok ? L"ContinuousLogFailed" : enabled ? L"ContinuousLogEnabled" : L"ContinuousLogDisabled";
        AboutStatusText().Text(bridge::i18n::text(key));
    });
    AboutExportDiagnosticsItem().Click([this](auto const &, auto const &) {
        const bool exported = devices_.exportDiagnostics(BRIDGE_APP_VERSION);
        AboutStatusText().Text(bridge::i18n::text(exported ? L"AboutDiagnosticsSaved" : L"AboutDiagnosticsFailed"));
    });
    AboutReadmeItem().Click([this](auto const &, auto const &) { openAboutDocument(L"guide.html"); });
    AboutDependenciesItem().Click([this](auto const &, auto const &) { openAboutDocument(L"components.html"); });
    AboutAsioLicenseItem().Click([this](auto const &, auto const &) { openAboutDocument(L"asio-license.html"); });
    AboutProjectLicenseItem().Click([this](auto const &, auto const &) { openAboutDocument(L"project-license.html"); });
    AboutFolderButton().Click([this](auto const &, auto const &) {
        if (openSettingsFolder()) {
            showAboutSettingsPath();
        } else {
            AboutStatusText().Text(bridge::i18n::text(L"MessageCouldNotOpenTheSettingsFolder"));
        }
    });
}

void MainWindow::showAboutSettingsPath() {
    try {
        AboutStatusText().Text(bridge::vst3::settingsPath().parent_path().native());
    } catch (const std::exception &) {
        AboutStatusText().Text(bridge::i18n::text(L"MessageCouldNotLocateTheSettingsFolder"));
    }
}

void MainWindow::openAboutLink(std::wstring target, std::wstring_view errorKey) {
    // Let the menu finish processing the click and restoring focus before opening the target.
    DispatcherQueue().TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
        [weak = get_weak(), target = std::move(target), errorKey] {
            const auto window = weak.get();
            if (!window || !window->hwnd_) {
                return;
            }
            const bool opened = bridge::shell::openInBrowser(reinterpret_cast<HWND>(window->hwnd_), target.c_str());
            if (!window->hwnd_) {
                return;
            }
            if (opened) {
                window->showAboutSettingsPath();
            } else {
                window->AboutStatusText().Text(bridge::i18n::text(errorKey));
            }
        });
}

void MainWindow::openAboutDocument(const wchar_t *file) {
    constexpr auto errorKey = L"MessageCouldNotOpenTheDocumentFromThe";
    try {
        auto localized = std::filesystem::path(file);
        if (!bridge::i18n::isRussian()) {
            localized.replace_extension(L".en.html");
        }
        std::wstring executable(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (length > 0 && length < executable.size()) {
            executable.resize(length);
            const auto appDirectory = std::filesystem::path(executable).parent_path();
            auto document = appDirectory / L"docs" / localized;
            if (!std::filesystem::is_regular_file(document) && appDirectory.filename() == L"app") {
                document = appDirectory.parent_path() / L"docs" / localized;
            }
            if (std::filesystem::is_regular_file(document)) {
                openAboutLink(document.native(), errorKey);
                return;
            }
        }
    } catch (const std::filesystem::filesystem_error &) {
    }
    AboutStatusText().Text(bridge::i18n::text(errorKey));
}

bool MainWindow::openSettingsFolder() const {
    try {
        const auto folder = bridge::vst3::settingsPath().parent_path();
        std::filesystem::create_directories(folder);
        return bridge::shell::openTarget(reinterpret_cast<HWND>(hwnd_), folder.c_str());
    } catch (const std::exception &) {
        return false;
    }
}
} // namespace winrt::DspAsioBridge::implementation
