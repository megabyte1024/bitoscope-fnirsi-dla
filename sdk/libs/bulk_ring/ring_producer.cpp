/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_producer.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>

#include "numbers_as_text.h"
#include "ring_text.h"
#include "ring_words.h"

namespace bitoscope::bulk_ring {

using display_text::withThousands;

std::expected<RingProducer, std::string> RingProducer::open(std::string_view name, Timing timing) {
  return AttachedRing::open(name, std::move(timing)).transform([](AttachedRing&& ring) {
    return RingProducer(std::move(ring));
  });
}

AcquireError RingProducer::finishedError() const {
  const bool failed =
      loadRelaxed(control().producer.producer_state) == static_cast<uint32_t>(ProducerState::Failed);
  return AcquireError{AcquireErrorKind::ProducerFinished,
                      failed ? std::format("producer has already recorded failure on ring {}", inQuotes(name()))
                             : std::format("producer has already ended stream on ring {}", inQuotes(name()))};
}

bool RingProducer::fits(uint64_t max_bytes) const {
  return filling_.chunks < layout::kMaxChunksPerSlot &&
         filling_.payload_bytes + layout::padded(max_bytes) <= layout::padded(slotPayloadBytes());
}

std::expected<std::span<uint8_t>, AcquireError> RingProducer::tryAcquire(uint64_t max_bytes) {
  if (max_bytes > slotPayloadBytes()) {
    return std::unexpected(AcquireError{
        AcquireErrorKind::TooLarge, std::format("chunk of {} bytes does not fit ring {}'s slots of {} bytes; chunk "
                                                "never spans two slots", withThousands(max_bytes), inQuotes(name()),
                                                withThousands(slotPayloadBytes()))});
  }
  layout::ControlBlock& c = control();
  if (loadRelaxed(c.producer.producer_state) != static_cast<uint32_t>(ProducerState::Attached)) {
    return std::unexpected(finishedError());
  }
  if (consumerState() == ConsumerState::Closed) {
    return std::unexpected(
        AcquireError{AcquireErrorKind::ConsumerClosed, std::format("consumer has closed ring {}", inQuotes(name()))});
  }
  filling_.held = false;
  if (filling_.open && !fits(max_bytes)) {
    commitSlot();
  }
  const uint64_t produced = loadRelaxed(c.producer.produced);
  if (!filling_.open) {
    const uint64_t consumed = loadAcquire(c.consumer.consumed);
    if (consumed > produced) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::ConsumerInvalid,
          std::format("consumer of ring {} broke ring: its count {} is ahead of producer's {}", inQuotes(name()),
                      consumed, produced)});
    }
    if (consumed < filling_.seen_consumed) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::ConsumerInvalid,
          std::format("consumer of ring {} broke ring: its count moved back from {} to {}", inQuotes(name()),
                      filling_.seen_consumed, consumed)});
    }
    filling_.seen_consumed = consumed;
    if (produced - consumed >= slotCount()) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::Full, std::format("ring {} is full: all {} slots hold chunks consumer has not released",
                                              inQuotes(name()), withThousands(slotCount()))});
    }
    filling_.open = true;
    filling_.chunks = 0;
    filling_.payload_bytes = 0;
  }
  filling_.held = true;
  filling_.reserved_bytes = max_bytes;
  const uint64_t at = uint64_t{filling_.chunks} * sizeof(layout::ChunkRecord) + filling_.payload_bytes;
  return std::span<uint8_t>(chunkArea(produced) + at + sizeof(layout::ChunkRecord), static_cast<size_t>(max_bytes));
}

std::expected<std::span<uint8_t>, AcquireError> RingProducer::acquire(uint64_t max_bytes, uint64_t deadline_ms) {
  Backoff backoff;
  for (;;) {
    auto slot = tryAcquire(max_bytes);
    if (slot || slot.error().kind != AcquireErrorKind::Full) {
      return slot;
    }
    const uint64_t now = nowMs();
    const uint64_t beat = consumerHeartbeatMs();
    if (now > beat && now - beat > staleAfterMs()) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::ConsumerStale, std::format("consumer of ring {} last showed heartbeat {} ms ago (limit is "
                                                       "{} ms)", inQuotes(name()), now - beat,
                                                       withThousands(staleAfterMs()))});
    }
    if (now >= deadline_ms) {
      return std::unexpected(AcquireError{AcquireErrorKind::Timeout,
                                          std::format("ring {} stayed full until deadline", inQuotes(name()))});
    }
    if (!backoff.spin()) {
      blockUntilRoom((std::min)(deadline_ms - now, kMaxWakeWaitMs));
    }
  }
}

void RingProducer::blockUntilRoom(uint64_t timeout_ms) {
  layout::ControlBlock& c = control();
  const auto full = [&] {
    return loadRelaxed(c.producer.produced) - loadSeqCst(c.consumer.consumed) >= slotCount() &&
           loadSeqCst(c.consumer.consumer_state) == static_cast<uint32_t>(ConsumerState::Reading);
  };
  waitWhile(full, c.producer.producer_waiting, producerWake(), timeout_ms, waits_);
}

std::expected<void, std::string> RingProducer::commit(const ChunkHeader& header) {
  if (!filling_.held) {
    return std::unexpected(std::format("commit on ring {} without room from tryAcquire() or acquire()",
                                       inQuotes(name())));
  }
  if (header.payload_bytes > filling_.reserved_bytes) {
    return std::unexpected(std::format("chunk of {} bytes is committed on ring {}, but only {} bytes were reserved "
                                       "for it", withThousands(header.payload_bytes), inQuotes(name()),
                                       withThousands(filling_.reserved_bytes)));
  }
  layout::ControlBlock& c = control();
  const uint64_t produced = loadRelaxed(c.producer.produced);
  const uint64_t at = uint64_t{filling_.chunks} * sizeof(layout::ChunkRecord) + filling_.payload_bytes;
  layout::ChunkRecord& record = *reinterpret_cast<layout::ChunkRecord*>(chunkArea(produced) + at);
  std::memset(&record, 0, sizeof(record));
  record.first_sample_index = header.first_sample_index;
  record.num_samples = header.num_samples;
  record.num_channels = header.num_channels;
  record.encoding = header.encoding;
  record.sample_rate_milli_hz = header.sample_rate_milli_hz;
  record.capture_id = header.capture_id;
  record.payload_bytes = header.payload_bytes;
  filling_.chunks += 1;
  filling_.payload_bytes += layout::padded(header.payload_bytes);
  layout::SlotHeader& slot = slotHeader(produced);
  slot.chunk_count = filling_.chunks;
  slot.used_bytes = at + layout::chunkBytes(header.payload_bytes);
  filling_.held = false;
  const uint64_t now = nowMs();
  if (filling_.chunks == 1) {
    filling_.first_ms = now;
  }
  const bool idle_before = !filling_.committed_any ||
                           (now >= filling_.last_commit_ms && now - filling_.last_commit_ms >= flushAfterMs());
  filling_.committed_any = true;
  filling_.last_commit_ms = now;
  const bool slot_old = now >= filling_.first_ms && now - filling_.first_ms >= flushAfterMs();
  if (flushAfterMs() == 0 || !fits(filling_.reserved_bytes) || slot_old || idle_before) {
    commitSlot();
  }
  return {};
}

void RingProducer::commitSlot() {
  if (!filling_.open || filling_.chunks == 0) {
    return;
  }
  layout::ControlBlock& c = control();
  const uint64_t produced = loadRelaxed(c.producer.produced);
  storeSeqCst(c.producer.produced, produced + 1);
  filling_.open = false;
  filling_.chunks = 0;
  filling_.payload_bytes = 0;
  wakeConsumer();
}

void RingProducer::flush() {
  if (!filling_.held) {
    commitSlot();
  }
}

bool RingProducer::flushIfDue() {
  if (!filling_.open || filling_.chunks == 0 || filling_.held) {
    return false;
  }
  const uint64_t now = nowMs();
  if (now < filling_.first_ms || now - filling_.first_ms < flushAfterMs()) {
    return false;
  }
  flush();
  return true;
}

std::expected<void, std::string> RingProducer::end() {
  layout::ControlBlock& c = control();
  if (loadRelaxed(c.producer.producer_state) != static_cast<uint32_t>(ProducerState::Attached)) {
    return std::unexpected(finishedError().message);
  }
  filling_.held = false;
  commitSlot();
  storeSeqCst(c.producer.producer_state, static_cast<uint32_t>(ProducerState::Ended));
  wakeConsumer();
  return {};
}

std::expected<void, std::string> RingProducer::markFailed(uint64_t at_sample, uint64_t lost_samples,
                                                      std::string_view reason, FailureKind kind) {
  layout::ControlBlock& c = control();
  if (loadRelaxed(c.producer.producer_state) != static_cast<uint32_t>(ProducerState::Attached)) {
    return std::unexpected(finishedError().message);
  }
  filling_.held = false;
  commitSlot();
  layout::ProducerLine& p = c.producer;
  p.failed_at_sample = at_sample;
  p.lost_samples = lost_samples;
  p.failure_kind = static_cast<uint32_t>(kind);
  size_t length = 0;
  for (size_t i = 0; i < reason.size() && length < kReasonBytes - 1; ++i) {
    const auto ch = static_cast<unsigned char>(reason[i]);
    const bool superscriptTwo = reason.substr(i, 2) == "\xC2\xB2";
    if (superscriptTwo) ++i;
    p.reason[length++] = superscriptTwo ? '2' : ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?';
  }
  std::memset(p.reason + length, 0, kReasonBytes - length);
  storeSeqCst(p.producer_state, static_cast<uint32_t>(ProducerState::Failed));
  wakeConsumer();
  return {};
}

void RingProducer::wakeConsumer() {
  if (loadSeqCst(control().consumer.consumer_waiting) != 0) {
    consumerWake().signal();
  }
}

}
