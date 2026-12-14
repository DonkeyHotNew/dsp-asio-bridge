#include "pch.h"
#include "tray_icon.h"
#include "controller_strings.h"
#include "resource.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

namespace bridge::ui {
namespace {
constexpr UINT trayMessage = WM_APP + 40;
constexpr UINT iconId = 1;
constexpr UINT showCommand = 1;
constexpr UINT exitCommand = 2;

NOTIFYICONDATAW iconFor(HWND window) noexcept {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = iconId;
    return icon;
}
} // namespace

TrayIcon::~TrayIcon() { detach(); }

void TrayIcon::attach(HWND window) noexcept {
    window_ = window;
    if (SetWindowSubclass(window, callback, iconId, reinterpret_cast<DWORD_PTR>(this))) {
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    }
}

bool TrayIcon::addIcon() const noexcept {
    auto icon = iconFor(window_);
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    icon.uCallbackMessage = trayMessage;
    icon.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_BRIDGE_APP));
    wcscpy_s(icon.szTip, L"DSP ASIO Bridge");
    if (!icon.hIcon || !Shell_NotifyIconW(NIM_ADD, &icon)) {
        return false;
    }
    icon.uVersion = NOTIFYICON_VERSION_4;
    if (Shell_NotifyIconW(NIM_SETVERSION, &icon)) {
        return true;
    }
    Shell_NotifyIconW(NIM_DELETE, &icon);
    return false;
}

bool TrayIcon::hide() noexcept {
    if (!hidden_) {
        if (!addIcon()) {
            return false;
        }
        hidden_ = true;
        ShowWindow(window_, SW_HIDE);
    }
    return true;
}

void TrayIcon::show() noexcept {
    if (hidden_) {
        auto icon = iconFor(window_);
        Shell_NotifyIconW(NIM_DELETE, &icon);
        hidden_ = false;
    }
    ShowWindow(window_, SW_RESTORE);
    SetForegroundWindow(window_);
}

void TrayIcon::detach() noexcept {
    if (window_) {
        if (hidden_) {
            auto icon = iconFor(window_);
            Shell_NotifyIconW(NIM_DELETE, &icon);
            hidden_ = false;
        }
        RemoveWindowSubclass(window_, callback, iconId);
        window_ = nullptr;
    }
}

void TrayIcon::menu(POINT position) noexcept {
    const auto popup = CreatePopupMenu();
    if (!popup) {
        return;
    }
    AppendMenuW(popup, MF_STRING, showCommand, bridge::i18n::text(L"TrayShow"));
    AppendMenuW(popup, MF_STRING, exitCommand, bridge::i18n::text(L"TrayExit"));
    SetMenuDefaultItem(popup, showCommand, FALSE);

    NOTIFYICONIDENTIFIER identifier{};
    identifier.cbSize = sizeof(identifier);
    identifier.hWnd = window_;
    identifier.uID = iconId;
    TPMPARAMS placement{};
    placement.cbSize = sizeof(placement);
    const bool located = Shell_NotifyIconGetRect(&identifier, &placement.rcExclude) == S_OK &&
                         !IsRectEmpty(&placement.rcExclude);
    if (located) {
        position = {placement.rcExclude.right, placement.rcExclude.bottom};
    } else if (position.x == -1 && position.y == -1) {
        GetCursorPos(&position);
    }
    SetForegroundWindow(window_);
    const auto command = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY |
                                           TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL,
                                          position.x, position.y, window_, located ? &placement : nullptr);
    DestroyMenu(popup);
    PostMessageW(window_, WM_NULL, 0, 0);
    if (command == showCommand) {
        show();
    } else if (command == exitCommand) {
        PostMessageW(window_, WM_CLOSE, 0, 0);
    }
}

LRESULT CALLBACK TrayIcon::callback(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR, DWORD_PTR context) noexcept {
    auto &tray = *reinterpret_cast<TrayIcon *>(context);
    if (message == WM_NCDESTROY) {
        tray.detach();
    } else if (message == WM_SYSCOMMAND && (wParam & 0xfff0) == SC_MINIMIZE && tray.hide()) {
        return 0;
    } else if (message == WM_SIZE && wParam == SIZE_MINIMIZED) {
        tray.hide();
    } else if (tray.hidden_ && message == trayMessage && HIWORD(lParam) == iconId) {
        switch (LOWORD(lParam)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            tray.show();
            break;
        case WM_CONTEXTMENU:
            tray.menu({GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)});
            break;
        }
        return 0;
    } else if (tray.hidden_ && tray.taskbarCreated_ != 0 && message == tray.taskbarCreated_ && !tray.addIcon()) {
        tray.show();
    }
    return DefSubclassProc(window, message, wParam, lParam);
}
} // namespace bridge::ui
