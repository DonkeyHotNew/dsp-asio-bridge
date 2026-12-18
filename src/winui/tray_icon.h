#pragma once

#include <windows.h>

namespace bridge::ui {
class TrayIcon {
public:
    TrayIcon() = default;
    TrayIcon(const TrayIcon &) = delete;
    TrayIcon &operator=(const TrayIcon &) = delete;
    ~TrayIcon();

    void attach(HWND window, bool enabled) noexcept;
    void show() noexcept;

private:
    static LRESULT CALLBACK callback(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                     UINT_PTR subclass, DWORD_PTR context) noexcept;
    bool addIcon() const noexcept;
    bool hide() noexcept;
    void migrateVisibility() noexcept;
    void detach() noexcept;
    void menu(POINT position) noexcept;

    HWND window_{};
    GUID guid_{};
    UINT taskbarCreated_{};
    unsigned migrationAttempts_{};
    bool hidden_ = false;
    bool endingSession_ = false;
};
} // namespace bridge::ui
