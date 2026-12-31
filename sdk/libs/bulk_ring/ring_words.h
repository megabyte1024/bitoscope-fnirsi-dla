/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>

namespace bitoscope::bulk_ring {

template <typename T>
T loadAcquire(T& word) {
  return std::atomic_ref<T>(word).load(std::memory_order_acquire);
}

template <typename T>
T loadRelaxed(T& word) {
  return std::atomic_ref<T>(word).load(std::memory_order_relaxed);
}

template <typename T>
void storeRelease(T& word, T value) {
  std::atomic_ref<T>(word).store(value, std::memory_order_release);
}

template <typename T>
T loadSeqCst(T& word) {
  // WHY: Acquire is too weak: each side of the wake-up stores and then loads, which needs one total order.
  return std::atomic_ref<T>(word).load(std::memory_order_seq_cst);
}

template <typename T>
void storeSeqCst(T& word, T value) {
  std::atomic_ref<T>(word).store(value, std::memory_order_seq_cst);
}

}
