/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <string>

namespace bitoscope::plugin_c_sdk {

inline constexpr std::chrono::milliseconds kEndLimit{4500};

void endThisProcess() noexcept;
void endThisProcessWithoutCleanup(int exit) noexcept;

#if defined(_WIN32)
using HostPipe = void*;
#else
using HostPipe = int;
#endif

std::expected<void, std::string> endAfterHost(HostPipe input, std::chrono::milliseconds limit, std::function<void()> end);

}
