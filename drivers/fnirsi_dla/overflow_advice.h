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
  uint64_t deliveredSamples = 0;
};

inline constexpr uint64_t kPackedBytesPerSecondAnalyzerMemoryCarries = 100'000'000;

std::string overflowAdvice(const OverflowFacts& facts);

std::string sampleRateText(uint64_t hz);

}
