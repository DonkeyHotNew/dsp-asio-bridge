// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <string_view>

namespace bridge::host {
enum class ErrorOperation {
    System, Com, AsioDriver, LoadXt, CreateXt, SessionControls, Wait, AudioCapture,
    LaunchPipe, LaunchHandles, LaunchProcess
};

inline constexpr std::array<std::string_view, 11> errorOperations{
    "system", "com", "asio_driver", "load_xt", "create_xt", "session_controls", "wait", "audio_capture",
    "launch_pipe", "launch_handles", "launch_process"
};

inline constexpr const char *errorOperationName(ErrorOperation operation) noexcept {
    return errorOperations[static_cast<std::size_t>(operation)].data();
}
} // namespace bridge::host
