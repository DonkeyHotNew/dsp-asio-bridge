#pragma once

#include <windows.h>

#include <chrono>

namespace bridge::host {
inline constexpr LONG inheritBypass = -1;
inline constexpr std::chrono::milliseconds telemetryInterval{100};

struct Control {
    volatile LONG fifoSettings;
    volatile LONG globalBypass = 0;
};

constexpr LONG packFifo(unsigned capacityMs, unsigned prefillMs) {
    return static_cast<LONG>((capacityMs << 16) | prefillMs);
}
} // namespace bridge::host
