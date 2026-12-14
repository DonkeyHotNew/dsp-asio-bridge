#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace bridge::vst3 {
using Bytes = std::vector<char>;

struct ProxyState {
    std::filesystem::path target;
    std::filesystem::path settings;
    std::wstring channel;
    unsigned slot{};
    std::wstring parameters;
};

std::wstring encodeBase64(std::span<const char> bytes);
Bytes decodeBase64(std::wstring_view text);
Bytes encodeProxy(const ProxyState &state);
ProxyState decodeProxy(std::span<const char> bytes);
} // namespace bridge::vst3
