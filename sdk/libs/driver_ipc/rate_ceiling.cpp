/*
 * SPDX-License-Identifier: MIT
 */

#include "rate_ceiling.h"

#include <bit>
#include <cstddef>
#include <format>

#include "numbers_as_text.h"

namespace bitoscope::ipc::la {

namespace {

std::optional<uint64_t> highestRateWithinGroups(uint32_t channelMask, std::span<const RateGroup> groups) {
  std::optional<uint64_t> highest;
  for (const RateGroup& group : groups) {
    const bool holdsEveryChannel = (channelMask & ~group.channelMask) == 0;
    if (holdsEveryChannel && (!highest || group.rateCeilingMilliHz > *highest)) highest = group.rateCeilingMilliHz;
  }
  return highest;
}

uint32_t channelsThatAloneAreAtMost(uint64_t milliHz, uint32_t channelMask, std::span<const RateGroup> groups) {
  uint32_t limited = 0;
  for (uint32_t left = channelMask; left != 0; left &= left - 1) {
    const uint32_t channel = uint32_t{1} << std::countr_zero(left);
    if (highestRateWithinGroups(channel, groups) == milliHz) limited |= channel;
  }
  return limited;
}

}

std::optional<RateCeiling> rateCeiling(uint32_t channelMask, std::span<const uint64_t> ceilingsByNumberOfChannels,
                                       std::span<const RateGroup> groups) {
  if (channelMask == 0) return std::nullopt;
  std::optional<RateCeiling> ceiling;
  if (const auto highest = highestRateWithinGroups(channelMask, groups)) {
    const uint32_t alone = channelsThatAloneAreAtMost(*highest, channelMask, groups);
    ceiling = RateCeiling{*highest, CeilingRule::channelGroups, alone != 0 ? alone : channelMask};
  }
  const auto channels = static_cast<size_t>(std::popcount(channelMask));
  if (channels <= ceilingsByNumberOfChannels.size()) {
    const uint64_t byNumber = ceilingsByNumberOfChannels[channels - 1];
    if (!ceiling || byNumber < ceiling->milliHz) {
      ceiling = RateCeiling{byNumber, CeilingRule::numberOfChannels, channelMask};
    }
  }
  return ceiling;
}

std::string ceilingText(const RateCeiling& ceiling) {
  const int channels = std::popcount(ceiling.limitingChannelMask);
  const std::string limiting = ceiling.rule == CeilingRule::numberOfChannels
                                   ? std::format("{} channel{}", channels, channels == 1 ? "" : "s")
                                   : display_text::channelsText(ceiling.limitingChannelMask);
  return std::format("{}: at most {}", limiting, display_text::formatFrequency(ceiling.milliHz));
}

}
