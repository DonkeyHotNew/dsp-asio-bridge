#include "protocol.h"

#include <windows.h>
#include <wincrypt.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace bridge::vst3 {
namespace {
constexpr DWORD maxChunk = 128 * 1024 * 1024;
constexpr std::uint32_t proxyMagic = 0x31504244; // DBP1

void append(Bytes &bytes, std::wstring_view value) {
    if (value.size() * sizeof(wchar_t) > maxChunk) {
        throw std::runtime_error("Proxy field is too large");
    }
    const auto count = static_cast<std::uint32_t>(value.size());
    const auto *header = reinterpret_cast<const char *>(&count);
    const auto *characters = reinterpret_cast<const char *>(value.data());
    bytes.insert(bytes.end(), header, header + sizeof(count));
    if (count) {
        bytes.insert(bytes.end(), characters, characters + count * sizeof(wchar_t));
    }
}

std::uint32_t takeNumber(std::span<const char> &bytes) {
    std::uint32_t value{};
    if (bytes.size() < sizeof(value)) {
        throw std::runtime_error("Incomplete VST3 proxy state");
    }
    std::memcpy(&value, bytes.data(), sizeof(value));
    bytes = bytes.subspan(sizeof(value));
    return value;
}

std::wstring takeString(std::span<const char> &bytes) {
    const auto count = takeNumber(bytes);
    if (count > bytes.size() / sizeof(wchar_t)) {
        throw std::runtime_error("Incomplete VST3 proxy field");
    }
    std::wstring result(count, L'\0');
    std::memcpy(result.data(), bytes.data(), count * sizeof(wchar_t));
    bytes = bytes.subspan(count * sizeof(wchar_t));
    return result;
}
} // namespace

std::wstring encodeBase64(std::span<const char> bytes) {
    if (bytes.empty()) {
        return {};
    }
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD length{};
    const auto *data = reinterpret_cast<const BYTE *>(bytes.data());
    if (bytes.size() > maxChunk || !CryptBinaryToStringW(data, static_cast<DWORD>(bytes.size()), flags, nullptr, &length)) {
        throw std::runtime_error("Cannot encode VST3 state");
    }
    std::wstring text(length, L'\0');
    if (!CryptBinaryToStringW(data, static_cast<DWORD>(bytes.size()), flags, text.data(), &length)) {
        throw std::runtime_error("Cannot encode VST3 state");
    }
    text.resize(length);
    return text;
}

Bytes decodeBase64(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
    DWORD length{};
    if (text.size() > maxChunk * 2ULL ||
        !CryptStringToBinaryW(text.data(), static_cast<DWORD>(text.size()), flags, nullptr, &length, nullptr, nullptr) ||
        length > maxChunk) {
        throw std::runtime_error("Invalid VST3 ChunkData");
    }
    Bytes bytes(length);
    if (!CryptStringToBinaryW(text.data(), static_cast<DWORD>(text.size()), flags,
                              reinterpret_cast<BYTE *>(bytes.data()), &length, nullptr, nullptr)) {
        throw std::runtime_error("Invalid VST3 ChunkData");
    }
    bytes.resize(length);
    return bytes;
}

Bytes encodeProxy(const ProxyState &state) {
    const std::array<std::uint32_t, 2> header{proxyMagic, state.slot};
    Bytes bytes(sizeof(header));
    std::memcpy(bytes.data(), header.data(), bytes.size());
    append(bytes, state.target.native());
    append(bytes, state.settings.native());
    append(bytes, state.channel);
    append(bytes, state.parameters);
    return bytes;
}

ProxyState decodeProxy(std::span<const char> bytes) {
    if (takeNumber(bytes) != proxyMagic) {
        throw std::runtime_error("Invalid VST3 proxy state");
    }
    const auto slot = takeNumber(bytes);
    ProxyState state{takeString(bytes), takeString(bytes), takeString(bytes), slot, takeString(bytes)};
    if (!bytes.empty() || slot >= 64 || !state.target.is_absolute() ||
        _wcsicmp(state.target.extension().c_str(), L".vst3") != 0 ||
        (!state.settings.empty() && !state.settings.is_absolute()) ||
        (!state.channel.empty() && !state.channel.starts_with(L"Local\\DspAsioBridge-"))) {
        throw std::runtime_error("Invalid VST3 proxy configuration");
    }
    return state;
}
} // namespace bridge::vst3
