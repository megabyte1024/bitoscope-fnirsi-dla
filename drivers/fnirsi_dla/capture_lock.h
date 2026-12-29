/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <expected>
#include <mutex>
#include <string>
#include <string_view>

namespace fnirsi {

inline constexpr std::string_view kGeneratorLockedWhileCapturing =
    "signal generator locked while capture runs; nothing sent to analyzer";

class CaptureLock {
 public:
  class Capturing {
   public:
    explicit Capturing(CaptureLock& lock);
    ~Capturing();
    Capturing(const Capturing&) = delete;
    Capturing& operator=(const Capturing&) = delete;

   private:
    CaptureLock& lock_;
  };

  [[nodiscard]] std::expected<std::unique_lock<std::mutex>, std::string> holdIdle();

 private:
  std::mutex mutex_;
  bool capturing_ = false;
};

}
