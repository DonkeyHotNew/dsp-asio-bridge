#include "editor_channel.h"
#include "editor_window.h"
#include "response.h"
#include "target.h"
#include "../vst3-chain/vst3_chain.h"

#include <objbase.h>

#include <cstdio>
#include <array>
#include <string_view>

namespace {
using namespace bridge::vst3;
using namespace Steinberg;
using namespace Steinberg::Vst;

int edit(const std::filesystem::path &settings, unsigned slot, HWND owner, HANDLE stop, const std::wstring &channelName) {
    const auto mutex = editorMutex();
    const auto acquired = mutex ? WaitForSingleObject(mutex.get(), 1500) : WAIT_FAILED;
    if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
        throw std::runtime_error("Another VST3 editor is open");
    }
    const auto release = [](void *handle) { ReleaseMutex(handle); };
    const std::unique_ptr<void, decltype(release)> lock(mutex.get(), release);
    std::unique_ptr<EditorChannel> channel;
    Handle handoff;
    if (!channelName.empty()) {
        channel = std::make_unique<EditorChannel>(channelName);
        handoff = editorHandoff(channelName);
        if (!handoff) {
            throw std::runtime_error("Cannot open the VST3 editor handoff event");
        }
    }
    auto *commands = channel ? channel->operator->() : nullptr;
    const auto signedSlot = static_cast<LONG>(slot + 1);
    const auto clearOffline = [signedSlot](EditorCommands *state) {
        InterlockedCompareExchange(&state->offlineSlot, 0, signedSlot);
    };
    const std::unique_ptr<EditorCommands, decltype(clearOffline)> offline(commands, clearOffline);
    if (commands) {
        InterlockedExchange(&commands->offlineSlot, signedSlot);
    }
    const auto liveTakesOver = [&] {
        return commands && (readCommand(commands->preparing[slot]) != 0 || readCommand(commands->ready[slot]) != 0);
    };
    if (liveTakesOver() || (stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0)) {
        return 0;
    }
    DWORD ownerProcess{};
    GetWindowThreadProcessId(owner, &ownerProcess);
    const Handle parent(ownerProcess ? OpenProcess(SYNCHRONIZE, FALSE, ownerProcess) : nullptr);
    if (owner && !parent) {
        return 0;
    }
    const auto chain = load(settings).chain;
    if (slot >= chain.size()) {
        throw std::runtime_error("VST3 editor slot is missing");
    }
    const auto &selected = chain.slots[slot];
    auto target = std::make_unique<Target>(selected.path);
    target->restore(selected.parameters);
    target->setup({kOffline, kSample64, 512, 48000.});
    target->flush();
    EditorWindow window;
    if (!window.open(target->editor(), selected.path.stem().wstring(), owner, GetModuleHandleW(nullptr))) {
        throw std::runtime_error("This VST3 editor cannot open a Win32 window");
    }
    std::puts("editor ready");
    std::fflush(stdout);
    std::uint64_t saved{};
    const auto save = [&] {
        if (target->edited() != saved) {
            target->flush();
            if (target->applied() != target->edited()) {
                throw std::runtime_error("The VST3 processor rejected its parameter changes");
            }
            const auto base64 = encodeBase64(target->state());
            if (base64.empty()) {
                throw std::runtime_error("The VST3 effect did not return state");
            }
            updateSlotChunk(settings, slot, selected.path, L"ChunkData " + base64);
            saved = target->applied();
        }
    };
    std::array<HANDLE, 3> events{};
    DWORD eventCount = 0;
    if (stop) {
        events[eventCount++] = stop;
    }
    if (parent) {
        events[eventCount++] = parent.get();
    }
    const auto stopCount = eventCount;
    if (handoff) {
        events[eventCount++] = handoff.get();
    }
    while (window.isOpen()) {
        const auto wait = MsgWaitForMultipleObjects(eventCount, events.data(), FALSE, 50, QS_ALLINPUT);
        if (wait < WAIT_OBJECT_0 + stopCount || wait == WAIT_FAILED || liveTakesOver()) {
            window.close();
            break;
        }
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        save();
    }
    save();
    return 0;
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct Uninitialize {
        HRESULT result;
        ~Uninitialize() { if (SUCCEEDED(result)) CoUninitialize(); }
    } uninitialize{apartment};
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--measure-response") {
        if (argc != 4) {
            std::fputs("Usage: dsp_vst3_editor --measure-response <vst3.ini> <sample_rate_hz>\n", stderr);
            return 2;
        }
        try {
            if (FAILED(apartment)) {
                throw std::runtime_error("Cannot initialize COM for VST3 measurement");
            }
            measureResponse(std::filesystem::absolute(argv[2]), argv[3]);
            return 0;
        } catch (const bridge::vst3::LegacyVst2EnabledError &error) {
            std::fprintf(stderr, "error code=%s %s\n", error.code, error.what());
            return 2;
        } catch (const std::exception &error) {
            std::fprintf(stderr, "error %s\n", error.what());
            return 2;
        }
    }
    try {
        if (argc == 3 && std::wstring_view(argv[1]) == L"--probe") {
            const Target target(std::filesystem::absolute(argv[2]));
            const auto view = target.editor();
            const auto supported = view && view->isPlatformTypeSupported(Steinberg::kPlatformTypeHWND) == Steinberg::kResultTrue;
            std::puts(supported ? "editor=yes" : "editor=no");
            return supported ? 0 : 1;
        }
        if ((argc >= 5 && argc <= 7) && std::wstring_view(argv[1]) == L"--open") {
            const auto asNumber = [](const wchar_t *value) { return std::wcstoull(value, nullptr, 10); };
            const auto slot = asNumber(argv[3]);
            if (slot < 64) {
                return edit(std::filesystem::absolute(argv[2]), static_cast<unsigned>(slot),
                            reinterpret_cast<HWND>(asNumber(argv[4])),
                            argc > 5 ? reinterpret_cast<HANDLE>(asNumber(argv[argc - 1])) : nullptr,
                            argc == 7 ? argv[5] : L"");
            }
        }
        std::fputs("Usage: dsp_vst3_editor --probe <path> | --open <vst3.ini> <slot> <owner HWND> [[channel] stop]"
                   " | --measure-response <vst3.ini> <sample_rate_hz>\n", stderr);
    } catch (const std::exception &error) {
        std::printf("error %s\n", error.what());
    }
    return 2;
}
