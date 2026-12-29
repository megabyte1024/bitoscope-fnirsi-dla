/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace fnirsi {

class AppliedThreshold {
 public:
  using Clock = std::chrono::steady_clock;

  void isNow(std::optional<int32_t> millivolts, Clock::time_point now);
  [[nodiscard]] bool hasSettledAt(int32_t millivolts, std::chrono::milliseconds settling, Clock::time_point now) const;

 private:
  std::optional<int32_t> millivolts_;
  Clock::time_point since_{};
};

}
