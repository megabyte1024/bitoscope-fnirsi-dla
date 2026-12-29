/*
 * SPDX-License-Identifier: MIT
 */

#include "channel_padding.h"

#include <bit>
#include <format>

namespace fnirsi {

uint32_t paddedChannelCount(uint32_t selected, uint32_t inputs) {
  if (selected == 0 || selected > inputs) return 0;
  return std::bit_ceil(selected);
}

std::expected<uint32_t, std::string> recordedChannelMask(uint32_t user_mask, uint32_t inputs) {
  if (user_mask == 0) return std::unexpected("channel mask selects no channel");
  if ((uint64_t{user_mask} >> inputs) != 0) {
    return std::unexpected(
        std::format("channel mask selects channel above D{}; analyzer has D0 to D{}", inputs - 1, inputs - 1));
  }
  const uint32_t padded = paddedChannelCount(static_cast<uint32_t>(std::popcount(user_mask)), inputs);
  uint32_t recorded = user_mask;
  for (uint32_t c = 0; static_cast<uint32_t>(std::popcount(recorded)) < padded; ++c) recorded |= 1u << c;
  return recorded;
}

}
