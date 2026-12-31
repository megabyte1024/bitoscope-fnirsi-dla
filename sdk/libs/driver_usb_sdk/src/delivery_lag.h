/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>

namespace bitoscope::plugin_c_sdk {

class DeliveryLag {
 public:
  DeliveryLag(uint64_t bytesPerSecond, uint64_t limitBytes, uint64_t wantedBytes);

  bool isChecked() const { return bytesPerSecond_ != 0 && limitBytes_ != 0; }

  void nothingArrivedUntil(uint64_t nowMs) { quietUntilMs_ = nowMs; }
  std::optional<uint64_t> onArrival(uint64_t nowMs, uint64_t arrivedBytes, bool noReadWasPending);

  uint64_t lagMs() const;

 private:
  int64_t inTimeAt(uint64_t nowMs) const;

  uint64_t bytesPerSecond_;
  uint64_t limitBytes_;
  uint64_t wantedBytes_;
  uint64_t quietUntilMs_ = 0;
  bool started_ = false;
  uint64_t startMs_ = 0;
  int64_t inTimeBehind_ = 0;
  uint64_t inTimeMs_ = 0;
  uint64_t lagBytes_ = 0;
};

}
