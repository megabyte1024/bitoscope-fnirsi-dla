/*
 * SPDX-License-Identifier: MIT
 */

#include "applied_threshold.h"

namespace fnirsi {

void AppliedThreshold::isNow(std::optional<int32_t> millivolts, Clock::time_point now) {
  if (millivolts == millivolts_) return;
  millivolts_ = millivolts;
  since_ = now;
}

bool AppliedThreshold::hasSettledAt(int32_t millivolts, std::chrono::milliseconds settling,
                                    Clock::time_point now) const {
  return millivolts_ == millivolts && now - since_ >= settling;
}

}
