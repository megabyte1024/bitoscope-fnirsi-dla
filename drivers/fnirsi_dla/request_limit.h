/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>

#include "bitoscope_driver.h"

namespace fnirsi {

inline constexpr std::chrono::milliseconds kTimeForAnswer{700};
inline constexpr std::chrono::milliseconds kRequestLimit =
    std::chrono::milliseconds{BITOSCOPE_ANSWER_LIMIT_MS} - kTimeForAnswer;
inline constexpr std::chrono::milliseconds kTimeAfterWaits{300};
inline constexpr std::chrono::milliseconds kTimeToGetReady = kRequestLimit - kTimeAfterWaits;

}
