/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "ipc_la_acquisition.h"

namespace bitoscope::ipc::la {

enum class CeilingRule { numberOfChannels, channelGroups };

struct RateCeiling {
  uint64_t milliHz = 0;
  CeilingRule rule = CeilingRule::numberOfChannels;
  uint32_t limitingChannelMask = 0;
  bool operator==(const RateCeiling&) const = default;
};

std::optional<RateCeiling> rateCeiling(uint32_t channelMask, std::span<const uint64_t> ceilingsByNumberOfChannels,
                                       std::span<const RateGroup> groups);

std::string ceilingText(const RateCeiling& ceiling);

}
