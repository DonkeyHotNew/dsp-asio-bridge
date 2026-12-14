#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#include "../vst3-chain/vst3_chain.h"
#include "resource.h"
#include "startup_strings.h"

int __stdcall wXamlGeneratedMain();

namespace {
constexpr wchar_t termsSection[] = L"WindowsAppSDK";
constexpr wchar_t termsKey[] = L"TermsSha256";

std::wstring termsFingerprint(PUCHAR bytes, DWORD byteCount) {
    std::array<unsigned char, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes, byteCount, digest.data(),
                   static_cast<ULONG>(digest.size())) < 0) {
        throw std::runtime_error("Cannot hash the Windows App SDK terms");
    }
    constexpr wchar_t hex[] = L"0123456789abcdef";
    std::wstring fingerprint;
    for (const auto byte : digest) {
        fingerprint.push_back(hex[byte >> 4]);
        fingerprint.push_back(hex[byte & 15]);
    }
    return fingerprint;
}

std::wstring readTermsText(const char *bytes, int byteCount) {
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, byteCount, nullptr, 0);
    std::wstring text(length, L'\0');
    if (!length ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, byteCount, text.data(), length)) {
        throw std::runtime_error("Cannot display the Windows App SDK terms");
    }
    return text;
}

INT_PTR CALLBACK termsDialog(HWND window, UINT message, WPARAM command, LPARAM text) {
    switch (message) {
    case WM_INITDIALOG: {
        const auto terms = GetDlgItem(window, IDC_TERMS_TEXT);
        if (!terms || !SetWindowTextW(terms, reinterpret_cast<const wchar_t *>(text))) {
            EndDialog(window, -1);
            return TRUE;
        }
        // Set the focus explicitly so the dialog manager does not select the entire text.
        SetFocus(terms);
        SendMessageW(terms, EM_SETSEL, 0, 0);
        SendMessageW(terms, EM_SCROLLCARET, 0, 0);
        return FALSE;
    }
    case WM_CLOSE:
        EndDialog(window, IDCANCEL);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(command) == IDOK || LOWORD(command) == IDCANCEL) {
            EndDialog(window, LOWORD(command));
            return TRUE;
        }
        break;
    }
    return FALSE;
}

bool acceptWindowsAppSdkTerms(HINSTANCE instance) {
    const auto resource = FindResourceW(instance, MAKEINTRESOURCEW(IDR_WINDOWS_APP_SDK_TERMS), RT_RCDATA);
    const auto data = resource ? LoadResource(instance, resource) : nullptr;
    const auto bytes = data ? static_cast<PUCHAR>(LockResource(data)) : nullptr;
    const auto size = resource ? SizeofResource(instance, resource) : 0;
    if (!bytes || !size) {
        throw std::runtime_error("The Windows App SDK terms resource is missing");
    }

    const auto fingerprint = termsFingerprint(bytes, size);
    const auto settings = bridge::vst3::settingsPath().parent_path() / L"windows-app-sdk.ini";
    std::array<wchar_t, 66> saved{};
    const auto length = GetPrivateProfileStringW(termsSection, termsKey, L"", saved.data(),
                                                 static_cast<DWORD>(saved.size()), settings.c_str());
    if (std::wstring_view(saved.data(), length) == fingerprint) {
        return true;
    }

    const auto license = readTermsText(reinterpret_cast<const char *>(bytes), static_cast<int>(size));
    const auto dialog = bridge::i18n::isRussian() ? IDD_WINDOWS_APP_SDK_TERMS : IDD_WINDOWS_APP_SDK_TERMS_EN;
    const auto choice = DialogBoxParamW(instance, MAKEINTRESOURCEW(dialog), nullptr, termsDialog,
                                       reinterpret_cast<LPARAM>(license.c_str()));
    if (choice == IDCANCEL) {
        return false;
    }
    if (choice != IDOK) {
        throw std::runtime_error("Cannot open the Windows App SDK terms dialog");
    }

    std::filesystem::create_directories(settings.parent_path());
    if (!WritePrivateProfileStringW(termsSection, termsKey, fingerprint.c_str(), settings.c_str())) {
        throw std::runtime_error("Cannot save consent to the Windows App SDK terms");
    }
    return true;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        if (!acceptWindowsAppSdkTerms(instance)) {
            return ERROR_CANCELLED;
        }
    } catch (const std::exception &) {
        MessageBoxW(nullptr, bridge::i18n::termsError(),
                    L"DSP ASIO Bridge", MB_OK | MB_ICONERROR);
        return ERROR_CANNOT_MAKE;
    }

    // For the unpackaged build, loading the app-local runtime enables registration-free WinRT.
    if (!LoadLibraryExW(L"Microsoft.WindowsAppRuntime.dll", nullptr,
                        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        const auto error = GetLastError();
        const auto message = bridge::i18n::runtimeError() +
                             std::to_wstring(error);
        MessageBoxW(nullptr, message.c_str(), L"DSP ASIO Bridge", MB_OK | MB_ICONERROR);
        return static_cast<int>(error);
    }
    return wXamlGeneratedMain();
}
