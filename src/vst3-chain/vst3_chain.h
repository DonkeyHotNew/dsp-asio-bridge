#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bridge::vst3 {
inline constexpr unsigned maxDspLatencyFrames = 32'768;
class LegacyVst2EnabledError : public std::runtime_error {
  public:
    static constexpr char code[] = "legacy_vst2_enabled";

    LegacyVst2EnabledError() : std::runtime_error("Legacy VST2 plug-in is enabled") {}
};

struct Slot {
    std::filesystem::path path;
    bool enabled = true;
    std::wstring parameters;

    bool hasParameters() const noexcept { return !parameters.empty(); }
};

struct Chain {
    bool bypass = false;
    unsigned dspLatencyFrames = 0;
    std::vector<Slot> slots;

    size_t size() const noexcept { return slots.size(); }
};

struct Migration {
    std::vector<std::wstring> discardedDlls;
    bool hasEnabledDll = false;
    bool hasLegacyCrossfeed = false;

    bool blocksStart(bool bypass) const noexcept { return hasEnabledDll && !bypass; }
};

struct LoadedChain {
    Chain chain;
    Migration migration;
};

struct XtLaunch {
    std::wstring options;
    const wchar_t *processor = L"passthrough";

    const wchar_t *optionText() const noexcept { return options.c_str(); }
};

std::filesystem::path settingsPath();
bool isPluginAvailable(const std::filesystem::path &path);
LoadedChain load(const std::filesystem::path &path);
Chain loadForPlayback(const std::filesystem::path &path);
void save(const std::filesystem::path &path, const Chain &chain);
void saveBypass(const std::filesystem::path &path, bool bypass);
void updateSlotChunk(const std::filesystem::path &settings, size_t slot, const std::filesystem::path &target,
                     const std::wstring &parameters);
XtLaunch prepareXt(const Chain &chain, const std::filesystem::path &config,
                   const std::filesystem::path &host, std::wstring_view endpoint);
} // namespace bridge::vst3
