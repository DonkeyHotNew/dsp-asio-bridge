#pragma once

#include "vac_audio.h"
#include <span>

namespace bridge::vac::wire {
struct Endpoint {
    std::wstring id;
    std::wstring instance;
    unsigned cable{};
    EDataFlow flow{};
};

std::vector<Line> pair(std::span<const Endpoint> endpoints);
// Decodes the byte counts returned by the driver, independent of the size of its output buffers.
Snapshot decode(std::span<const BYTE> cable, std::span<const BYTE> records);
Snapshot ioFailure(DWORD error);
}
