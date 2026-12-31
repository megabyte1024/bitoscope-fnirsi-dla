/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_waits.h"

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace bitoscope::bulk_ring {

namespace {

void spinHint() {
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
  _mm_pause();
#endif
}

}

bool Backoff::spin() {
  if (round_ < kSpins) {
    spinHint();
    ++round_;
    return true;
  }
  return false;
}

}
