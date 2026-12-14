#include "vst3_chain.h"
#include "../common/ascii_text.h"
#include "../common/utf8_text.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace bridge::vst3 {
namespace {
constexpr unsigned maxSlots = 64;

std::string_view trim(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r");
    return start == text.npos ? std::string_view{} : text.substr(start, text.find_last_not_of(" \t\r") - start + 1);
}

bool legacyCrossfeedKey(std::string_view key) {
    constexpr std::string_view prefix = "slot.";
    constexpr std::string_view suffix = ".rme_crossfeed";
    return key.starts_with(prefix) && key.ends_with(suffix) && key.size() > prefix.size() + suffix.size() &&
           key.substr(prefix.size(), key.size() - prefix.size() - suffix.size()).find_first_not_of("0123456789") ==
               key.npos;
}

unsigned number(std::string_view value, unsigned limit) {
    unsigned result{};
    const auto *end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || result > limit) {
        throw std::runtime_error("Invalid number in vst3.ini");
    }
    return result;
}

bool singleLine(std::wstring_view value) noexcept {
    return value.find(L'\0') == value.npos && value.find_first_of(L"\r\n") == value.npos;
}

bool hasExtension(const std::filesystem::path &path, const wchar_t *extension) {
    return _wcsicmp(path.extension().c_str(), extension) == 0;
}

template <typename T> bool readAt(std::ifstream &file, std::streamoff offset, T &value) {
    file.clear();
    return static_cast<bool>(file.seekg(offset).read(reinterpret_cast<char *>(&value), sizeof(value)));
}

// Inspect the module on disk. This check never loads the plug-in.
template <size_t length>
bool exportsPluginEntry(const std::filesystem::path &path, const char (&entryPoint)[length]) {
    std::ifstream file(path, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 pe{};
    if (!readAt(file, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        !readAt(file, dos.e_lfanew, pe) || pe.Signature != IMAGE_NT_SIGNATURE ||
        pe.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || (pe.FileHeader.Characteristics & IMAGE_FILE_DLL) == 0 ||
        pe.FileHeader.SizeOfOptionalHeader < sizeof(pe.OptionalHeader) ||
        pe.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || pe.OptionalHeader.NumberOfRvaAndSizes == 0 ||
        pe.FileHeader.NumberOfSections == 0 || pe.FileHeader.NumberOfSections > 96) {
        return false;
    }
    const auto sectionTable = static_cast<std::streamoff>(dos.e_lfanew) +
                              static_cast<std::streamoff>(offsetof(IMAGE_NT_HEADERS64, OptionalHeader)) +
                              pe.FileHeader.SizeOfOptionalHeader;
    std::vector<IMAGE_SECTION_HEADER> sections(pe.FileHeader.NumberOfSections);
    file.seekg(sectionTable).read(reinterpret_cast<char *>(sections.data()),
                                 static_cast<std::streamsize>(sections.size() * sizeof(IMAGE_SECTION_HEADER)));
    if (!file) {
        return false;
    }
    const auto offsetOf = [&sections](DWORD rva, std::uint64_t bytes) -> std::streamoff {
        for (const auto &section : sections) {
            if (rva >= section.VirtualAddress) {
                const auto delta = rva - section.VirtualAddress;
                if (delta < section.SizeOfRawData && bytes <= section.SizeOfRawData - delta) {
                    return static_cast<std::streamoff>(section.PointerToRawData) + delta;
                }
            }
        }
        return -1;
    };
    IMAGE_EXPORT_DIRECTORY exports{};
    const auto directory = pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const auto exportOffset = offsetOf(directory.VirtualAddress, sizeof(exports));
    if (directory.Size < sizeof(exports) || exportOffset < 0 || !readAt(file, exportOffset, exports)) {
        return false;
    }
    const auto names = offsetOf(exports.AddressOfNames, std::uint64_t{exports.NumberOfNames} * sizeof(DWORD));
    if (names < 0) {
        return false;
    }
    for (DWORD index = 0; index < exports.NumberOfNames; ++index) {
        DWORD nameRva{};
        if (!readAt(file, names + static_cast<std::streamoff>(index) * static_cast<std::streamoff>(sizeof(DWORD)),
                    nameRva)) {
            return false;
        }
        std::array<char, length> name{};
        const auto nameOffset = offsetOf(nameRva, name.size());
        if (nameOffset >= 0 && readAt(file, nameOffset, name) &&
            std::string_view(name.data(), name.size()) == std::string_view(entryPoint, length)) {
            return true;
        }
    }
    return false;
}

void validateSlot(const Slot &slot) {
    const auto &path = slot.path.native();
    if (!slot.path.is_absolute() || !hasExtension(slot.path, L".vst3") ||
        !singleLine(path) || path.find(L'"') != path.npos || !singleLine(slot.parameters)) {
        throw std::runtime_error("Each plug-in requires an absolute .vst3 path and single-line parameters");
    }
}

void validateChain(const Chain &chain) {
    if (chain.size() > maxSlots || chain.dspLatencyFrames > maxDspLatencyFrames) {
        throw std::runtime_error("VST3 slot count or DSP latency exceeds the supported limit");
    }
    for (const auto &slot : chain.slots) {
        validateSlot(slot);
    }
}

void writeAtomically(const std::filesystem::path &path, const std::string &text, bool replace = true) {
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    static std::atomic<unsigned> sequence{};
    auto pending = path;
    pending += L"." + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(sequence.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
    std::ofstream file(pending, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    const auto flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0U);
    if (!file || !MoveFileExW(pending.c_str(), path.c_str(), flags)) {
        DeleteFileW(pending.c_str());
        throw std::runtime_error("Cannot write VST3 configuration");
    }
}

struct SettingsLock {
    SettingsLock() {
        const auto acquired = mutex ? WaitForSingleObject(mutex.get(), 1500) : WAIT_FAILED;
        if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
            throw std::runtime_error("Cannot lock the VST3 settings");
        }
    }
    ~SettingsLock() { ReleaseMutex(mutex.get()); }

    struct Close {
        void operator()(void *handle) const noexcept { CloseHandle(handle); }
    };
    std::unique_ptr<void, Close> mutex{CreateMutexW(nullptr, FALSE, L"Local\\DspAsioBridge-Vst3Settings")};
};

std::string readSettings(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open vst3.ini");
    }
    std::ostringstream text;
    text << file.rdbuf();
    if (file.bad() || text.bad()) {
        throw std::runtime_error("Cannot read vst3.ini");
    }
    return text.str();
}
} // namespace

std::filesystem::path settingsPath() {
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    std::wstring path(length, L'\0');
    const DWORD written = length ? GetEnvironmentVariableW(L"LOCALAPPDATA", path.data(), length) : 0;
    if (!written || written >= length) {
        throw std::runtime_error("LOCALAPPDATA is unavailable");
    }
    path.resize(written);
    return std::filesystem::path(path) / L"dsp_asio_bridge" / L"vst3.ini";
}

LoadedChain load(const std::filesystem::path &path) {
    if (!std::filesystem::exists(path)) {
        return {};
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open vst3.ini");
    }

    LoadedChain loaded;
    auto &[chain, migration] = loaded;
    std::map<std::string, std::string, std::less<>> fields;
    for (std::string line; std::getline(file, line);) {
        if (!ascii::isFileText(line)) {
            throw std::runtime_error("Settings must use ASCII in vst3.ini");
        }
        const auto cleaned = trim(line);
        if (cleaned.empty() || cleaned[0] == '#' || cleaned[0] == ';') {
            continue;
        }
        const auto delimiter = cleaned.find('=');
        if (delimiter == cleaned.npos) {
            throw std::runtime_error("Invalid field in vst3.ini");
        }
        const auto key = trim(cleaned.substr(0, delimiter));
        if (legacyCrossfeedKey(key)) {
            migration.hasLegacyCrossfeed = true;
            continue;
        }
        if (!fields.try_emplace(std::string(key), trim(cleaned.substr(delimiter + 1))).second) {
            throw std::runtime_error("Invalid or duplicate field in vst3.ini");
        }
    }
    if (file.bad() || !file.eof()) {
        throw std::runtime_error("Cannot read vst3.ini");
    }

    const auto take = [&fields](std::string_view key, std::string_view fallback) {
        const auto field = fields.find(key);
        if (field == fields.end()) {
            return std::string(fallback);
        }
        auto value = std::move(field->second);
        fields.erase(field);
        return value;
    };
    chain.bypass = number(take("bypass", "0"), 1) != 0;
    chain.dspLatencyFrames = number(take("dsp_latency_frames", "0"), maxDspLatencyFrames);
    const unsigned count = number(take("count", "0"), maxSlots);
    for (unsigned index = 0; index < count; ++index) {
        const auto prefix = "slot." + std::to_string(index) + ".";
        Slot slot{ascii::decode(take(prefix + "path", "")), number(take(prefix + "enabled", "1"), 1) != 0,
                  ascii::decode(take(prefix + "params", ""))};
        if (hasExtension(slot.path, L".dll")) {
            migration.discardedDlls.push_back(slot.path.filename().wstring());
            migration.hasEnabledDll |= slot.enabled;
        } else {
            chain.slots.push_back(std::move(slot));
        }
    }
    if (!fields.empty()) {
        throw std::runtime_error("Unknown field or slot outside count in vst3.ini");
    }
    validateChain(chain);
    return loaded;
}

Chain loadForPlayback(const std::filesystem::path &path) {
    auto [chain, migration] = load(path);
    if (migration.blocksStart(chain.bypass)) {
        throw LegacyVst2EnabledError{};
    }
    return chain;
}

namespace {
void writeChain(const std::filesystem::path &path, const Chain &chain) {
    std::ostringstream text;
    text << "bypass=" << chain.bypass << "\ndsp_latency_frames=" << chain.dspLatencyFrames
         << "\ncount=" << chain.size() << '\n';
    for (size_t index = 0; index < chain.size(); ++index) {
        const auto &slot = chain.slots[index];
        const auto prefix = "slot." + std::to_string(index) + ".";
        text << prefix << "path=" << ascii::encode(std::wstring_view(slot.path.native())) << '\n'
             << prefix << "enabled=" << slot.enabled << '\n';
        if (slot.hasParameters()) {
            text << prefix << "params=" << ascii::encode(std::wstring_view(slot.parameters)) << '\n';
        }
    }
    writeAtomically(path, text.str());
}

void writeMigratedChain(const std::filesystem::path &path, const Chain &chain, const Migration &migration) {
    validateChain(chain);
    if (!migration.discardedDlls.empty()) {
        auto backup = path;
        backup += L".v1.bak";
        if (!std::filesystem::exists(backup)) {
            writeAtomically(backup, readSettings(path), false);
        }
    }
    writeChain(path, chain);
}
} // namespace

void save(const std::filesystem::path &path, const Chain &chain) {
    const SettingsLock lock;
    writeMigratedChain(path, chain, load(path).migration);
}

void saveBypass(const std::filesystem::path &path, bool bypass) {
    const SettingsLock lock;
    auto [chain, migration] = load(path);
    chain.bypass = bypass;
    if (migration.discardedDlls.empty()) {
        writeChain(path, chain);
        return;
    }
    // A bypass toggle changes playback only. Keep the original list until the user edits it or clears the warning.
    auto contents = readSettings(path);
    const size_t start = contents.starts_with("\xef\xbb\xbf") ? 3 : 0;
    for (size_t pos = start; pos < contents.size();) {
        const auto newline = contents.find('\n', pos);
        const auto end = newline == contents.npos ? contents.size() : newline;
        const auto line = std::string_view(contents).substr(pos, end - pos);
        const auto delimiter = line.find('=');
        if (delimiter != line.npos && trim(line.substr(0, delimiter)) == "bypass") {
            const auto value = trim(line.substr(delimiter + 1));
            contents.replace(static_cast<size_t>(value.data() - contents.data()), value.size(), bypass ? "1" : "0");
            writeAtomically(path, contents);
            return;
        }
        pos = end + 1;
    }
    contents.insert(start, bypass ? "bypass=1\n" : "bypass=0\n");
    writeAtomically(path, contents);
}

bool isPluginAvailable(const std::filesystem::path &path) {
    std::error_code error;
    if (!hasExtension(path, L".vst3")) {
        return false;
    }
    if (std::filesystem::is_regular_file(path, error)) {
        return exportsPluginEntry(path, "GetPluginFactory");
    }
    const auto module = path / L"Contents" / L"x86_64-win" / path.filename();
    return std::filesystem::is_regular_file(module, error) && exportsPluginEntry(module, "GetPluginFactory");
}

void updateSlotChunk(const std::filesystem::path &settings, size_t slot, const std::filesystem::path &target,
                     const std::wstring &parameters) {
    const SettingsLock lock;
    auto [chain, migration] = load(settings);
    if (slot >= chain.size() || chain.slots[slot].path != target) {
        throw std::runtime_error("The edited VST3 slot changed");
    }
    chain.slots[slot].parameters = parameters;
    writeMigratedChain(settings, chain, migration);
}

XtLaunch prepareXt(const Chain &chain, const std::filesystem::path &config,
                   const std::filesystem::path &host, std::wstring_view endpoint) {
    validateChain(chain);
    std::wostringstream text;
    bool hasEnabledSlot = false;
    for (const auto &slot : chain.slots) {
        if (!slot.enabled) {
            continue;
        }
        if (!isPluginAvailable(slot.path)) {
            throw std::runtime_error("Plug-in missing or invalid: " + toUtf8(slot.path.native()));
        }
        hasEnabledSlot = true;
        text << L"VSTPlugin: Library \"" << slot.path.native() << L"\"";
        if (slot.hasParameters()) {
            text << L" " << slot.parameters;
        }
        text << L"\r\n";
    }
    if (!hasEnabledSlot) {
        return {L"input=0;output=0;float64=0;resample=0;mode=sync"};
    }
    if (!config.is_absolute() || !std::filesystem::is_regular_file(host)) {
        throw std::runtime_error("XT requires an absolute config path and EqualizerAPOHost.exe beside the wrapper DLL");
    }
    for (const auto value : {std::wstring_view{config.native()}, std::wstring_view{host.native()}, endpoint}) {
        if (value.empty() || !singleLine(value) || value.find(L';') != value.npos) {
            throw std::runtime_error("Path or endpoint cannot be passed to the XT options parser");
        }
    }
    writeAtomically(config, toUtf8(text.str()));
    std::wstring options = L"input=0;output=1;float64=0;resample=0;mode=sync;ready=5000;deadline=20000;linger=2500;";
    options += L"config=" + config.native() + L";daemon=" + host.native() + L";endpoint=";
    options += endpoint;
    return {std::move(options), L"daemon"};
}
} // namespace bridge::vst3
