/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

#include "ring_objects.h"
#include "ring_words.h"

namespace bitoscope::bulk_ring {

class Backoff {
 public:
  bool spin();

 private:
  static constexpr unsigned kSpins = 64;

  unsigned round_ = 0;
};

struct WaitCounters {
  uint64_t blocks = 0;
  uint64_t timeouts = 0;
  uint64_t lost = 0;
};

inline constexpr std::chrono::milliseconds kFailedWaitPause{1};

template <typename Blocked>
void waitWhile(const Blocked& blocked, uint32_t& tells_other_side_to_wake, const WakeObject& wake, uint64_t timeout_ms,
               WaitCounters& counters) {
  storeSeqCst(tells_other_side_to_wake, uint32_t{1});
  if (blocked()) {
    ++counters.blocks;
    const WakeObject::Wait woke = wake.wait(timeout_ms);
    if (woke == WakeObject::Wait::TimedOut) {
      ++counters.timeouts;
      counters.lost += blocked() ? 0 : 1;
    } else if (woke == WakeObject::Wait::Failed) {
      std::this_thread::sleep_for(kFailedWaitPause);
    }
  }
  storeRelease(tells_other_side_to_wake, uint32_t{0});
}

}
