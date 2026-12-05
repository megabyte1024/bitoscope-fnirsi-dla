/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>

namespace fnirsi {

struct OverflowFacts {
  bool packed = false;
  uint64_t rateHz = 0;
  uint32_t inputs = 0;
  uint64_t deliveredBytes = 0;
  uint64_t millisecondsToLastDelivery = 0;
};

inline constexpr uint64_t kAnalyzerMemoryDataBytes = 469'762'048;
inline constexpr uint64_t kSustainedPackedBytesPerSecond = 150'000'000;

std::string overflowAdvice(const OverflowFacts& facts);

std::string sampleRateText(uint64_t hz);

}
