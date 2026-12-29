/*
 * SPDX-License-Identifier: MIT
 */

#include "capture_lock.h"

namespace fnirsi {

CaptureLock::Capturing::Capturing(CaptureLock& lock) : lock_(lock) {
  const std::lock_guard guard(lock_.mutex_);
  lock_.capturing_ = true;
}

CaptureLock::Capturing::~Capturing() {
  const std::lock_guard guard(lock_.mutex_);
  lock_.capturing_ = false;
}

std::expected<std::unique_lock<std::mutex>, std::string> CaptureLock::holdIdle() {
  std::unique_lock held(mutex_);
  if (capturing_) return std::unexpected(std::string(kGeneratorLockedWhileCapturing));
  return held;
}

}
