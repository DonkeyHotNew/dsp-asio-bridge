#pragma once

#include "protocol.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

namespace bridge::vst3 {
struct ParameterState {
    Steinberg::Vst::ParamID id{};
    Steinberg::Vst::ParamValue value{};
};

struct PluginState {
    Bytes component;
    Bytes controller;
    std::vector<ParameterState> parameters;
};

Bytes readStream(Steinberg::IBStream &stream);
bool writeStream(Steinberg::IBStream &stream, std::span<const char> bytes);
Bytes joinState(const PluginState &state);
PluginState splitState(std::span<const char> bytes);
} // namespace bridge::vst3
