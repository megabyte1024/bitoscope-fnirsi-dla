/*
 * SPDX-License-Identifier: MIT
 */

#include "deadline.h"

#include <algorithm>
#include <thread>
#include <utility>

namespace fnirsi {

namespace {

std::chrono::milliseconds steadyNow() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch());
}

void sleepFor(std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); }

}

WaitClock steadyWaitClock() { return WaitClock{&steadyNow, &sleepFor}; }

Deadline::Deadline(std::chrono::milliseconds limit, WaitClock clock)
    : clock_(std::move(clock)), end_(clock_.now() + limit) {}

Deadline Deadline::none() {
  Deadline unlimited(std::chrono::milliseconds::zero());
  unlimited.end_.reset();
  return unlimited;
}

Deadline Deadline::earlierBy(std::chrono::milliseconds reserve) const {
  Deadline earlier = *this;
  if (earlier.end_) *earlier.end_ -= reserve;
  return earlier;
}

Deadline Deadline::within(std::chrono::milliseconds limit) const {
  Deadline sooner = *this;
  sooner.end_ = now() + (std::min)(limit, left());
  return sooner;
}

std::chrono::milliseconds Deadline::now() const { return clock_.now(); }

std::chrono::milliseconds Deadline::left() const {
  if (!end_) return std::chrono::milliseconds::max();
  return (std::max)(*end_ - now(), std::chrono::milliseconds::zero());
}

bool Deadline::pause(std::chrono::milliseconds duration) const {
  const auto remaining = left();
  if (remaining == std::chrono::milliseconds::zero()) return false;
  clock_.sleep((std::min)(duration, remaining));
  return true;
}

unsigned Deadline::transferTimeoutMs(unsigned usual_ms) const {
  const std::chrono::milliseconds usual{usual_ms};
  const auto shortest = (std::min)(kShortestTransfer, usual);
  return static_cast<unsigned>(std::clamp(left(), shortest, usual).count());
}

}
