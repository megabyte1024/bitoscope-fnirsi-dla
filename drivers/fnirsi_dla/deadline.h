/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <functional>
#include <optional>

namespace fnirsi {

struct WaitClock {
  std::function<std::chrono::milliseconds()> now;
  std::function<void(std::chrono::milliseconds)> sleep;
};

WaitClock steadyWaitClock();

class Deadline {
 public:
  static constexpr std::chrono::milliseconds kShortestTransfer{100};
  static constexpr std::chrono::milliseconds kShortestExchange = 2 * kShortestTransfer;

  explicit Deadline(std::chrono::milliseconds limit, WaitClock clock = steadyWaitClock());
  static Deadline none();

  [[nodiscard]] Deadline earlierBy(std::chrono::milliseconds reserve) const;
  [[nodiscard]] Deadline within(std::chrono::milliseconds limit) const;
  [[nodiscard]] std::chrono::milliseconds now() const;
  [[nodiscard]] std::chrono::milliseconds left() const;
  [[nodiscard]] bool pause(std::chrono::milliseconds duration) const;
  [[nodiscard]] unsigned transferTimeoutMs(unsigned usual_ms) const;

 private:
  WaitClock clock_;
  std::optional<std::chrono::milliseconds> end_;
};

}
