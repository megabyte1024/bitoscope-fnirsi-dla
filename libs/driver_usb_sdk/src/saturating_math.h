/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <limits>

namespace bitoscope::plugin_c_sdk {

constexpr uint64_t saturatingMul(uint64_t a, uint64_t b) {
  constexpr uint64_t kMost = (std::numeric_limits<uint64_t>::max)();
  return b != 0 && a > kMost / b ? kMost : a * b;
}

}
