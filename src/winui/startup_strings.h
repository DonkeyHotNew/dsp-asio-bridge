#pragma once

#include "ui_language.h"

namespace bridge::i18n {
inline const wchar_t *launcherError() noexcept {
    return isRussian()
        ? L"Не удалось открыть app\\DspAsioBridge.exe. Распакуйте ZIP целиком.\nКод Windows: "
        : L"Could not open app\\DspAsioBridge.exe. Extract the entire ZIP archive.\nWindows error: ";
}

inline const wchar_t *termsError() noexcept {
    return isRussian()
        ? L"Не удалось показать условия Windows App SDK или сохранить согласие в папке настроек."
        : L"Could not display the Windows App SDK terms or save consent in the settings folder.";
}

inline const wchar_t *runtimeError() noexcept {
    return isRussian()
        ? L"Не удалось загрузить Windows App SDK. Распакуйте ZIP целиком.\nКод Windows: "
        : L"Could not load Windows App SDK. Extract the entire ZIP archive.\nWindows error: ";
}
} // namespace bridge::i18n
