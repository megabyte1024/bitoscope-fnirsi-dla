/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>

namespace bitoscope::ipc {

inline constexpr std::chrono::milliseconds kStartLimit{30'000};
inline constexpr std::chrono::milliseconds kAnswerLimit{5000};

}
