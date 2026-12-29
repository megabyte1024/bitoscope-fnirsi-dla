/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <span>
#include <string_view>

namespace fnirsi::tools {

enum class LoopbackAsk { check, help, unknown };

inline constexpr std::string_view kLoopbackUsage =
    "usage: fnirsi_dla_loopback_check [--help]\n"
    "Starts fnirsi_dla driver on connected DLA, runs PWM of 1300, 2100, 3700 and 5300 Hz on P0-P3, wired to\n"
    "D0-D3, captures 200000 samples at 1 MHz and compares frequencies.\n"
    "Exit code: 0 all channels pass, 1 otherwise.\n";

LoopbackAsk loopbackArgsAsk(std::span<const char* const> args);

}
