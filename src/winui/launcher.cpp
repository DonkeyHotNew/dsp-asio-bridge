#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

#include "startup_strings.h"

namespace {
int launchError(DWORD code) {
    const auto message = bridge::i18n::launcherError() + std::to_wstring(code);
    MessageBoxW(nullptr, message.c_str(), L"DSP ASIO Bridge", MB_OK | MB_ICONERROR);
    return static_cast<int>(code);
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
    std::wstring program(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size()));
    if (length == 0 || length >= program.size()) {
        return launchError(GetLastError());
    }
    program.resize(length);
    program.resize(program.find_last_of(L'\\') + 1);
    program += L"app\\DspAsioBridge.exe";

    std::wstring command = L"\"" + program + L"\"";
    if (*arguments) {
        command += L' ';
        command += arguments;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &process)) {
        return launchError(GetLastError());
    }
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hThread);
    DWORD code{};
    if (WaitForSingleObject(process.hProcess, INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(process.hProcess, &code)) {
        code = GetLastError();
    }
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
}
