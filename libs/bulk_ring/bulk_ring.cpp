/*
 * SPDX-License-Identifier: MIT
 */

#include "bulk_ring.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <utility>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#include "numbers_as_text.h"

namespace bitoscope::bulk_ring {

using display_text::withThousands;

namespace {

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

constexpr auto kFailedWaitPause = std::chrono::milliseconds(1);

void spinHint() {
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
  _mm_pause();
#endif
}

class Backoff {
 public:
  bool spin() {
    if (round_ < kSpins) {
      spinHint();
      ++round_;
      return true;
    }
    return false;
  }

 private:
  static constexpr unsigned kSpins = 64;

  unsigned round_ = 0;
};

std::string inQuotes(std::string_view name) { return std::format("\"{}\"", name); }

std::string hex64(uint64_t v) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out = "0x";
  for (int shift = 60; shift >= 0; shift -= 4) {
    out += kDigits[(v >> shift) & 0xFu];
  }
  return out;
}

std::expected<void, std::string> checkName(std::string_view name) {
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

std::expected<uint64_t, std::string> mappingBytesFor(uint64_t slot_count, uint64_t slot_payload_bytes) {
  if (slot_count == 0) {
    return std::unexpected(std::string("ring needs at least 1 slot; slot count is 0"));
  }
  if (slot_payload_bytes == 0) {
    return std::unexpected(std::string("ring's slots need payload size above 0 bytes"));
  }
  constexpr uint64_t kLimit =
      (std::min)(uint64_t{std::numeric_limits<size_t>::max()}, std::numeric_limits<uint64_t>::max());
  const std::string overflow = std::format("{} slots of {} payload bytes do not fit in address space",
                                           withThousands(slot_count), withThousands(slot_payload_bytes));
  if (slot_payload_bytes > kLimit - kPayloadAlignment - layout::kSlotFixedBytes) {
    return std::unexpected(overflow);
  }
  const uint64_t stride = layout::slotStride(slot_payload_bytes);
  if (stride > (kLimit - sizeof(layout::ControlBlock)) / slot_count) {
    return std::unexpected(overflow);
  }
  return sizeof(layout::ControlBlock) + slot_count * stride;
}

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

}

std::string makeRingName() {
  uint64_t random = 0;
  try {
    std::random_device device;
    random = (uint64_t{device()} << 32) ^ uint64_t{device()};
  } catch (...) {
  }
  return makeRingNameFrom(random);
}

std::string makeRingNameFrom(uint64_t random) {
  static std::atomic<uint64_t> counter{0};
  const auto ticks = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  const uint64_t differs_without_random =
      mix64(ticks + 0x9E3779B97F4A7C15ull * (counter.fetch_add(1, std::memory_order_relaxed) + 1));
  return std::format("bts-{}", hex64(random ^ differs_without_random).substr(2));
}

namespace {

std::string wakeDigits(std::string_view ring_name) {
  uint64_t hash = 0xCBF29CE484222325ull;
  for (const char ch : ring_name) {
    hash = (hash ^ static_cast<unsigned char>(ch)) * 0x100000001B3ull;
  }
  return hex64(mix64(hash)).substr(2);
}

}

std::string wakeObjectName(std::string_view ring_name) { return std::format("btw-{}", wakeDigits(ring_name)); }

std::string producerWakeObjectName(std::string_view ring_name) { return std::format("btp-{}", wakeDigits(ring_name)); }

std::expected<BulkRing, std::string> BulkRing::create(std::string_view name, uint32_t slot_count,
                                                      uint64_t slot_payload_bytes, uint64_t capture_id,
                                                      Timing timing, uint32_t flush_after_ms,
                                                      CreatorRole creator_role) {
  if (auto ok = checkName(name); !ok) {
    return std::unexpected(ok.error());
  }
  const auto bytes = mappingBytesFor(slot_count, slot_payload_bytes);
  if (!bytes) {
    return std::unexpected(std::format("cannot create ring {}: {}", inQuotes(name), bytes.error()));
  }
  auto mapping = SharedMapping::create(name, *bytes);
  if (!mapping) {
    return std::unexpected(std::move(mapping.error()));
  }
  auto wake = WakeObject::create(name, wakeObjectName(name));
  if (!wake) {
    return std::unexpected(std::move(wake.error()));
  }
  auto producer_wake = WakeObject::create(name, producerWakeObjectName(name));
  if (!producer_wake) {
    return std::unexpected(std::move(producer_wake.error()));
  }
  BulkRing ring(std::string(name), std::move(*mapping), std::move(*wake), std::move(*producer_wake), creator_role,
                std::move(timing));
  ring.checked_slot_count_ = slot_count;
  ring.checked_slot_payload_bytes_ = slot_payload_bytes;
  ring.capture_id_ = capture_id;
  ring.flush_after_ms_ = flush_after_ms;

  layout::ControlBlock& c = ring.control();
  std::memset(&c, 0, sizeof(c));
  c.info.layout_version = kLayoutVersion;
  c.info.slot_count = slot_count;
  c.info.slot_payload_bytes = slot_payload_bytes;
  c.info.capture_id = capture_id;
  c.info.flush_after_ms = flush_after_ms;
  storeRelease(c.producer.producer_state, static_cast<uint32_t>(ProducerState::Attached));
  storeRelease(c.consumer.consumer_state, static_cast<uint32_t>(ConsumerState::Reading));
  storeRelease(c.consumer.consumer_heartbeat_ms, ring.nowMs());
  storeRelease(c.info.magic, kMagic);
  return ring;
}

std::expected<BulkRing, std::string> BulkRing::open(std::string_view name, Timing timing) {
  if (auto ok = checkName(name); !ok) {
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
                                       "completely created", where, hex64(magic), hex64(kMagic)));
  }
  const uint32_t version = c.info.layout_version;
  if (version != kLayoutVersion) {
    return std::unexpected(std::format("{}layout version {}, but this build reads layout version {}", where, version,
                                       kLayoutVersion));
  }
  const uint32_t slot_count = c.info.slot_count;
  const uint64_t slot_payload_bytes = c.info.slot_payload_bytes;
  const auto needed = mappingBytesFor(slot_count, slot_payload_bytes);
  if (!needed) {
    return std::unexpected(std::format("{}its header is not ring: {}", where, needed.error()));
  }
  if (*needed > mapping->bytes()) {
    return std::unexpected(std::format("{}mapping holds {} bytes, but its header describes {} slots of {} payload "
                                       "bytes, which need {} bytes", where, withThousands(mapping->bytes()),
                                       withThousands(slot_count), withThousands(slot_payload_bytes), *needed));
  }
  auto wake = WakeObject::open(name, wakeObjectName(name));
  if (!wake) {
    return std::unexpected(std::move(wake.error()));
  }
  auto producer_wake = WakeObject::open(name, producerWakeObjectName(name));
  if (!producer_wake) {
    return std::unexpected(std::move(producer_wake.error()));
  }
  BulkRing ring(std::string(name), std::move(*mapping), std::move(*wake), std::move(*producer_wake), std::nullopt,
                std::move(timing));
  ring.checked_slot_count_ = slot_count;
  ring.checked_slot_payload_bytes_ = slot_payload_bytes;
  ring.capture_id_ = c.info.capture_id;
  ring.flush_after_ms_ = c.info.flush_after_ms;
  return ring;
}

BulkRing::BulkRing(std::string name, SharedMapping mapping, WakeObject wake, WakeObject producer_wake,
                   std::optional<CreatorRole> created_as, Timing timing)
    : name_(std::move(name)),
      mapping_(std::move(mapping)),
      wake_(std::move(wake)),
      producer_wake_(std::move(producer_wake)),
      created_as_(created_as),
      timing_(std::move(timing)) {}

BulkRing& BulkRing::operator=(BulkRing&& other) noexcept {
  if (this != &other) {
    std::destroy_at(this);
    std::construct_at(this, std::move(other));
  }
  return *this;
}

BulkRing::~BulkRing() {
  if (mapping_.base() == nullptr || !created_as_) {
    return;
  }
  switch (*created_as_) {
    case CreatorRole::Consumer:
      close();
      break;
    case CreatorRole::Producer:
      abandonProduction();
      break;
  }
  removeNames();
}

void BulkRing::removeNames() noexcept {
  mapping_.removeName();
  wake_.removeName();
  producer_wake_.removeName();
}

void BulkRing::abandonProduction() noexcept {
  if (producerState() != ProducerState::Attached) {
    return;
  }
  filling_.held = false;
  commitSlot();
  try {
    (void)markFailed(endOfLastCommit(), 0, "producer went away without ending stream");
  } catch (...) {
  }
}

uint64_t BulkRing::endOfLastCommit() const {
  const uint64_t produced = loadRelaxed(control().producer.produced);
  if (produced == 0) {
    return 0;
  }
  const uint64_t slot = produced - 1;
  const uint32_t count = (std::min)(slotHeader(slot).chunk_count, layout::kMaxChunksPerSlot);
  const uint64_t area = layout::chunkAreaBytes(checked_slot_payload_bytes_);
  uint64_t offset = 0;
  uint64_t end = 0;
  for (uint32_t i = 0; i < count && offset + sizeof(layout::ChunkRecord) <= area; ++i) {
    const auto& record = *reinterpret_cast<const layout::ChunkRecord*>(chunkArea(slot) + offset);
    end = record.first_sample_index + record.num_samples;
    offset += layout::chunkBytes((std::min)(record.payload_bytes, checked_slot_payload_bytes_));
  }
  return end;
}

layout::ControlBlock& BulkRing::control() const { return *reinterpret_cast<layout::ControlBlock*>(mapping_.base()); }

layout::SlotHeader& BulkRing::slotHeader(uint64_t index) const {
  return *reinterpret_cast<layout::SlotHeader*>(mapping_.base() +
                                                layout::slotOffset(checked_slot_payload_bytes_, index % checked_slot_count_));
}

uint8_t* BulkRing::chunkArea(uint64_t index) const {
  return mapping_.base() + layout::chunkAreaOffset(checked_slot_payload_bytes_, index % checked_slot_count_);
}

uint64_t BulkRing::nowMs() const { return timing_.now_ms ? timing_.now_ms() : steadyNowMs(); }

uint64_t BulkRing::produced() const { return loadAcquire(control().producer.produced); }

uint64_t BulkRing::consumed() const { return loadAcquire(control().consumer.consumed); }

ProducerState BulkRing::producerState() const {
  return static_cast<ProducerState>(loadAcquire(control().producer.producer_state));
}

ConsumerState BulkRing::consumerState() const {
  return static_cast<ConsumerState>(loadAcquire(control().consumer.consumer_state));
}

uint64_t BulkRing::consumerHeartbeatMs() const { return loadAcquire(control().consumer.consumer_heartbeat_ms); }

FailedRecord BulkRing::failedRecord() const {
  layout::ProducerLine& p = control().producer;
  if (loadAcquire(p.producer_state) != static_cast<uint32_t>(ProducerState::Failed)) {
    return {};
  }
  const char* reason = p.reason;
  const char* reason_end = std::find(reason, reason + kReasonBytes, '\0');
  return FailedRecord{p.failed_at_sample, p.lost_samples, std::string(reason, reason_end),
                      static_cast<FailureKind>(p.failure_kind)};
}

AcquireError BulkRing::finishedError() const {
  const bool failed =
      loadRelaxed(control().producer.producer_state) == static_cast<uint32_t>(ProducerState::Failed);
  return AcquireError{AcquireErrorKind::ProducerFinished,
                      failed ? std::format("producer has already recorded failure on ring {}", inQuotes(name_))
                             : std::format("producer has already ended stream on ring {}", inQuotes(name_))};
}

bool BulkRing::fits(uint64_t max_bytes) const {
  return filling_.chunks < layout::kMaxChunksPerSlot &&
         filling_.payload_bytes + layout::padded(max_bytes) <= layout::padded(checked_slot_payload_bytes_);
}

std::expected<std::span<uint8_t>, AcquireError> BulkRing::tryAcquire(uint64_t max_bytes) {
  if (max_bytes > checked_slot_payload_bytes_) {
    return std::unexpected(AcquireError{
        AcquireErrorKind::TooLarge, std::format("chunk of {} bytes does not fit ring {}'s slots of {} bytes; chunk "
                                                "never spans two slots", withThousands(max_bytes), inQuotes(name_),
                                                withThousands(checked_slot_payload_bytes_))});
  }
  layout::ControlBlock& c = control();
  if (loadRelaxed(c.producer.producer_state) != static_cast<uint32_t>(ProducerState::Attached)) {
    return std::unexpected(finishedError());
  }
  if (loadAcquire(c.consumer.consumer_state) == static_cast<uint32_t>(ConsumerState::Closed)) {
    return std::unexpected(
        AcquireError{AcquireErrorKind::ConsumerClosed, std::format("consumer has closed ring {}", inQuotes(name_))});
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
          std::format("consumer of ring {} broke ring: its count {} is ahead of producer's {}", inQuotes(name_),
                      consumed, produced)});
    }
    if (consumed < filling_.seen_consumed) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::ConsumerInvalid,
          std::format("consumer of ring {} broke ring: its count moved back from {} to {}", inQuotes(name_),
                      filling_.seen_consumed, consumed)});
    }
    filling_.seen_consumed = consumed;
    if (produced - consumed >= checked_slot_count_) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::Full, std::format("ring {} is full: all {} slots hold chunks consumer has not released",
                                              inQuotes(name_), withThousands(checked_slot_count_))});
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

std::expected<std::span<uint8_t>, AcquireError> BulkRing::acquire(uint64_t max_bytes, uint64_t deadline_ms) {
  Backoff backoff;
  for (;;) {
    auto slot = tryAcquire(max_bytes);
    if (slot || slot.error().kind != AcquireErrorKind::Full) {
      return slot;
    }
    const uint64_t now = nowMs();
    const uint64_t beat = consumerHeartbeatMs();
    if (now > beat && now - beat > timing_.stale_after_ms) {
      return std::unexpected(AcquireError{
          AcquireErrorKind::ConsumerStale, std::format("consumer of ring {} last showed heartbeat {} ms ago (limit is "
                                                       "{} ms)", inQuotes(name_), now - beat,
                                                       withThousands(timing_.stale_after_ms))});
    }
    if (now >= deadline_ms) {
      return std::unexpected(AcquireError{AcquireErrorKind::Timeout,
                                          std::format("ring {} stayed full until deadline", inQuotes(name_))});
    }
    if (!backoff.spin()) {
      blockUntilRoom((std::min)(deadline_ms - now, kMaxWakeWaitMs));
    }
  }
}

void BulkRing::blockUntilRoom(uint64_t timeout_ms) {
  layout::ControlBlock& c = control();
  storeSeqCst(c.producer.producer_waiting, uint32_t{1});
  const auto full = [&] {
    return loadRelaxed(c.producer.produced) - loadSeqCst(c.consumer.consumed) >= checked_slot_count_ &&
           loadSeqCst(c.consumer.consumer_state) == static_cast<uint32_t>(ConsumerState::Reading);
  };
  if (full()) {
    ++producer_waits_.blocks;
    const WakeObject::Wait woke = producer_wake_.wait(timeout_ms);
    if (woke == WakeObject::Wait::TimedOut) {
      ++producer_waits_.timeouts;
      producer_waits_.lost += full() ? 0 : 1;
    } else if (woke == WakeObject::Wait::Failed) {
      std::this_thread::sleep_for(kFailedWaitPause);
    }
  }
  storeRelease(c.producer.producer_waiting, uint32_t{0});
}

std::expected<void, std::string> BulkRing::commit(const ChunkHeader& header) {
  if (!filling_.held) {
    return std::unexpected(std::format("commit on ring {} without room from tryAcquire() or acquire()",
                                       inQuotes(name_)));
  }
  if (header.payload_bytes > filling_.reserved_bytes) {
    return std::unexpected(std::format("chunk of {} bytes is committed on ring {}, but only {} bytes were reserved "
                                       "for it", withThousands(header.payload_bytes), inQuotes(name_),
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
                           (now >= filling_.last_commit_ms && now - filling_.last_commit_ms >= flush_after_ms_);
  filling_.committed_any = true;
  filling_.last_commit_ms = now;
  const bool slot_old = now >= filling_.first_ms && now - filling_.first_ms >= flush_after_ms_;
  if (flush_after_ms_ == 0 || !fits(filling_.reserved_bytes) || slot_old || idle_before) {
    commitSlot();
  }
  return {};
}

void BulkRing::commitSlot() {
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

void BulkRing::flush() {
  if (!filling_.held) {
    commitSlot();
  }
}

bool BulkRing::flushIfDue() {
  if (!filling_.open || filling_.chunks == 0 || filling_.held) {
    return false;
  }
  const uint64_t now = nowMs();
  if (now < filling_.first_ms || now - filling_.first_ms < flush_after_ms_) {
    return false;
  }
  commitSlot();
  return true;
}

std::expected<void, std::string> BulkRing::end() {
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

std::expected<void, std::string> BulkRing::markFailed(uint64_t at_sample, uint64_t lost_samples,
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
  const size_t length = (std::min)(reason.size(), kReasonBytes - 1);
  for (size_t i = 0; i < length; ++i) {
    const auto ch = static_cast<unsigned char>(reason[i]);
    p.reason[i] = ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?';
  }
  std::memset(p.reason + length, 0, kReasonBytes - length);
  storeSeqCst(p.producer_state, static_cast<uint32_t>(ProducerState::Failed));
  wakeConsumer();
  return {};
}

void BulkRing::wakeConsumer() {
  if (loadSeqCst(control().consumer.consumer_waiting) != 0) {
    wake_.signal();
  }
}

namespace {

struct ProducerSeen {
  uint32_t state;
  uint64_t produced;
};

ProducerSeen stateAndThenAllProducedUpToIt(layout::ControlBlock& c) {
  const uint32_t state = loadAcquire(c.producer.producer_state);
  return {state, loadAcquire(c.producer.produced)};
}

}

Poll BulkRing::peek() {
  layout::ControlBlock& c = control();
  const auto [state, produced] = stateAndThenAllProducedUpToIt(c);
  const uint64_t consumed = loadRelaxed(c.consumer.consumed);

  Poll poll;
  const auto invalid = [&poll, this](std::string what) {
    poll.status = PollStatus::Invalid;
    poll.error = std::format("ring {}: {}", inQuotes(name_), std::move(what));
    return poll;
  };
  if (produced < consumed) {
    return invalid(std::format("producer's count {} is behind consumer's {}", produced, consumed));
  }
  if (produced - consumed > checked_slot_count_) {
    return invalid(std::format("producer's count {} is more than ring's {} slots ahead of consumer's {}", produced,
                               withThousands(checked_slot_count_), consumed));
  }
  const uint64_t reading = consumed + reading_.ahead;
  if (produced != reading) {
    const layout::SlotHeader copy = slotHeader(reading);
    const uint32_t chunk_count = copy.chunk_count;
    const uint64_t used_bytes = copy.used_bytes;
    const std::string which = std::format("slot {}", reading);
    if (chunk_count == 0 || chunk_count > layout::kMaxChunksPerSlot) {
      return invalid(std::format("{} was committed with {} chunks; slot holds 1 to {}", which, chunk_count,
                                 layout::kMaxChunksPerSlot));
    }
    if (used_bytes > layout::chunkAreaBytes(checked_slot_payload_bytes_)) {
      return invalid(std::format("{} says its chunks take {} bytes, but slot holds {}", which,
                                 withThousands(used_bytes),
                                 withThousands(layout::chunkAreaBytes(checked_slot_payload_bytes_))));
    }
    if (reading_.chunks >= chunk_count) {
      return invalid(std::format("{} says it holds {} chunks, but {} of them have been read", which, chunk_count,
                                 reading_.chunks));
    }
    const uint64_t at = reading_.offset;
    if (at + sizeof(layout::ChunkRecord) > used_bytes) {
      return invalid(std::format("chunk {} of {} starts past {} bytes its chunks take", reading_.chunks, which,
                                 withThousands(used_bytes)));
    }
    const layout::ChunkRecord& record = *reinterpret_cast<const layout::ChunkRecord*>(chunkArea(reading) + at);
    const ChunkHeader header{record.first_sample_index, record.num_samples, record.num_channels,
                             record.encoding,           record.sample_rate_milli_hz, record.capture_id,
                             record.payload_bytes};
    if (header.payload_bytes > checked_slot_payload_bytes_) {
      return invalid(std::format("chunk {} of {} claims payload of {} bytes, but chunk carries at most {}",
                                 reading_.chunks, which, withThousands(header.payload_bytes),
                                 withThousands(checked_slot_payload_bytes_)));
    }
    const uint64_t end = at + layout::chunkBytes(header.payload_bytes);
    const bool last = reading_.chunks + 1 == chunk_count;
    if (end > used_bytes || (last && end != used_bytes)) {
      return invalid(std::format("{}'s chunk {} of {} ends at byte {}, but slot says its chunks take {}", which,
                                 reading_.chunks, chunk_count, end, withThousands(used_bytes)));
    }
    poll.status = PollStatus::Chunk;
    poll.chunk.header = header;
    poll.chunk.payload = std::span<const uint8_t>(chunkArea(reading) + at + sizeof(layout::ChunkRecord),
                                                  static_cast<size_t>(header.payload_bytes));
    reading_.peeked = true;
    reading_.peeked_end = end;
    reading_.peeked_last = last;
    return poll;
  }
  switch (static_cast<ProducerState>(state)) {
    case ProducerState::Attached:
      poll.status = PollStatus::Empty;
      return poll;
    case ProducerState::Ended:
      poll.status = PollStatus::Ended;
      return poll;
    case ProducerState::Failed:
      poll.status = PollStatus::Failed;
      return poll;
  }
  return invalid(std::format("producer state {} is not one this build knows", state));
}

Poll BulkRing::wait(uint64_t deadline_ms) {
  Backoff backoff;
  for (;;) {
    Poll poll = peek();
    if (poll.status != PollStatus::Empty) {
      return poll;
    }
    heartbeat();
    const uint64_t now = nowMs();
    if (now >= deadline_ms) {
      return poll;
    }
    if (!backoff.spin()) {
      blockUntilWoken((std::min)(deadline_ms - now, kMaxWakeWaitMs));
    }
  }
}

void BulkRing::blockUntilWoken(uint64_t timeout_ms) {
  layout::ControlBlock& c = control();
  storeSeqCst(c.consumer.consumer_waiting, uint32_t{1});
  const auto idle = [&] {
    return loadSeqCst(c.producer.produced) == loadRelaxed(c.consumer.consumed) + reading_.ahead &&
           loadSeqCst(c.producer.producer_state) == static_cast<uint32_t>(ProducerState::Attached);
  };
  if (idle()) {
    ++consumer_waits_.blocks;
    const WakeObject::Wait woke = wake_.wait(timeout_ms);
    if (woke == WakeObject::Wait::TimedOut) {
      ++consumer_waits_.timeouts;
      consumer_waits_.lost += idle() ? 0 : 1;
    } else if (woke == WakeObject::Wait::Failed) {
      std::this_thread::sleep_for(kFailedWaitPause);
    }
  }
  storeRelease(c.consumer.consumer_waiting, uint32_t{0});
}

std::expected<void, std::string> BulkRing::release() {
  if (!reading_.peeked) {
    return std::unexpected(std::format("release on ring {} without chunk from peek()", inQuotes(name_)));
  }
  reading_.peeked = false;
  reading_.chunks += 1;
  reading_.offset = reading_.peeked_end;
  if (reading_.peeked_last) {
    layout::ControlBlock& c = control();
    const uint64_t consumed = loadRelaxed(c.consumer.consumed);
    reading_.chunks = 0;
    reading_.offset = 0;
    storeSeqCst(c.consumer.consumed, consumed + reading_.ahead + 1);
    reading_.ahead = 0;
    wakeProducer();
  } else if (reading_.ahead != 0) {
    layout::ControlBlock& c = control();
    storeSeqCst(c.consumer.consumed, loadRelaxed(c.consumer.consumed) + reading_.ahead);
    reading_.ahead = 0;
    wakeProducer();
  }
  return {};
}

void BulkRing::wakeProducer() {
  if (loadSeqCst(control().producer.producer_waiting) != 0) {
    producer_wake_.signal();
  }
}

std::expected<void, std::string> BulkRing::advance() {
  if (!reading_.peeked) {
    return std::unexpected(std::format("advance on ring {} without chunk from peek()", inQuotes(name_)));
  }
  reading_.peeked = false;
  reading_.chunks += 1;
  reading_.offset = reading_.peeked_end;
  if (reading_.peeked_last) {
    reading_.chunks = 0;
    reading_.offset = 0;
    reading_.ahead += 1;
  }
  return {};
}

std::expected<void, std::string> BulkRing::releaseSlotsBefore(uint64_t slot) {
  layout::ControlBlock& c = control();
  const uint64_t consumed = loadRelaxed(c.consumer.consumed);
  if (slot <= consumed) {
    return {};
  }
  if (slot - consumed > reading_.ahead) {
    return std::unexpected(std::format("ring {}: cannot hand back slots before slot {}: slot {} and ones before it "
                                       "have not been read past (consumer reads slot {})", inQuotes(name_), slot, slot,
                                       consumed + reading_.ahead));
  }
  reading_.ahead -= slot - consumed;
  storeSeqCst(c.consumer.consumed, slot);
  wakeProducer();
  return {};
}

uint64_t BulkRing::readingSlot() const { return loadRelaxed(control().consumer.consumed) + reading_.ahead; }

void BulkRing::close() {
  storeSeqCst(control().consumer.consumer_state, static_cast<uint32_t>(ConsumerState::Closed));
  wakeProducer();
}

void BulkRing::heartbeat() { storeRelease(control().consumer.consumer_heartbeat_ms, nowMs()); }

}
