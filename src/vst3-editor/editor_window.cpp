#include "editor_window.h"

#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"

#include <dwmapi.h>

#include <algorithm>

namespace bridge::vst3 {
using namespace Steinberg;
namespace {
constexpr auto className = L"DspAsioBridge.Vst3Editor";
constexpr DWORD baseStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
constexpr DWORD extendedStyle = WS_EX_DLGMODALFRAME;

UINT restoreCaptionMessage() noexcept {
    static const auto message = RegisterWindowMessageW(L"DspAsioBridge.Vst3Editor.RestoreCaption");
    return message;
}

void applyCaption(HWND window) noexcept {
    HIGHCONTRASTW contrast{sizeof(contrast), 0, nullptr};
    if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) ||
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        return;
    }
    const BOOL dark = TRUE;
    constexpr COLORREF color = RGB(32, 32, 32);
    constexpr COLORREF text = RGB(240, 240, 240);
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &color, sizeof(color));
    DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &color, sizeof(color));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

struct DpiContext {
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiContext() { if (old) SetThreadDpiAwarenessContext(old); }
};

struct ResizeGuard {
    explicit ResizeGuard(bool &resizing) : resizing_(resizing) { resizing_ = true; }
    ~ResizeGuard() { resizing_ = false; }
    bool &resizing_;
};
} // namespace

class EditorWindow::Frame final : public U::Implements<U::Directly<IPlugFrame>> {
  public:
    explicit Frame(EditorWindow &window) : window_(&window) {}
    void detach() noexcept { window_ = nullptr; }

    tresult PLUGIN_API resizeView(IPlugView *view, ViewRect *size) override {
        return window_ ? window_->resizeView(view, size) : kResultFalse;
    }

  private:
    EditorWindow *window_;
};

bool EditorWindow::open(IPtr<IPlugView> view, const std::wstring &title, HWND owner, HINSTANCE module) {
    if (window_) {
        focus();
        return true;
    }
    if (!view || view->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue) {
        return false;
    }
    const DpiContext dpiContext;
    WNDCLASSW wc{};
    wc.lpfnWndProc = dispatch;
    wc.hInstance = module;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = className;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    const RECT bounds = [&] {
        RECT result{};
        if (IsWindowVisible(owner) && !IsIconic(owner) && GetWindowRect(owner, &result)) {
            return result;
        }
        MONITORINFO info{sizeof(info)};
        GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTOPRIMARY), &info);
        return info.rcWork;
    }();
    auto frame = owned(new Frame(*this));
    taskbarIcon_ = LoadIconW(module, MAKEINTRESOURCEW(101));
    style_ = baseStyle | (view->canResize() == kResultTrue ? WS_THICKFRAME : 0);
    window_ = CreateWindowExW(extendedStyle, className, title.c_str(), style_, bounds.left, bounds.top,
                              320, 240, nullptr, nullptr, module, this);
    if (!window_) {
        return false;
    }
    SendMessageW(window_, WM_SETICON, ICON_SMALL, 0);
    applyCaption(window_);
    view_ = std::move(view);
    frame_ = std::move(frame);
    view_->setFrame(frame_);
    const auto dpi = GetDpiForWindow(window_);
    scale(dpi);
    ViewRect size;
    if (view_->getSize(&size) != kResultOk) {
        close();
        return false;
    }
    resize(size, dpi);
    if (view_->attached(window_, kPlatformTypeHWND) != kResultOk) {
        close();
        return false;
    }
    attached_ = true;
    RECT windowRect{};
    GetWindowRect(window_, &windowRect);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto width = windowRect.right - windowRect.left;
    const auto height = windowRect.bottom - windowRect.top;
    const auto &work = monitor.rcWork;
    auto left = (bounds.left + bounds.right - width) / 2;
    auto top = (bounds.top + bounds.bottom - height) / 2;
    left = std::clamp(left, work.left, std::max(work.left, work.right - width));
    top = std::clamp(top, work.top, std::max(work.top, work.bottom - height));
    SetWindowPos(window_, nullptr, left, top, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_SHOWWINDOW);
    focus();
    return true;
}

void EditorWindow::close() {
    if (window_) {
        DestroyWindow(window_);
    }
}

void EditorWindow::focus() const {
    if (window_) {
        ShowWindow(window_, SW_RESTORE);
        SetForegroundWindow(window_);
    }
}

void EditorWindow::resize(const ViewRect &size, UINT dpi) {
    RECT frame{0, 0, size.getWidth(), size.getHeight()};
    AdjustWindowRectExForDpi(&frame, style_, FALSE, extendedStyle, dpi);
    SetWindowPos(window_, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
}

void EditorWindow::scale(UINT dpi) {
    FUnknownPtr<IPlugViewContentScaleSupport> scaling(view_.get());
    if (scaling) {
        scaling->setContentScaleFactor(static_cast<float>(dpi) / 96.f);
    }
}

tresult EditorWindow::resizeView(const IPlugView *view, ViewRect *size) {
    if (!window_ || view_.get() != view || !size || size->getWidth() <= 0 || size->getHeight() <= 0) {
        return kInvalidArgument;
    }
    if (resizing_) {
        return kResultOk;
    }
    const ResizeGuard guard(resizing_);
    resize(*size, GetDpiForWindow(window_));
    return attached_ ? view_->onSize(size) : kResultOk;
}

LRESULT CALLBACK EditorWindow::dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *self = reinterpret_cast<EditorWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // Answer the Shell without attaching an icon to the native caption.
    if (self && message == WM_GETICON && wparam == ICON_BIG && self->taskbarIcon_) {
        return reinterpret_cast<LRESULT>(self->taskbarIcon_);
    }
    if (self && self->view_) {
        if (message >= 0xC000 && message == restoreCaptionMessage()) {
            applyCaption(window);
            return 0;
        }
        switch (message) {
        case WM_DPICHANGED: {
            const auto &suggested = *reinterpret_cast<const RECT *>(lparam);
            SetWindowPos(window, nullptr, suggested.left, suggested.top, 0, 0,
                         SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
            self->scale(HIWORD(wparam));
            ViewRect size;
            if (self->view_->getSize(&size) == kResultOk) {
                self->resize(size, HIWORD(wparam));
            }
            return 0;
        }
        case WM_SIZING: {
            auto &frame = *reinterpret_cast<RECT *>(lparam);
            RECT margin{};
            AdjustWindowRectExForDpi(&margin, self->style_, FALSE, extendedStyle, GetDpiForWindow(window));
            ViewRect size(0, 0, frame.right - frame.left - margin.right + margin.left,
                          frame.bottom - frame.top - margin.bottom + margin.top);
            if (self->view_->canResize() != kResultTrue) {
                self->view_->getSize(&size);
            } else {
                self->view_->checkSizeConstraint(&size);
            }
            const auto width = size.getWidth() + margin.right - margin.left;
            const auto height = size.getHeight() + margin.bottom - margin.top;
            if (wparam == WMSZ_LEFT || wparam == WMSZ_TOPLEFT || wparam == WMSZ_BOTTOMLEFT) {
                frame.left = frame.right - width;
            } else {
                frame.right = frame.left + width;
            }
            if (wparam == WMSZ_TOP || wparam == WMSZ_TOPLEFT || wparam == WMSZ_TOPRIGHT) {
                frame.top = frame.bottom - height;
            } else {
                frame.bottom = frame.top + height;
            }
            return TRUE;
        }
        case WM_SIZE:
            if (self->attached_ && !self->resizing_ && wparam != SIZE_MINIMIZED) {
                RECT client{};
                GetClientRect(window, &client);
                ViewRect size(0, 0, client.right, client.bottom);
                ViewRect existing;
                if (self->view_->getSize(&existing) != kResultOk ||
                    existing.getWidth() != size.getWidth() || existing.getHeight() != size.getHeight()) {
                    const ResizeGuard guard(self->resizing_);
                    self->view_->onSize(&size);
                }
            }
            return 0;
        case WM_DESTROY:
            static_cast<Frame *>(self->frame_.get())->detach();
            if (self->attached_) {
                self->view_->removed();
                self->attached_ = false;
            }
            self->view_->setFrame(nullptr);
            self->view_ = nullptr;
            self->frame_ = nullptr;
            break;
        }
    }
    if (self && message == WM_NCDESTROY) {
        self->window_ = nullptr;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace bridge::vst3
