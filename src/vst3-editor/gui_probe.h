#pragma once

#include "editor_channel.h"

#include <filesystem>

namespace bridge::vst3 {
enum class ProbeResult { Pending, NoEditor, HasEditor, Failed };

class GuiProbe {
  public:
    GuiProbe(const std::filesystem::path &editor, const std::filesystem::path &plugin) {
        auto arguments = L"\"" + editor.native() + L"\" --probe \"" + plugin.native() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (CreateProcessW(editor.c_str(), arguments.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &startup, &process)) {
            CloseHandle(process.hThread);
            process_.reset(process.hProcess);
        }
    }

    ~GuiProbe() {
        if (process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) {
            TerminateProcess(process_.get(), 2);
        }
    }

    ProbeResult result(DWORD wait = 0) const noexcept {
        if (process_) {
            const auto age = GetTickCount64() - started_;
            const auto remaining = age < timeoutMs ? static_cast<DWORD>(timeoutMs - age) : 0;
            const auto status = WaitForSingleObject(process_.get(), wait < remaining ? wait : remaining);
            if (status == WAIT_TIMEOUT && GetTickCount64() - started_ < timeoutMs) {
                return ProbeResult::Pending;
            }
            DWORD code{};
            if (status == WAIT_OBJECT_0 && GetExitCodeProcess(process_.get(), &code)) {
                if (code == 0) {
                    return ProbeResult::HasEditor;
                }
                if (code == 1) {
                    return ProbeResult::NoEditor;
                }
            }
        }
        return ProbeResult::Failed;
    }

    static constexpr DWORD timeoutMs = 4000;

  private:
    Handle process_;
    ULONGLONG started_ = GetTickCount64();
};
} // namespace bridge::vst3
