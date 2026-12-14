#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace bridge::vst3 {
struct CloseHandleDeleter {
    void operator()(void *handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

struct EditorCommands {
    volatile LONG selected; // Slot + 1, or zero to close the open window.
    volatile LONG focusRequest;
    volatile LONG windowSlot;
    volatile LONG process;
    volatile LONG offlineSlot;
    volatile LONG preparing[64];
    volatile LONG ready[64];
    std::uintptr_t owner{};
};

class EditorChannel {
  public:
    explicit EditorChannel(const std::wstring &name, bool create = false) {
        mapping_.reset(create ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                                    sizeof(EditorCommands), name.c_str()) :
                                OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str()));
        if (mapping_) {
            commands_ = static_cast<EditorCommands *>(
                MapViewOfFile(mapping_.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(EditorCommands)));
        }
        if (!commands_) {
            throw std::runtime_error("Cannot open the local VST3 editor channel");
        }
    }
    ~EditorChannel() { UnmapViewOfFile(commands_); }
    EditorChannel(const EditorChannel &) = delete;
    EditorChannel &operator=(const EditorChannel &) = delete;
    EditorCommands *operator->() const noexcept { return commands_; }

  private:
    Handle mapping_;
    EditorCommands *commands_{};
};

inline LONG readCommand(volatile LONG &value) noexcept {
    return InterlockedCompareExchange(&value, 0, 0);
}

inline void requestEditor(EditorCommands &commands, unsigned slot) noexcept {
    InterlockedExchange(&commands.selected, static_cast<LONG>(slot + 1));
    InterlockedIncrement(&commands.focusRequest);
}

inline Handle editorMutex() {
    return Handle(CreateMutexW(nullptr, FALSE, L"Local\\DspAsioBridge-Vst3EditorWindow"));
}

inline Handle editorHandoff(const std::wstring &channelName) {
    return Handle(CreateEventW(nullptr, FALSE, FALSE, (channelName + L"-handoff").c_str()));
}
} // namespace bridge::vst3
