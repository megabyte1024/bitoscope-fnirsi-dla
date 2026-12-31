/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace bitoscope::bulk_ring {

inline constexpr uint64_t kMagic = 0x31474E4952535442ull;
inline constexpr uint32_t kLayoutVersion = 5;

inline constexpr size_t kCacheLineBytes = 64;
inline constexpr size_t kPayloadAlignment = 64;

inline constexpr size_t kMaxNameLengthOnMacos = 31;
inline constexpr size_t kMaxNameLength = kMaxNameLengthOnMacos;

inline constexpr size_t kReasonBytes = 92;

inline constexpr uint64_t kDefaultStaleAfterMs = 5000;

inline constexpr uint64_t kMaxWakeWaitMs = 50;

enum class ProducerState : uint32_t { Attached = 0, Ended = 1, Failed = 2 };

enum class FailureKind : uint32_t {
  Unspecified = 0,
  RingFull = 1,
  ConsumerStale = 2,
};
enum class ConsumerState : uint32_t { Reading = 0, Closed = 1 };

namespace layout {

inline constexpr uint32_t kMaxChunksPerSlot = 256;

struct RingInfo {
  uint64_t magic;
  uint32_t layout_version;
  uint32_t slot_count;
  uint64_t slot_payload_bytes;
  uint64_t capture_id;
  uint32_t flush_after_ms;
  uint8_t reserved[28];
};

struct ProducerLine {
  uint64_t produced;
  uint32_t producer_state;
  uint32_t producer_waiting;
  uint64_t failed_at_sample;
  uint64_t lost_samples;
  uint32_t failure_kind;
  char reason[kReasonBytes];
};

struct ConsumerLine {
  uint64_t consumed;
  uint32_t consumer_state;
  uint32_t consumer_waiting;
  uint64_t consumer_heartbeat_ms;
  uint8_t reserved[40];
};

struct ControlBlock {
  RingInfo info;
  ProducerLine producer;
  ConsumerLine consumer;
};

struct SlotHeader {
  uint32_t chunk_count;
  uint32_t reserved0;
  uint64_t used_bytes;
  uint8_t reserved[48];
};

struct ChunkRecord {
  uint64_t first_sample_index;
  uint64_t num_samples;
  uint32_t num_channels;
  uint32_t encoding;
  uint64_t sample_rate_milli_hz;
  uint64_t capture_id;
  uint64_t payload_bytes;
  uint8_t reserved[16];
};

static_assert(std::endian::native == std::endian::little,
              "the ring's layout is little-endian and is read in place");

static_assert(sizeof(RingInfo) == kCacheLineBytes);
static_assert(sizeof(ProducerLine) == 2 * kCacheLineBytes);
static_assert(sizeof(ConsumerLine) == kCacheLineBytes);
static_assert(sizeof(ControlBlock) == 4 * kCacheLineBytes);
static_assert(sizeof(SlotHeader) == kCacheLineBytes);
static_assert(sizeof(ChunkRecord) == kPayloadAlignment);

static_assert(offsetof(ControlBlock, info) == 0);
static_assert(offsetof(ControlBlock, producer) == 1 * kCacheLineBytes);
static_assert(offsetof(ControlBlock, consumer) == 3 * kCacheLineBytes);

static_assert(offsetof(RingInfo, magic) == 0);
static_assert(offsetof(RingInfo, layout_version) == 8);
static_assert(offsetof(RingInfo, slot_count) == 12);
static_assert(offsetof(RingInfo, slot_payload_bytes) == 16);
static_assert(offsetof(RingInfo, capture_id) == 24);
static_assert(offsetof(RingInfo, flush_after_ms) == 32);

static_assert(offsetof(ProducerLine, produced) == 0);
static_assert(offsetof(ProducerLine, producer_state) == 8);
static_assert(offsetof(ProducerLine, producer_waiting) == 12);
static_assert(offsetof(ProducerLine, failed_at_sample) == 16);
static_assert(offsetof(ProducerLine, lost_samples) == 24);
static_assert(offsetof(ProducerLine, failure_kind) == 32);
static_assert(offsetof(ProducerLine, reason) == 36);

static_assert(offsetof(ConsumerLine, consumed) == 0);
static_assert(offsetof(ConsumerLine, consumer_state) == 8);
static_assert(offsetof(ConsumerLine, consumer_waiting) == 12);
static_assert(offsetof(ConsumerLine, consumer_heartbeat_ms) == 16);

static_assert(offsetof(SlotHeader, chunk_count) == 0);
static_assert(offsetof(SlotHeader, used_bytes) == 8);

static_assert(offsetof(ChunkRecord, first_sample_index) == 0);
static_assert(offsetof(ChunkRecord, num_samples) == 8);
static_assert(offsetof(ChunkRecord, num_channels) == 16);
static_assert(offsetof(ChunkRecord, encoding) == 20);
static_assert(offsetof(ChunkRecord, sample_rate_milli_hz) == 24);
static_assert(offsetof(ChunkRecord, capture_id) == 32);
static_assert(offsetof(ChunkRecord, payload_bytes) == 40);

static_assert(std::atomic_ref<uint64_t>::is_always_lock_free, "lock of atomic would be local to one process");
static_assert(std::atomic_ref<uint32_t>::is_always_lock_free, "lock of atomic would be local to one process");
static_assert(offsetof(ControlBlock, producer) % std::atomic_ref<uint64_t>::required_alignment == 0);
static_assert(offsetof(ControlBlock, consumer) % std::atomic_ref<uint64_t>::required_alignment == 0);
static_assert(offsetof(ProducerLine, producer_state) % std::atomic_ref<uint32_t>::required_alignment == 0);
static_assert(offsetof(ProducerLine, producer_waiting) % std::atomic_ref<uint32_t>::required_alignment == 0);
static_assert(offsetof(ConsumerLine, consumer_state) % std::atomic_ref<uint32_t>::required_alignment == 0);
static_assert(offsetof(ConsumerLine, consumer_waiting) % std::atomic_ref<uint32_t>::required_alignment == 0);
static_assert(offsetof(ConsumerLine, consumer_heartbeat_ms) % std::atomic_ref<uint64_t>::required_alignment == 0);

constexpr uint64_t padded(uint64_t bytes) {
  return (bytes + kPayloadAlignment - 1) / kPayloadAlignment * kPayloadAlignment;
}

constexpr uint64_t chunkBytes(uint64_t payload_bytes) { return sizeof(ChunkRecord) + padded(payload_bytes); }

inline constexpr uint64_t kSlotFixedBytes = sizeof(SlotHeader) + uint64_t{kMaxChunksPerSlot} * sizeof(ChunkRecord);

constexpr uint64_t chunkAreaBytes(uint64_t slot_payload_bytes) {
  return uint64_t{kMaxChunksPerSlot} * sizeof(ChunkRecord) + padded(slot_payload_bytes);
}

constexpr uint64_t slotStride(uint64_t slot_payload_bytes) { return kSlotFixedBytes + padded(slot_payload_bytes); }

constexpr uint64_t slotOffset(uint64_t slot_payload_bytes, uint64_t slot) {
  return sizeof(ControlBlock) + slot * slotStride(slot_payload_bytes);
}

constexpr uint64_t chunkAreaOffset(uint64_t slot_payload_bytes, uint64_t slot) {
  return slotOffset(slot_payload_bytes, slot) + sizeof(SlotHeader);
}

constexpr uint64_t firstPayloadOffset(uint64_t slot_payload_bytes, uint64_t slot) {
  return chunkAreaOffset(slot_payload_bytes, slot) + sizeof(ChunkRecord);
}

static_assert(kSlotFixedBytes == 64 + 256 * 64);
static_assert(chunkBytes(0) == 64);
static_assert(chunkBytes(1) == 128);
static_assert(chunkBytes(64) == 128);
static_assert(chunkBytes(65) == 192);
static_assert(slotStride(64) == kSlotFixedBytes + 64);
static_assert(slotStride(65) == kSlotFixedBytes + 128);
static_assert(chunkAreaBytes(100) == slotStride(100) - sizeof(SlotHeader));
static_assert(firstPayloadOffset(100, 0) % kPayloadAlignment == 0);
static_assert(firstPayloadOffset(100, 3) % kPayloadAlignment == 0);

}

struct ChunkHeader {
  uint64_t first_sample_index = 0;
  uint64_t num_samples = 0;
  uint32_t num_channels = 0;
  uint32_t encoding = 0;
  uint64_t sample_rate_milli_hz = 0;
  uint64_t capture_id = 0;
  uint64_t payload_bytes = 0;

  bool operator==(const ChunkHeader&) const = default;
};

}
