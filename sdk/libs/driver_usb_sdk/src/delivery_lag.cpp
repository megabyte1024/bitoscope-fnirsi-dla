/*
 * SPDX-License-Identifier: MIT
 */

#include "delivery_lag.h"

#include <algorithm>

#include "saturating_math.h"

namespace bitoscope::plugin_c_sdk {

DeliveryLag::DeliveryLag(uint64_t bytesPerSecond, uint64_t limitBytes, uint64_t wantedBytes)
    : bytesPerSecond_(bytesPerSecond), limitBytes_(limitBytes), wantedBytes_(wantedBytes) {}

std::optional<uint64_t> DeliveryLag::onArrival(uint64_t nowMs, uint64_t arrivedBytes, bool noReadWasPending) {
  if (!started_) {
    started_ = true;
    startMs_ = noReadWasPending ? quietUntilMs_ : nowMs;
    inTimeMs_ = startMs_;
  }
  const auto sampled = static_cast<int64_t>(saturatingMul(nowMs - startMs_, bytesPerSecond_) / 1000);
  const int64_t behind = sampled - static_cast<int64_t>(arrivedBytes);
  if (behind <= inTimeAt(nowMs)) {
    inTimeBehind_ = behind;
    inTimeMs_ = nowMs;
  }
  const uint64_t stillWanted = wantedBytes_ > arrivedBytes ? wantedBytes_ - arrivedBytes : 0;
  lagBytes_ = (std::min)(static_cast<uint64_t>(behind - inTimeAt(nowMs)), stillWanted);
  if (lagBytes_ >= limitBytes_) return lagBytes_;
  return std::nullopt;
}

uint64_t DeliveryLag::lagMs() const {
  return bytesPerSecond_ == 0 ? 0 : saturatingMul(lagBytes_, 1000) / bytesPerSecond_;
}

int64_t DeliveryLag::inTimeAt(uint64_t nowMs) const {
  constexpr uint64_t kClockTolerancePpm = 500;
  constexpr uint64_t kPpmMsPerSecond = 1'000'000'000;
  const uint64_t drift = saturatingMul(nowMs - inTimeMs_, bytesPerSecond_ * kClockTolerancePpm) / kPpmMsPerSecond;
  return inTimeBehind_ + static_cast<int64_t>(drift);
}

}
