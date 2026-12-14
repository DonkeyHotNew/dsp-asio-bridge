#pragma once

#include <windows.h>

namespace bridge::ui {
class TrayIcon {
public:
    TrayIcon() = default;
    TrayIcon(const TrayIcon &) = delete;
    TrayIcon &operator=(const TrayIcon &) = delete;
    ~TrayIcon();

    void attach(HWND window) noexcept;
    void show() noexcept;

private:
    static LRESULT CALLBACK callback(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                     UINT_PTR subclass, DWORD_PTR context) noexcept;
    bool addIcon() const noexcept;
    bool hide() noexcept;
    void detach() noexcept;
    void menu(POINT position) noexcept;

    HWND window_{};
    UINT taskbarCreated_{};
    bool hidden_ = false;
};
} // namespace bridge::ui
