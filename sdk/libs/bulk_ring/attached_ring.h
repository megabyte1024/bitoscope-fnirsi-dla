/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>

#include "ring_layout.h"
#include "ring_objects.h"

namespace bitoscope::bulk_ring {

struct Timing {
  std::function<uint64_t()> now_ms;
  uint64_t stale_after_ms = kDefaultStaleAfterMs;

  uint64_t now() const;
};

struct RingSize {
  uint32_t slot_count = 0;
  uint64_t slot_payload_bytes = 0;
};

std::expected<void, std::string> checkRingName(std::string_view name);

std::expected<uint64_t, std::string> mappingBytesFor(const RingSize& size);

std::string wakeObjectName(std::string_view ring_name);

std::string producerWakeObjectName(std::string_view ring_name);

class AttachedRing {
 public:
  static std::expected<AttachedRing, std::string> open(std::string_view name, Timing timing);

  AttachedRing(std::string name, SharedMapping mapping, WakeObject consumer_wake, WakeObject producer_wake,
               const RingSize& checked_size, uint64_t capture_id, uint32_t flush_after_ms, Timing timing);

  const std::string& name() const { return name_; }
  uint32_t slotCount() const { return checked_size_.slot_count; }
  uint64_t slotPayloadBytes() const { return checked_size_.slot_payload_bytes; }
  uint64_t captureId() const { return capture_id_; }
  uint32_t flushAfterMs() const { return flush_after_ms_; }

  void removeNames() noexcept;

  uint64_t nowMs() const { return timing_.now(); }

  uint64_t produced() const;
  uint64_t consumed() const;
  ProducerState producerState() const;
  ConsumerState consumerState() const;
  uint64_t consumerHeartbeatMs() const;

 protected:
  const SharedMapping& mapping() const { return mapping_; }
  const WakeObject& consumerWake() const { return consumer_wake_; }
  const WakeObject& producerWake() const { return producer_wake_; }
  uint64_t staleAfterMs() const { return timing_.stale_after_ms; }

  layout::ControlBlock& control() const;
  layout::SlotHeader& slotHeader(uint64_t index) const;
  uint8_t* chunkArea(uint64_t index) const;

 private:
  friend struct RingTestAccess;

  std::string name_;
  SharedMapping mapping_;
  WakeObject consumer_wake_;
  WakeObject producer_wake_;
  RingSize checked_size_;
  uint64_t capture_id_ = 0;
  uint32_t flush_after_ms_ = 0;
  Timing timing_;
};

}
