#include "state.h"

#include "pluginterfaces/base/ibstream.h"

#include <array>
#include <cstring>
#include <stdexcept>

namespace bridge::vst3 {
using namespace Steinberg;
namespace {
constexpr std::uint32_t stateMagic = 0x54533345; // E3ST
constexpr std::uint32_t stateVersion = 1;
constexpr size_t parameterBytes = sizeof(Vst::ParamID) + sizeof(Vst::ParamValue);
constexpr size_t stateLimit = 128 * 1024 * 1024;

template<typename T> void append(Bytes &bytes, const T &value) {
    const auto *data = reinterpret_cast<const char *>(&value);
    bytes.insert(bytes.end(), data, data + sizeof(value));
}
} // namespace

Bytes readStream(IBStream &stream) {
    Bytes bytes;
    std::array<char, 8192> block;
    for (;;) {
        int32 count = 0;
        const auto result = stream.read(block.data(), static_cast<int32>(block.size()), &count);
        if (count < 0 || static_cast<size_t>(count) > block.size() || bytes.size() + count > stateLimit) {
            throw std::runtime_error("VST3 state exceeds the supported size");
        }
        bytes.insert(bytes.end(), block.data(), block.data() + count);
        if (result != kResultOk || !count) {
            return bytes;
        }
    }
}

bool writeStream(IBStream &stream, std::span<const char> bytes) {
    if (bytes.empty()) {
        return true;
    }
    int32 written{};
    return bytes.size() <= stateLimit &&
           stream.write(const_cast<char *>(bytes.data()), static_cast<int32>(bytes.size()), &written) == kResultOk &&
           static_cast<size_t>(written) == bytes.size();
}

Bytes joinState(const PluginState &state) {
    if (state.controller.empty()) {
        return state.component;
    }
    constexpr size_t headerBytes = 5 * sizeof(std::uint32_t);
    const size_t size = headerBytes + state.component.size() + state.controller.size() +
                        state.parameters.size() * parameterBytes;
    if (size > stateLimit) {
        throw std::runtime_error("VST3 state exceeds the supported size");
    }
    Bytes bytes;
    bytes.reserve(size);
    append(bytes, stateMagic);
    append(bytes, stateVersion);
    append(bytes, static_cast<std::uint32_t>(state.component.size()));
    append(bytes, static_cast<std::uint32_t>(state.controller.size()));
    append(bytes, static_cast<std::uint32_t>(state.parameters.size()));
    bytes.insert(bytes.end(), state.component.begin(), state.component.end());
    bytes.insert(bytes.end(), state.controller.begin(), state.controller.end());
    for (const auto &parameter : state.parameters) {
        append(bytes, parameter.id);
        append(bytes, parameter.value);
    }
    return bytes;
}

PluginState splitState(std::span<const char> bytes) {
    std::array<std::uint32_t, 5> header{};
    if (bytes.size() < sizeof(header)) {
        return {{bytes.begin(), bytes.end()}, {}, {}};
    }
    std::memcpy(header.data(), bytes.data(), sizeof(header));
    const auto [magic, version, component, controller, count] = header;
    if (magic != stateMagic || version != stateVersion ||
        sizeof(header) + size_t{component} + controller + size_t{count} * parameterBytes != bytes.size()) {
        return {{bytes.begin(), bytes.end()}, {}, {}};
    }
    const auto *start = bytes.data() + sizeof(header);
    PluginState state{{start, start + component}, {start + component, start + component + controller}, {}};
    const auto *cursor = start + component + controller;
    state.parameters.resize(count);
    for (auto &parameter : state.parameters) {
        std::memcpy(&parameter.id, cursor, sizeof(parameter.id));
        cursor += sizeof(parameter.id);
        std::memcpy(&parameter.value, cursor, sizeof(parameter.value));
        cursor += sizeof(parameter.value);
    }
    return state;
}
} // namespace bridge::vst3
