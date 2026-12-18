#include "pch.h"
#include "tray_icon.h"
#include "controller_strings.h"
#include "resource.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>
#include <cwchar>
#include <algorithm>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")

namespace bridge::ui {
namespace {
constexpr UINT trayMessage = WM_APP + 40;
constexpr UINT iconId = 1;
constexpr UINT showCommand = 1;
constexpr UINT exitCommand = 2;
// WM_CLOSE marker shared with DspAsioBridge.iss. Old builds ignore wParam.
constexpr WPARAM exitMarker = 0x42524558;

// Setup registers only the installed WinUI executable, not the launcher or portable copies.
GUID installedIconGuid() noexcept {
    wchar_t image[32768]{};
    const auto length = GetModuleFileNameW(nullptr, image, ARRAYSIZE(image));
    if (!length || length >= ARRAYSIZE(image)) return {};
    wchar_t value[39]{};
    DWORD bytes = sizeof(value);
    GUID guid{};
    if (RegGetValueW(HKEY_CURRENT_USER, LR"(Software\DspAsioBridge\Tray)", image,
                     RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS ||
        bytes != sizeof(value) || value[0] != L'{' || value[37] != L'}' ||
        FAILED(CLSIDFromString(value, &guid))) return {};
    return guid;
}

constexpr UINT_PTR migrationTimer = 0x42524447;
constexpr wchar_t pendingKey[] = LR"(Software\DspAsioBridge\PendingTray)";
constexpr wchar_t historyKey[] = LR"(Control Panel\NotifyIconSettings)";

struct Key {
    HKEY handle{};
    ~Key() { if (handle) RegCloseKey(handle); }
};

bool sameImage(HKEY record, const wchar_t *image) {
    wchar_t path[32768];
    DWORD bytes = sizeof(path);
    return RegGetValueW(record, nullptr, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &bytes) == ERROR_SUCCESS &&
           CompareStringOrdinal(path, -1, image, -1, TRUE) == CSTR_EQUAL;
}

LSTATUS readNumber(HKEY key, const wchar_t *field, DWORD &number) {
    DWORD bytes = sizeof(number);
    return RegGetValueW(key, nullptr, field, RRF_RT_REG_DWORD, nullptr, &number, &bytes);
}

// Never create a Shell record. Retry only while Explorer is publishing the new one.
bool migrateTray(const GUID &guid) {
    wchar_t image[32768];
    const auto length = GetModuleFileNameW(nullptr, image, ARRAYSIZE(image));
    if (!length || length >= ARRAYSIZE(image)) return true;
    Key pending;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pendingKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                      &pending.handle) != ERROR_SUCCESS) return true;
    wchar_t oldId[21]{};
    DWORD bytes = sizeof(oldId);
    if (RegGetValueW(pending.handle, nullptr, image, RRF_RT_REG_SZ, nullptr, oldId, &bytes) != ERROR_SUCCESS ||
        !*oldId || wcspbrk(oldId, L"\\/") || wcsspn(oldId, L"0123456789") != wcslen(oldId)) return true;
    Key history, legacy;
    DWORD uid{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, historyKey, 0, KEY_READ, &history.handle) != ERROR_SUCCESS ||
        RegOpenKeyExW(history.handle, oldId, 0, KEY_QUERY_VALUE, &legacy.handle) != ERROR_SUCCESS ||
        !sameImage(legacy.handle, image) || readNumber(legacy.handle, L"UID", uid) != ERROR_SUCCESS || uid != iconId ||
        RegQueryValueExW(legacy.handle, L"IconGuid", nullptr, nullptr, nullptr, nullptr) != ERROR_FILE_NOT_FOUND)
        return true;

    wchar_t expected[39]{};
    if (!StringFromGUID2(guid, expected, ARRAYSIZE(expected))) return true;
    for (DWORD index = 0;; ++index) {
        wchar_t id[256]{};
        DWORD size = ARRAYSIZE(id);
        if (RegEnumKeyExW(history.handle, index, id, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            return false;
        Key current;
        if (RegOpenKeyExW(history.handle, id, 0, KEY_QUERY_VALUE, &current.handle) != ERROR_SUCCESS) continue;
        wchar_t actual[39]{};
        bytes = sizeof(actual);
        if (RegGetValueW(current.handle, nullptr, L"IconGuid", RRF_RT_REG_SZ, nullptr, actual, &bytes) != ERROR_SUCCESS ||
            _wcsicmp(actual, expected) != 0 || !sameImage(current.handle, image)) continue;

        DWORD oldValue{}, newValue{};
        const auto oldStatus = readNumber(legacy.handle, L"IsPromoted", oldValue);
        const auto newStatus = readNumber(current.handle, L"IsPromoted", newValue);
        if ((oldStatus != ERROR_SUCCESS && oldStatus != ERROR_FILE_NOT_FOUND) || oldValue > 1 ||
            (newStatus != ERROR_SUCCESS && newStatus != ERROR_FILE_NOT_FOUND) || newValue > 1) return true;
        if (oldStatus == ERROR_SUCCESS && newStatus == ERROR_FILE_NOT_FOUND) {
            Key writable;
            if (RegOpenKeyExW(history.handle, id, 0, KEY_SET_VALUE, &writable.handle) != ERROR_SUCCESS ||
                RegSetValueExW(writable.handle, L"IsPromoted", 0, REG_DWORD,
                               reinterpret_cast<const BYTE *>(&oldValue), sizeof(oldValue)) != ERROR_SUCCESS ||
                readNumber(current.handle, L"IsPromoted", newValue) != ERROR_SUCCESS || newValue != oldValue)
                return true;
        }
        if (RegDeleteKeyW(history.handle, oldId) == ERROR_SUCCESS)
            RegDeleteValueW(pending.handle, image);
        return true;
    }
}

NOTIFYICONDATAW iconFor(HWND window, const GUID &guid) noexcept {
    NOTIFYICONDATAW icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = iconId;
    if (guid != GUID_NULL) {
        icon.uFlags = NIF_GUID;
        icon.guidItem = guid;
    }
    return icon;
}

// A tool window keeps the tray usable while the WinUI window is hidden.
// Native buttons preserve accessibility names, keyboard focus and click semantics.
constexpr wchar_t popupClass[] = L"DspAsioBridge.TrayMenu";
constexpr UINT menuAction = WM_APP + 41;
constexpr int rowHeight = 40;

int scale(HWND window, int value) noexcept {
    return MulDiv(value, static_cast<int>(GetDpiForWindow(window)), 96);
}

struct Palette {
    COLORREF background, text, hover, highlight, divider;
    bool dark;
};

Palette menuPalette() noexcept {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        return {GetSysColor(COLOR_MENU), GetSysColor(COLOR_MENUTEXT), GetSysColor(COLOR_HIGHLIGHT),
                GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_MENUTEXT), false};
    }
    DWORD light = 1;
    DWORD bytes = sizeof(light);
    const bool dark = RegGetValueW(HKEY_CURRENT_USER,
        LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"AppsUseLightTheme",
        RRF_RT_REG_DWORD, nullptr, &light, &bytes) == ERROR_SUCCESS && !light;
    if (dark) return {RGB(32,32,32), RGB(250,250,250), RGB(58,58,58), RGB(255,255,255), RGB(86,86,86), true};
    return {RGB(250,250,250), RGB(24,24,24), RGB(232,232,232), RGB(0,0,0), RGB(211,211,211), false};
}

void fillMenu(HDC dc, const RECT &bounds, COLORREF color) noexcept {
    SetDCBrushColor(dc, color);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

LRESULT CALLBACK menuButton(HWND button, UINT message, WPARAM key, LPARAM data, UINT_PTR, DWORD_PTR) noexcept {
    const auto popup = GetParent(button);
    if (message == WM_KEYDOWN) {
        switch (key) {
        case VK_ESCAPE:
            PostMessageW(popup, WM_CLOSE, 0, 0);
            return 0;
        case VK_RETURN:
            SendMessageW(button, BM_CLICK, 0, 0);
            return 0;
        case VK_UP: case VK_DOWN: case VK_TAB: case VK_HOME: case VK_END: {
            const bool first = key == VK_HOME || (key != VK_END && GetDlgCtrlID(button) == exitCommand);
            SendMessageW(popup, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
            SetFocus(GetDlgItem(popup, first ? showCommand : exitCommand));
            return 0;
        }
        }
    } else if (message == WM_MOUSEMOVE && !GetWindowLongPtrW(button, GWLP_USERDATA)) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        if (TrackMouseEvent(&track)) {
            SetWindowLongPtrW(button, GWLP_USERDATA, 1);
            InvalidateRect(button, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE) {
        SetWindowLongPtrW(button, GWLP_USERDATA, 0);
        InvalidateRect(button, nullptr, FALSE);
    }
    return DefSubclassProc(button, message, key, data);
}

LRESULT CALLBACK popupProc(HWND popup, UINT message, WPARAM wParam, LPARAM lParam) noexcept {
    switch (message) {
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) PostMessageW(popup, WM_CLOSE, 0, 0);
        break;
    case WM_CANCELMODE:
    case WM_DPICHANGED:
    case WM_SETTINGCHANGE:
        PostMessageW(popup, WM_CLOSE, 0, 0);
        return 0;
    case WM_COMMAND:
        if (HIWORD(wParam) == BN_CLICKED && (LOWORD(wParam) == showCommand || LOWORD(wParam) == exitCommand)) {
            PostMessageW(GetWindow(popup, GW_OWNER), menuAction, LOWORD(wParam), 0);
            PostMessageW(popup, WM_CLOSE, 0, 0);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(popup, &paint);
        const auto colors = menuPalette();
        RECT bounds{};
        GetClientRect(popup, &bounds);
        fillMenu(dc, bounds, colors.background);
        bounds.top = scale(popup, rowHeight);
        bounds.bottom = bounds.top + scale(popup, 1);
        fillMenu(dc, bounds, colors.divider);
        EndPaint(popup, &paint);
        return 0;
    }
    case WM_DRAWITEM: {
        const auto &item = *reinterpret_cast<const DRAWITEMSTRUCT *>(lParam);
        const auto colors = menuPalette();
        const bool focus = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
        const bool hot = focus || (item.itemState & ODS_SELECTED) || GetWindowLongPtrW(item.hwndItem, GWLP_USERDATA);
        const auto saved = SaveDC(item.hDC);
        fillMenu(item.hDC, item.rcItem, colors.background);
        RECT inner = item.rcItem;
        InflateRect(&inner, -scale(popup, 4), -scale(popup, 4));
        if (hot) {
            SelectObject(item.hDC, GetStockObject(NULL_PEN));
            SelectObject(item.hDC, GetStockObject(DC_BRUSH));
            SetDCBrushColor(item.hDC, colors.hover);
            RoundRect(item.hDC, inner.left, inner.top, inner.right, inner.bottom, scale(popup, 8), scale(popup, 8));
        }
        const auto font = CreateFontW(-scale(popup, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Variable Text");
        if (font) SelectObject(item.hDC, font);
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, hot ? colors.highlight : colors.text);
        RECT label = item.rcItem;
        label.left += scale(popup, 16);
        wchar_t text[128]{};
        GetWindowTextW(item.hwndItem, text, ARRAYSIZE(text));
        DrawTextW(item.hDC, text, -1, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        if (focus) {
            InflateRect(&inner, -2, -2);
            DrawFocusRect(item.hDC, &inner);
        }
        RestoreDC(item.hDC, saved);
        if (font) DeleteObject(font);
        return TRUE;
    }
    }
    return DefWindowProcW(popup, message, wParam, lParam);
}
} // namespace

TrayIcon::~TrayIcon() { detach(); }

void TrayIcon::attach(HWND window, bool enabled) noexcept {
    window_ = window;
    // Keep the HWND for second-instance activation, but let Windows minimize normally.
    if (!enabled) return;
    guid_ = installedIconGuid();
    if (SetWindowSubclass(window, callback, iconId, reinterpret_cast<DWORD_PTR>(this))) {
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    }
}

bool TrayIcon::addIcon() const noexcept {
    auto icon = iconFor(window_, guid_);
    icon.uFlags |= NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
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

void TrayIcon::migrateVisibility() noexcept {
    if (!migrationAttempts_) return;
    if (migrateTray(guid_) || --migrationAttempts_ == 0) {
        KillTimer(window_, migrationTimer);
        migrationAttempts_ = 0;
    }
}

bool TrayIcon::hide() noexcept {
    if (!hidden_) {
        if (!addIcon()) {
            return false;
        }
        hidden_ = true;
        if (guid_ != GUID_NULL) {
            migrationAttempts_ = 10;
            migrateVisibility();
            if (migrationAttempts_) SetTimer(window_, migrationTimer, 250, nullptr);
        }
        ShowWindow(window_, SW_HIDE);
    }
    return true;
}

void TrayIcon::show() noexcept {
    const bool fromTray = hidden_;
    if (fromTray) {
        auto icon = iconFor(window_, guid_);
        Shell_NotifyIconW(NIM_DELETE, &icon);
        hidden_ = false;
    }
    ShowWindow(window_, SW_RESTORE);
    SetForegroundWindow(window_);
    // The caption can retain its hot button across SW_HIDE. WM_NCMOUSELEAVE
    // alone does not refresh the WinUI title bar. Use the real cursor position.
    POINT cursor{};
    if (fromTray && GetCursorPos(&cursor)) {
        const auto point = MAKELPARAM(cursor.x, cursor.y);
        const auto hit = SendMessageW(window_, WM_NCHITTEST, 0, point);
        SendMessageW(window_, WM_NCMOUSEMOVE, static_cast<WPARAM>(hit), point);
    }
}

void TrayIcon::detach() noexcept {
    if (window_) {
        if (hidden_) {
            auto icon = iconFor(window_, guid_);
            Shell_NotifyIconW(NIM_DELETE, &icon);
            hidden_ = false;
        }
        if (migrationAttempts_) KillTimer(window_, migrationTimer);
        RemoveWindowSubclass(window_, callback, iconId);
        window_ = nullptr;
    }
}

void TrayIcon::menu(POINT position) noexcept {
    WNDCLASSW wc{};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = popupProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = popupClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    NOTIFYICONIDENTIFIER identifier{};
    identifier.cbSize = sizeof(identifier);
    identifier.hWnd = window_;
    identifier.uID = iconId;
    identifier.guidItem = guid_;
    RECT anchor{};
    if (Shell_NotifyIconGetRect(&identifier, &anchor) != S_OK || IsRectEmpty(&anchor)) {
        if (position.x == -1 && position.y == -1) GetCursorPos(&position);
        anchor = {position.x, position.y, position.x + 1, position.y + 1};
    }
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, popupClass, L"",
        WS_POPUP | WS_CLIPCHILDREN, anchor.left, anchor.top, 1, 1, window_, nullptr, wc.hInstance, nullptr);
    if (!popup) return;
    // The anchor is inside the taskbar, outside the desktop work area.
    const auto &screen = monitor.rcMonitor;
    const int width = scale(popup, 104);
    const int row = scale(popup, rowHeight);
    const int height = 2 * row + scale(popup, 1);
    if (width > screen.right - screen.left || height > screen.bottom - screen.top) {
        DestroyWindow(popup);
        return;
    }
    const auto centerX = anchor.left + (anchor.right - anchor.left) / 2;
    const auto centerY = anchor.top + (anchor.bottom - anchor.top) / 2;
    const auto x = std::clamp(centerX, screen.left, screen.right - width);
    const auto y = centerY - height >= screen.top ? centerY - height
                                                 : (std::min)(centerY, screen.bottom - height);
    const auto corners = DWMWCP_ROUND;
    const BOOL dark = menuPalette().dark;
    DwmSetWindowAttribute(popup, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    DwmSetWindowAttribute(popup, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    for (const auto id : {showCommand, exitCommand}) {
        const auto button = CreateWindowExW(0, L"BUTTON",
            bridge::i18n::text(id == showCommand ? L"TrayShow" : L"TrayExit"),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, id == showCommand ? 0 : height - row,
            width, row, popup, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), wc.hInstance, nullptr);
        if (!button || !SetWindowSubclass(button, menuButton, id, 0)) {
            DestroyWindow(popup);
            return;
        }
    }
    SetWindowPos(popup, HWND_TOPMOST, x, y, width, height, SWP_SHOWWINDOW);
    SetForegroundWindow(popup);
    SendMessageW(popup, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
    SetFocus(GetDlgItem(popup, showCommand));
}

LRESULT CALLBACK TrayIcon::callback(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR, DWORD_PTR context) noexcept {
    auto &tray = *reinterpret_cast<TrayIcon *>(context);
    if (message == WM_NCDESTROY) {
        tray.detach();
    } else if (message == menuAction && tray.hidden_) {
        if (wParam == showCommand) tray.show();
        if (wParam == exitCommand) PostMessageW(window, WM_CLOSE, exitMarker, 0);
        return 0;
    } else if (message == WM_TIMER && wParam == migrationTimer && tray.migrationAttempts_) {
        tray.migrateVisibility();
        return 0;
    } else if (message == WM_QUERYENDSESSION || message == WM_ENDSESSION) {
        tray.endingSession_ = message == WM_QUERYENDSESSION || wParam != 0;
    } else if (message == WM_CLOSE && wParam == exitMarker) {
        return DefSubclassProc(window, message, 0, 0);
    } else if (!tray.endingSession_ && (message == WM_CLOSE ||
               (message == WM_SYSCOMMAND && (wParam & 0xfff0) == SC_CLOSE))) {
        // The native caption and UI Automation can use different close paths.
        // If Explorer is unavailable, keep an accessible taskbar button.
        if (!tray.hide()) ShowWindow(window, SW_MINIMIZE);
        return 0;
    } else if (tray.hidden_ && message == trayMessage && (tray.guid_ != GUID_NULL || HIWORD(lParam) == iconId)) {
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
