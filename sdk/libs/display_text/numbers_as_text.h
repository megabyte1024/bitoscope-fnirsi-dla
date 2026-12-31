/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>

namespace bitoscope::display_text {

std::string withThousands(std::uint64_t value);

std::string withThousandsSigned(std::int64_t value);

std::string formatFixed(std::uint64_t value, unsigned decimals);

std::string formatFrequency(std::uint64_t milliHz);

std::string channelNumbers(std::uint32_t channelMask);

std::string channelsText(std::uint32_t channelMask);

}
