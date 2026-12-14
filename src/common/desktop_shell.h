// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>
#include <ole2.h>
#include <exdisp.h>
#include <oleauto.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

namespace bridge::shell {

// Ask the running desktop shell to launch the target using its associations and environment.
inline HRESULT executeFromDesktop(PCWSTR target, PCWSTR arguments = nullptr, int showWindow = SW_SHOWNORMAL) {
    using Microsoft::WRL::ComPtr;

    ComPtr<IShellWindows> windows;
    auto result = CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows));
    if (FAILED(result)) {
        return result;
    }

    VARIANT location{}, unused{};
    location.vt = VT_I4;
    location.lVal = CSIDL_DESKTOP;
    long hwnd{};
    ComPtr<IDispatch> desktop;
    result = windows->FindWindowSW(&location, &unused, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &desktop);
    if (result != S_OK) {
        return result == S_FALSE ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND) : result;
    }

    ComPtr<IServiceProvider> provider;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> view;
    ComPtr<IDispatch> background;
    ComPtr<IShellFolderViewDual> viewAutomation;
    ComPtr<IDispatch> application;
    ComPtr<IShellDispatch2> shell;
    if (FAILED(result = desktop.As(&provider)) ||
        FAILED(result = provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
        FAILED(result = browser->QueryActiveShellView(&view)) ||
        FAILED(result = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&background))) ||
        FAILED(result = background.As(&viewAutomation)) ||
        FAILED(result = viewAutomation->get_Application(&application)) ||
        FAILED(result = application.As(&shell))) {
        return result;
    }

    const auto file = SysAllocString(target);
    VARIANT args{}, show{};
    if (arguments) {
        args.vt = VT_BSTR;
        args.bstrVal = SysAllocString(arguments);
    }
    show.vt = VT_I4;
    show.lVal = showWindow;
    result = E_OUTOFMEMORY;
    if (file && (!arguments || args.bstrVal)) {
        if (showWindow != SW_HIDE && showWindow != SW_SHOWNOACTIVATE &&
            showWindow != SW_SHOWMINNOACTIVE && showWindow != SW_SHOWNA) {
            // Let the desktop shell pass foreground activation to the browser.
            CoAllowSetForegroundWindow(shell.Get(), nullptr);
        }
        result = shell->ShellExecute(file, args, unused, unused, show);
    }
    VariantClear(&args);
    SysFreeString(file);
    return result;
}

inline bool openTarget(HWND owner, PCWSTR target) {
    return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", target, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

inline bool openInBrowser(HWND owner, PCWSTR target) {
    return SUCCEEDED(executeFromDesktop(target)) || openTarget(owner, target);
}

} // namespace bridge::shell
