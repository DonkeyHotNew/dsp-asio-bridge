#pragma once

#include <windows.h>
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/base/smartpointer.h"

#include <string>

namespace bridge::vst3 {
class EditorWindow final {
  public:
    ~EditorWindow() { close(); }
    bool open(Steinberg::IPtr<Steinberg::IPlugView> view, const std::wstring &title, HWND owner, HINSTANCE module);
    void close();
    bool isOpen() const noexcept { return window_ != nullptr; }
    void focus() const;

  private:
    class Frame;
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    Steinberg::tresult resizeView(const Steinberg::IPlugView *view, Steinberg::ViewRect *size);
    void resize(const Steinberg::ViewRect &size, UINT dpi);
    void scale(UINT dpi);
    HWND window_{};
    HICON taskbarIcon_{};
    DWORD style_{};
    Steinberg::IPtr<Steinberg::IPlugView> view_;
    Steinberg::IPtr<Steinberg::IPlugFrame> frame_;
    bool attached_ = false;
    bool resizing_ = false;
};
} // namespace bridge::vst3
