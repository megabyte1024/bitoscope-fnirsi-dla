/*
 * SPDX-License-Identifier: MIT
 */

#include "attached_ring.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <limits>
#include <utility>

#include "numbers_as_text.h"
#include "ring_text.h"
#include "ring_words.h"

namespace bitoscope::bulk_ring {

using display_text::withThousands;

namespace {

uint64_t steadyNowMs() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

uint64_t mix64(uint64_t x) {
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

std::string wakeDigits(std::string_view ring_name) {
  uint64_t hash = 0xCBF29CE484222325ull;
  for (const char ch : ring_name) {
    hash = (hash ^ static_cast<unsigned char>(ch)) * 0x100000001B3ull;
  }
  return std::format("{:016x}", mix64(hash));
}

}

uint64_t Timing::now() const { return now_ms ? now_ms() : steadyNowMs(); }

std::expected<void, std::string> checkRingName(std::string_view name) {
  if (name.empty()) {
    return std::unexpected("ring name must not be empty");
  }
  if (name.size() > kMaxNameLength) {
    return std::unexpected(std::format("ring name {} is {} characters long; at most {} are allowed", inQuotes(name),
                                       name.size(), kMaxNameLength));
  }
  for (const char ch : name) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                    ch == '-' || ch == '_' || ch == '.';
    if (!ok) {
      return std::unexpected(std::format("ring name {} has character other than A-Z, a-z, 0-9, '-', '_' and '.'",
                                         inQuotes(name)));
    }
  }
  return {};
}

std::expected<uint64_t, std::string> mappingBytesFor(const RingSize& size) {
  if (size.slot_count == 0) {
    return std::unexpected(std::string("ring needs at least 1 slot; slot count is 0"));
  }
  if (size.slot_payload_bytes == 0) {
    return std::unexpected(std::string("ring's slots need payload size above 0 bytes"));
  }
  constexpr uint64_t kLimit =
      (std::min)(uint64_t{std::numeric_limits<size_t>::max()}, std::numeric_limits<uint64_t>::max());
  const std::string overflow = std::format("{} slots of {} payload bytes do not fit in address space",
                                           withThousands(size.slot_count), withThousands(size.slot_payload_bytes));
  if (size.slot_payload_bytes > kLimit - kPayloadAlignment - layout::kSlotFixedBytes) {
    return std::unexpected(overflow);
  }
  const uint64_t stride = layout::slotStride(size.slot_payload_bytes);
  if (stride > (kLimit - sizeof(layout::ControlBlock)) / size.slot_count) {
    return std::unexpected(overflow);
  }
  return sizeof(layout::ControlBlock) + size.slot_count * stride;
}

std::string wakeObjectName(std::string_view ring_name) { return std::format("btw-{}", wakeDigits(ring_name)); }

std::string producerWakeObjectName(std::string_view ring_name) { return std::format("btp-{}", wakeDigits(ring_name)); }

AttachedRing::AttachedRing(std::string name, SharedMapping mapping, WakeObject consumer_wake, WakeObject producer_wake,
                           const RingSize& checked_size, uint64_t capture_id, uint32_t flush_after_ms, Timing timing)
    : name_(std::move(name)),
      mapping_(std::move(mapping)),
      consumer_wake_(std::move(consumer_wake)),
      producer_wake_(std::move(producer_wake)),
      checked_size_(checked_size),
      capture_id_(capture_id),
      flush_after_ms_(flush_after_ms),
      timing_(std::move(timing)) {}

std::expected<AttachedRing, std::string> AttachedRing::open(std::string_view name, Timing timing) {
  if (auto ok = checkRingName(name); !ok) {
    return std::unexpected(ok.error());
  }
  auto mapping = SharedMapping::open(name);
  if (!mapping) {
    return std::unexpected(std::move(mapping.error()));
  }
  const std::string where = std::format("ring {}: ", inQuotes(name));
  if (mapping->bytes() < sizeof(layout::ControlBlock)) {
    return std::unexpected(std::format("{}mapping holds {} bytes, less than {}-byte control block", where,
                                       withThousands(mapping->bytes()), sizeof(layout::ControlBlock)));
  }
  layout::ControlBlock& c = *reinterpret_cast<layout::ControlBlock*>(mapping->base());
  const uint64_t magic = loadAcquire(c.info.magic);
  if (magic != kMagic) {
    return std::unexpected(std::format("{}wrong magic {} (bulk ring has {}): not bitoscope bulk ring, or not "
                                       "completely created", where, hexId(magic), hexId(kMagic)));
  }
  const uint32_t version = c.info.layout_version;
  if (version != kLayoutVersion) {
    return std::unexpected(std::format("{}layout version {}, but this build reads layout version {}", where, version,
                                       kLayoutVersion));
  }
  const RingSize size{c.info.slot_count, c.info.slot_payload_bytes};
  const auto needed = mappingBytesFor(size);
  if (!needed) {
    return std::unexpected(std::format("{}its header is not ring: {}", where, needed.error()));
  }
  if (*needed > mapping->bytes()) {
    return std::unexpected(std::format("{}mapping holds {} bytes, but its header describes {} slots of {} payload "
                                       "bytes, which need {} bytes", where, withThousands(mapping->bytes()),
                                       withThousands(size.slot_count), withThousands(size.slot_payload_bytes), *needed));
  }
  auto consumer_wake = WakeObject::open(name, wakeObjectName(name));
  if (!consumer_wake) {
    return std::unexpected(std::move(consumer_wake.error()));
  }
  auto producer_wake = WakeObject::open(name, producerWakeObjectName(name));
  if (!producer_wake) {
    return std::unexpected(std::move(producer_wake.error()));
  }
  return AttachedRing(std::string(name), std::move(*mapping), std::move(*consumer_wake), std::move(*producer_wake), size,
                      c.info.capture_id, c.info.flush_after_ms, std::move(timing));
}

void AttachedRing::removeNames() noexcept {
  mapping_.removeName();
  consumer_wake_.removeName();
  producer_wake_.removeName();
}

uint64_t AttachedRing::produced() const { return loadAcquire(control().producer.produced); }

uint64_t AttachedRing::consumed() const { return loadAcquire(control().consumer.consumed); }

ProducerState AttachedRing::producerState() const {
  return static_cast<ProducerState>(loadAcquire(control().producer.producer_state));
}

ConsumerState AttachedRing::consumerState() const {
  return static_cast<ConsumerState>(loadAcquire(control().consumer.consumer_state));
}

uint64_t AttachedRing::consumerHeartbeatMs() const { return loadAcquire(control().consumer.consumer_heartbeat_ms); }

layout::ControlBlock& AttachedRing::control() const {
  return *reinterpret_cast<layout::ControlBlock*>(mapping_.base());
}

layout::SlotHeader& AttachedRing::slotHeader(uint64_t index) const {
  return *reinterpret_cast<layout::SlotHeader*>(
      mapping_.base() + layout::slotOffset(checked_size_.slot_payload_bytes, index % checked_size_.slot_count));
}

uint8_t* AttachedRing::chunkArea(uint64_t index) const {
  return mapping_.base() + layout::chunkAreaOffset(checked_size_.slot_payload_bytes, index % checked_size_.slot_count);
}

}
