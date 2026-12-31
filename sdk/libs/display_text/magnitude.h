/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <limits>

namespace bitoscope::display_text {

constexpr uint64_t magnitudeOf(int64_t value) {
  return value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
}

static_assert(magnitudeOf((std::numeric_limits<int64_t>::min)()) == uint64_t{1} << 63);
static_assert(magnitudeOf(-1) == 1 && magnitudeOf(0) == 0 && magnitudeOf(1) == 1);

}
