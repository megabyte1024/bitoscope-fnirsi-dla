/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "attached_ring.h"
#include "ring_layout.h"
#include "ring_waits.h"

namespace bitoscope::bulk_ring {

enum class AcquireErrorKind {
  TooLarge,
  Full,
  Timeout,
  ConsumerClosed,
  ConsumerStale,
  ConsumerInvalid,
  ProducerFinished,
};

struct AcquireError {
  AcquireErrorKind kind = AcquireErrorKind::Full;
  std::string message;
};

class RingProducer final : public AttachedRing {
 public:
  static std::expected<RingProducer, std::string> open(std::string_view name, Timing timing = {});

  explicit RingProducer(AttachedRing ring) : AttachedRing(std::move(ring)) {}

  std::expected<std::span<uint8_t>, AcquireError> tryAcquire(uint64_t max_bytes);

  std::expected<std::span<uint8_t>, AcquireError> acquire(uint64_t max_bytes, uint64_t deadline_ms);

  std::expected<void, std::string> commit(const ChunkHeader& header);

  void flush();

  bool flushIfDue();

  std::expected<void, std::string> end();

  std::expected<void, std::string> markFailed(uint64_t at_sample, uint64_t lost_samples,
                                              std::string_view reason,
                                              FailureKind kind = FailureKind::Unspecified);

 private:
  friend struct RingTestAccess;

  AcquireError finishedError() const;
  bool fits(uint64_t max_bytes) const;
  void commitSlot();
  void wakeConsumer();
  void blockUntilRoom(uint64_t timeout_ms);

  struct Filling {
    bool open = false;
    uint32_t chunks = 0;
    uint64_t payload_bytes = 0;
    uint64_t first_ms = 0;
    bool held = false;
    uint64_t reserved_bytes = 0;
    bool committed_any = false;
    uint64_t last_commit_ms = 0;
    uint64_t seen_consumed = 0;
  };
  Filling filling_;
  WaitCounters waits_;
};

}
