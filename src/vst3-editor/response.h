#pragma once

#include <filesystem>
#include <string_view>

namespace bridge::vst3 {
void measureResponse(const std::filesystem::path &settings, std::wstring_view sampleRate);
} // namespace bridge::vst3
