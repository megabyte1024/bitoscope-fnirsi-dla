/*
 * SPDX-License-Identifier: MIT
 */

#include "packed_stream.h"

#include <algorithm>
#include <bit>
#include <format>
#include <new>
#include <utility>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#define FNIRSI_PACKED_X86 1
#if defined(__GNUC__) || defined(__clang__)
#define FNIRSI_TARGET_SSSE3 __attribute__((target("ssse3")))
#else
#define FNIRSI_TARGET_SSSE3
#endif
#endif

namespace fnirsi {

namespace {

constexpr uint8_t kRunZero = 0x00;
constexpr uint8_t kRunOne = 0xFF;
constexpr uint8_t kLiteral = 0x01;
constexpr uint8_t kRepeat = 0x02;
constexpr uint32_t kQuietBits = 0xFFFF;
constexpr unsigned kMaskShift = 16;
constexpr uint64_t kSizeBytes = 4;
constexpr uint64_t kTokenGrowth = 24;
constexpr uint64_t kSamplesPerStep = 8;
constexpr uint32_t kBlockWords = 1024;
constexpr size_t kWordBytes = 4;
constexpr uint32_t kFrameMark = 0x5AC0'0000;
constexpr uint32_t kShortFormMark = 0x5AC1'0000;
constexpr uint32_t kLagMark = 0x5AC2'0000;
constexpr uint32_t kLagShortFormMark = 0x5AC3'0000;
constexpr uint32_t kLagRecord = 0x000E'FFFF;
constexpr uint32_t kLagRecordMask = 0xF00F'FFFF;
constexpr unsigned kLagLaneShift = 24;
constexpr unsigned kLagCodeShift = 20;
constexpr uint32_t kFrameCheckMask = 0xFFFF'F800;
constexpr uint32_t kFrameCountMask = 0x0000'07FF;
constexpr uint32_t kMaxBatchRecords = 2 * (kBlockWords - 1);
constexpr uint64_t kMinBatchRecords = 8;
constexpr uint32_t kSampledRecords = 8;
constexpr uint32_t kManyLanes = 4;
constexpr uint64_t kChangeGrowth = 32;
constexpr unsigned kChangeStepShift = 8;
constexpr size_t kBulkLiteralBytes = 16;
constexpr uint64_t kLiteralHoldSteps = 3;
constexpr uint32_t kLastBatchStart = (1u << (32 - kChangeStepShift)) - 1 - kQuietBits;

void putCount(std::vector<uint8_t>& out, uint64_t count) {
  while (count >= 0x80) {
    out.push_back(static_cast<uint8_t>(count | 0x80));
    count >>= 7;
  }
  out.push_back(static_cast<uint8_t>(count));
}

uint8_t* putCount(uint8_t* out, uint64_t count) {
  while (count >= 0x80) {
    *out++ = static_cast<uint8_t>(count | 0x80);
    count >>= 7;
  }
  *out++ = static_cast<uint8_t>(count);
  return out;
}

bool isRunByte(uint8_t value) { return value == kRunZero || value == kRunOne; }

constexpr uint32_t kShortRecord = 1;
constexpr uint32_t kSettles = 2;
constexpr uint32_t kShortQuietBits = 0x7FFF;
uint32_t shortQuiet(uint32_t value) { return (value >> 2) & kShortQuietBits; }
uint32_t shortLane(uint32_t value) { return (value >> 20) & 15; }
uint8_t shortByte(uint32_t value) { return static_cast<uint8_t>(value >> 24); }
uint8_t levelAfter(uint8_t byte) { return (byte & 0x80) != 0 ? kRunOne : kRunZero; }

uint32_t wordAt(const uint8_t* bytes) {
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

uint32_t dataWordsOf(uint32_t mask) { return (static_cast<uint32_t>(std::popcount(mask)) + 3) / 4; }

bool manyLanesChange(std::span<const uint8_t> bytes) {
  uint32_t changes = 0;
  size_t at = 0;
  for (uint32_t records = 0; records < kSampledRecords; ++records) {
    if (bytes.size() - at < kWordBytes) return false;
    const uint32_t mask = wordAt(bytes.data() + at) >> kMaskShift;
    changes += static_cast<uint32_t>(std::popcount(mask));
    at += (size_t{1} + dataWordsOf(mask)) * kWordBytes;
    if (at > bytes.size()) return false;
  }
  return changes >= kManyLanes * kSampledRecords;
}

constexpr uint32_t kRowBlock = 16;
constexpr size_t kLagRowBytes = kRowBlock + kMaxBatchRecords + kRowBlock;

#if FNIRSI_PACKED_X86
FNIRSI_TARGET_SSSE3 inline void repeatPeriod(uint8_t* row, uint32_t from, uint32_t to, __m128i shuffle) {
  if (from >= to) return;
  __m128i window = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + from - kRowBlock));
  for (uint32_t at = from; at < to; at += kRowBlock) {
    window = _mm_shuffle_epi8(window, shuffle);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(row + at), window);
  }
}

FNIRSI_TARGET_SSSE3 bool fillPeriodic(uint8_t* row, uint32_t lag, std::span<const uint32_t> named, uint32_t steps) {
  alignas(16) std::array<uint8_t, kRowBlock> order{};
  for (uint32_t i = 0; i < kRowBlock; ++i) order[i] = static_cast<uint8_t>(kRowBlock - lag + i % lag);
  const __m128i shuffle = _mm_load_si128(reinterpret_cast<const __m128i*>(order.data()));
  const uint8_t* const back = row - lag;
  uint32_t at = 0;
  for (const uint32_t change : named) {
    const uint32_t step = change >> kChangeStepShift;
    repeatPeriod(row, at, step, shuffle);
    const auto value = static_cast<uint8_t>(change);
    if (back[step] == value) return false;
    row[step] = value;
    at = step + 1;
  }
  repeatPeriod(row, at, steps, shuffle);
  return true;
}

uint32_t* listChanges(const uint8_t* row, uint32_t steps, uint32_t* next) {
  for (uint32_t base = 0; base < steps; base += kRowBlock) {
    const __m128i now = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + base));
    const __m128i earlier = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + base - 1));
    uint32_t moved = ~static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(now, earlier))) & 0xFFFFu;
    if (steps - base < kRowBlock) moved &= (1u << (steps - base)) - 1;
    for (; moved != 0; moved &= moved - 1) {
      const uint32_t step = base + static_cast<uint32_t>(std::countr_zero(moved));
      *next++ = step << kChangeStepShift | row[step];
    }
  }
  return next;
}
#else
bool fillPeriodic(uint8_t* row, uint32_t lag, std::span<const uint32_t> named, uint32_t steps) {
  const uint8_t* const back = row - lag;
  uint32_t at = 0;
  for (const uint32_t change : named) {
    const uint32_t step = change >> kChangeStepShift;
    for (; at < step; ++at) row[at] = back[at];
    const auto value = static_cast<uint8_t>(change);
    if (back[step] == value) return false;
    row[step] = value;
    at = step + 1;
  }
  for (; at < steps; ++at) row[at] = back[at];
  return true;
}

uint32_t* listChanges(const uint8_t* row, uint32_t steps, uint32_t* next) {
  const uint8_t* const earlier = row - 1;
  for (uint32_t step = 0; step < steps; ++step) {
    if (row[step] != earlier[step]) *next++ = step << kChangeStepShift | row[step];
  }
  return next;
}
#endif

}

PackedStream::PackedStream(uint32_t lanes, std::vector<uint32_t> kept_lanes, uint64_t max_payload_bytes,
                           uint64_t skip_steps)
    : lanes_(lanes), kept_(std::move(kept_lanes)), max_payload_(max_payload_bytes), skip_left_(skip_steps) {}

std::expected<PackedStream, std::string> PackedStream::create(uint32_t lanes, std::vector<uint32_t> kept_lanes,
                                                             uint64_t max_payload_bytes,
                                                             uint64_t skip_steps) {
  if (lanes == 0 || lanes > kMaxLanes) return std::unexpected(std::format("packed stream of {} lanes", lanes));
  if (kept_lanes.empty()) return std::unexpected(std::string("packed stream keeps no lane"));
  for (const uint32_t lane : kept_lanes) {
    if (lane >= lanes) return std::unexpected(std::format("kept lane {} is not one of {} lanes", lane, lanes));
  }
  if (max_payload_bytes < kSizeBytes * kept_lanes.size() + 2 * kTokenGrowth * kept_lanes.size()) {
    return std::unexpected(std::format("chunk of {} bytes cannot hold {} lanes", max_payload_bytes, kept_lanes.size()));
  }
  try {
    PackedStream stream(lanes, std::move(kept_lanes), max_payload_bytes, skip_steps);
    stream.lane_.resize(lanes);
    stream.changes_.resize(size_t{lanes} * kMaxBatchRecords);
    stream.rows_.resize(size_t{lanes} * kMaxBatchRecords);
    stream.encoded_.resize(size_t{kMaxBatchRecords} * kChangeGrowth);
    stream.literal_bytes_.resize(size_t{kMaxBatchRecords} * (1 + kLiteralHoldSteps));
    stream.lag_rows_.resize(size_t{lanes} * kLagRowBytes);
    for (const uint32_t lane : stream.kept_) stream.kept_mask_ |= 1u << lane;
    return stream;
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::format("no memory for packed stream of {} lanes", lanes));
  }
}

void PackedStream::flushRun(Lane& lane) {
  if (lane.run_steps == 0) return;
  const size_t before = lane.segment.size();
  if (!isRunByte(lane.run_value)) lane.segment.push_back(kRepeat);
  lane.segment.push_back(lane.run_value);
  putCount(lane.segment, lane.run_steps);
  lane.run_steps = 0;
  held_ += lane.segment.size() - before;
}

void PackedStream::flushLiteral(Lane& lane) {
  if (lane.literal.empty()) return;
  const size_t before = lane.segment.size() + lane.literal.size();
  lane.segment.push_back(kLiteral);
  putCount(lane.segment, lane.literal.size());
  lane.segment.insert(lane.segment.end(), lane.literal.begin(), lane.literal.end());
  lane.literal.clear();
  held_ += lane.segment.size() - before;
}

void PackedStream::extend(Lane& lane, uint64_t steps) {
  if (lane.run_steps != 0 && lane.run_value == lane.current) {
    lane.run_steps += steps;
    return;
  }
  if (steps <= kLiteralHoldSteps) {
    flushRun(lane);
    lane.literal.insert(lane.literal.end(), steps, lane.current);
    held_ += steps;
    return;
  }
  flushLiteral(lane);
  flushRun(lane);
  lane.run_value = lane.current;
  lane.run_steps = steps;
}

void PackedStream::literal(Lane& lane, uint8_t value) {
  flushRun(lane);
  lane.literal.push_back(value);
  ++held_;
}

void PackedStream::closeHeld(Lane& lane) {
  if (steps_ > lane.since) extend(lane, steps_ - lane.since);
}

void PackedStream::quiet(uint64_t steps) {
  const uint64_t skipped = (std::min)(steps, skip_left_);
  skip_left_ -= skipped;
  steps -= skipped;
  steps_ += steps;
}

void PackedStream::changed(uint32_t mask, const uint8_t* values) {
  const bool skipping = skip_left_ > 0;
  for (uint32_t moved = mask; moved != 0; moved &= moved - 1) {
    const auto l = static_cast<uint32_t>(std::countr_zero(moved));
    Lane& lane = lane_[l];
    const uint8_t value = *values++;
    if (skipping || ((kept_mask_ >> l) & 1u) == 0) {
      lane.current = value;
      continue;
    }
    closeHeld(lane);
    lane.current = value;
    if (isRunByte(value)) {
      lane.since = steps_;
    } else {
      literal(lane, value);
      lane.since = steps_ + 1;
    }
  }
  if (skipping) {
    --skip_left_;
    return;
  }
  ++steps_;
}

std::optional<uint32_t> PackedStream::repeatedLane(uint32_t mask, const uint8_t* values) const {
  for (uint32_t moved = mask; moved != 0; moved &= moved - 1) {
    const auto l = static_cast<uint32_t>(std::countr_zero(moved));
    if (*values++ == lane_[l].current) return l;
  }
  return std::nullopt;
}

std::string PackedStream::repeatedLaneError(uint32_t lane) const {
  return std::format(
      "packed stream from analyzer inconsistent after {} steps: lane {} named as changed but repeats byte {:#04x}; "
      "data lost or stale, capture not usable",
      steps_, lane, lane_[lane].current);
}

bool PackedStream::hasLanes(uint32_t mask) const { return lanes_ == kMaxLanes || (mask >> lanes_) == 0; }

std::string PackedStream::unknownLanesError(uint32_t mask) const {
  return std::format("packed stream names lanes {:#06x}, but has {} lanes", mask, lanes_);
}

uint64_t PackedStream::heldBytes() const {
  return (kSizeBytes + kTokenGrowth) * kept_.size() + held_;
}

void PackedStream::emitIfNearlyFull(const RunChunkFn& emit) {
  if (heldBytes() + kTokenGrowth * kept_.size() > max_payload_) (void)emitChunk(emit);
}

bool PackedStream::emitChunk(const RunChunkFn& emit) {
  if (steps_ == 0 || over_) return !over_;
  payload_.clear();
  for (const uint32_t l : kept_) {
    closeHeld(lane_[l]);
    lane_[l].since = 0;
    flushRun(lane_[l]);
    flushLiteral(lane_[l]);
    const uint64_t size = lane_[l].segment.size();
    for (unsigned shift = 0; shift < 32; shift += 8) payload_.push_back(static_cast<uint8_t>(size >> shift));
  }
  for (const uint32_t l : kept_) {
    payload_.insert(payload_.end(), lane_[l].segment.begin(), lane_[l].segment.end());
    lane_[l].segment.clear();
  }
  held_ = 0;
  const uint64_t samples = steps_ * kSamplesPerStep;
  steps_ = 0;
  if (!emit(payload_, samples)) over_ = true;
  return !over_;
}

std::expected<void, std::string> PackedStream::framed(uint32_t value, const RunChunkFn& emit) {
  const uint32_t at = block_word_;
  block_word_ = (block_word_ + 1) % kBlockWords;
  if (at == 0) {
    const uint32_t mark = value & kFrameCheckMask;
    const bool known = mark == kFrameMark || mark == kShortFormMark || mark == kLagMark || mark == kLagShortFormMark;
    if (!known || (value & kFrameCountMask) > kBlockWords - 1) {
      return std::unexpected(std::format(
          "packed stream from analyzer lost block framing: block starts with {:#010x}; capture not usable", value));
    }
    const bool short_form = mark == kShortFormMark || mark == kLagShortFormMark;
    const bool lag_mode = mark == kLagMark || mark == kLagShortFormMark;
    if ((short_form_ && *short_form_ != short_form) || (lag_mode_ && *lag_mode_ != lag_mode)) {
      return std::unexpected(std::format(
          "packed stream from analyzer changed form at block starting with {:#010x}; capture not usable", value));
    }
    short_form_ = short_form;
    lag_mode_ = lag_mode;
    block_data_left_ = value & kFrameCountMask;
    return {};
  }
  if (block_data_left_ == 0) {
    if (value != 0) {
      return std::unexpected(std::format(
          "packed stream from analyzer has data {:#010x} in block fill; capture not usable", value));
    }
    return {};
  }
  --block_data_left_;
  return word(value, emit);
}

std::expected<void, std::string> PackedStream::word(uint32_t value, const RunChunkFn& emit) {
  if (data_words_left_ > 0) {
    for (unsigned shift = 0; shift < 32; shift += 8) record_values_[record_size_++] = static_cast<uint8_t>(value >> shift);
    if (--data_words_left_ == 0) {
      if (auto done = stepChanged(mask_, record_values_.data()); !done) return done;
    }
  } else {
    if (lagMode() && (value & kLagRecordMask) == kLagRecord) return setLag(value);
    if (shortForm() && (value & kShortRecord) != 0) {
      if (auto done = shortRecord(value, emit); !done) return done;
      emitIfNearlyFull(emit);
      return {};
    }
    const uint32_t mask = value >> kMaskShift;
    const uint32_t steps = headerQuiet(value);
    if (!hasLanes(mask)) return std::unexpected(unknownLanesError(mask));
    if (steps != 0) {
      if (auto done = quietSteps(steps, emit); !done) return done;
    }
    if (mask != 0) {
      mask_ = mask;
      data_words_left_ = dataWordsOf(mask);
      record_size_ = 0;
    }
  }
  emitIfNearlyFull(emit);
  return {};
}

uint32_t PackedStream::headerQuiet(uint32_t value) const {
  return short_form_.value_or(false) ? (value >> 1) & kShortQuietBits : value & kQuietBits;
}

std::expected<void, std::string> PackedStream::shortRecord(uint32_t value, const RunChunkFn& emit) {
  const uint32_t lane = shortLane(value);
  const uint8_t byte = shortByte(value);
  if (!hasLanes(1u << lane)) return std::unexpected(unknownLanesError(1u << lane));
  if (const uint32_t steps = shortQuiet(value); steps != 0) {
    if (auto done = quietSteps(steps, emit); !done) return done;
  }
  if (auto done = stepChanged(1u << lane, &byte); !done) return done;
  if ((value & kSettles) != 0) {
    const uint8_t level = levelAfter(byte);
    if (auto done = stepChanged(1u << lane, &level); !done) return done;
  }
  return {};
}

std::expected<void, std::string> PackedStream::quietSteps(uint64_t steps, const RunChunkFn& emit) {
  if (lagMode()) {
    while (steps > 0 && lag_still_ < kLagSteps) {
      if (const uint64_t filled = periodicFill(steps); filled != 0) {
        steps -= filled;
      } else {
        if (auto done = lagStep(0, nullptr); !done) return done;
        --steps;
      }
      emitIfNearlyFull(emit);
    }
  }
  if (steps != 0) quiet(steps);
  return {};
}

uint64_t PackedStream::periodicFill(uint64_t steps) {
  if (skip_left_ != 0) return 0;
  const uint64_t reserved = heldBytes() + kTokenGrowth * kept_.size();
  if (reserved >= max_payload_) return 0;
  const uint64_t steps_that_fit = (max_payload_ - reserved) / (kChangeGrowth * kept_.size());
  if (steps_that_fit < kMinBatchRecords) return 0;
  const auto count = static_cast<uint32_t>((std::min)({steps, steps_that_fit, uint64_t{kMaxBatchRecords}}));
  std::optional<uint32_t> last_move;
  for (uint32_t l = 0; l < lanes_; ++l) {
    if (const std::optional<uint32_t> moved = fillLane(l, count)) {
      last_move = (std::max)(last_move.value_or(0), *moved);
    }
  }
  lag_at_ += count;
  steps_ += count;
  const uint64_t still = last_move ? count - 1 - *last_move : uint64_t{lag_still_} + count;
  lag_still_ = static_cast<uint32_t>((std::min)(still, uint64_t{kLagSteps}));
  return count;
}

std::optional<uint32_t> PackedStream::fillLane(uint32_t l, uint32_t count) {
  std::array<uint8_t, kLagSteps>& history = lag_history_[l];
  const uint32_t lag = lag_code_[l] + 1;
  std::array<uint8_t, kLagSteps> pattern{};
  for (uint32_t j = 0; j < lag; ++j) pattern[j] = history[(lag_at_ - lag + j) % kLagSteps];
  for (uint32_t i = count - (std::min)(count, kLagSteps); i < count; ++i) {
    history[(lag_at_ + i) % kLagSteps] = pattern[i % lag];
  }
  Lane& lane = lane_[l];
  const uint8_t before = lane.current;
  std::optional<uint32_t> last_move;
  for (uint32_t i = count - 1; i > 0 && i + lag >= count; --i) {
    if (pattern[i % lag] != pattern[(i - 1) % lag]) {
      last_move = i;
      break;
    }
  }
  if (!last_move && pattern[0] != before) last_move = 0;
  if (!last_move) return std::nullopt;
  if (((kept_mask_ >> l) & 1u) != 0) {
    encodePeriodic(lane, pattern, lag, count, changes_.data() + size_t{l} * kMaxBatchRecords);
  }
  lane.current = pattern[(count - 1) % lag];
  return last_move;
}

void PackedStream::encodePeriodic(Lane& lane, const std::array<uint8_t, kLagSteps>& pattern, uint32_t lag,
                                  uint32_t count, uint32_t* changes) {
  constexpr uint32_t kSettlingPeriods = 2;
  uint8_t current = lane.current;
  uint32_t at = 0;
  const auto encodeSteps = [&](uint32_t end) {
    uint32_t* next = changes;
    for (; at < end; ++at) {
      const uint8_t byte = pattern[at % lag];
      if (byte != current) {
        *next++ = at << kChangeStepShift | byte;
        current = byte;
      }
    }
    if (next != changes) encodeChanges(lane, std::span(changes, next));
  };
  if (count < (kSettlingPeriods + 2) * lag) {
    encodeSteps(count);
    return;
  }
  encodeSteps(kSettlingPeriods * lag);
  const size_t segment_before = lane.segment.size();
  const size_t literal_before = lane.literal.size();
  const uint8_t run_value = lane.run_value;
  const uint64_t run_steps = lane.run_steps;
  const uint64_t since = lane.since;
  encodeSteps((kSettlingPeriods + 1) * lag);
  const bool repeats = lane.run_value == run_value && lane.run_steps == run_steps && lane.since == since + lag;
  const size_t segment_bytes = lane.segment.size() - segment_before;
  const size_t literal_bytes = lane.literal.size() - literal_before;
  const uint32_t periods = (count - at) / lag;
  const auto repeat = [periods](std::vector<uint8_t>& bytes, size_t from, size_t size) {
    const size_t total = size * periods;
    bytes.resize(bytes.size() + total);
    for (size_t done = 0; done < total;) {
      const size_t chunk = (std::min)(size + done, total - done);
      std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(from), chunk,
                  bytes.begin() + static_cast<std::ptrdiff_t>(from + size + done));
      done += chunk;
    }
  };
  if (repeats && segment_bytes != 0 && literal_bytes == 0) {
    repeat(lane.segment, segment_before, segment_bytes);
    held_ += segment_bytes * periods;
  } else if (repeats && segment_bytes == 0 && literal_bytes != 0) {
    repeat(lane.literal, literal_before, literal_bytes);
    held_ += literal_bytes * periods;
  } else {
    encodeSteps(count);
    return;
  }
  lane.since += uint64_t{periods} * lag;
  at += periods * lag;
  encodeSteps(count);
}

std::expected<void, std::string> PackedStream::stepChanged(uint32_t mask, const uint8_t* values) {
  if (lagMode()) return lagStep(mask, values);
  if (const auto lane = repeatedLane(mask, values)) return std::unexpected(repeatedLaneError(*lane));
  changed(mask, values);
  return {};
}

std::expected<void, std::string> PackedStream::lagStep(uint32_t mask, const uint8_t* values) {
  std::array<uint8_t, kMaxLanes> moved_values{};
  uint32_t moved = 0;
  size_t moved_count = 0;
  for (uint32_t l = 0; l < lanes_; ++l) {
    std::array<uint8_t, kLagSteps>& history = lag_history_[l];
    const uint8_t reference = history[(lag_at_ - 1 - lag_code_[l]) % kLagSteps];
    uint8_t byte = reference;
    if (((mask >> l) & 1u) != 0) {
      byte = *values++;
      if (byte == reference) {
        return std::unexpected(std::format(
            "packed stream from analyzer inconsistent after {} steps: lane {} named as changed but repeats byte {:#04x} "
            "from {} steps back; data lost or stale, capture not usable",
            steps_, l, reference, lag_code_[l] + 1));
      }
    }
    history[lag_at_ % kLagSteps] = byte;
    if (byte != lane_[l].current) {
      moved |= 1u << l;
      moved_values[moved_count++] = byte;
    }
  }
  ++lag_at_;
  lag_still_ = moved != 0 ? 0 : (std::min)(lag_still_ + 1, kLagSteps);
  changed(moved, moved_values.data());
  return {};
}

std::expected<void, std::string> PackedStream::setLag(uint32_t record) {
  const uint32_t lane = record >> kLagLaneShift & (kMaxLanes - 1);
  if (lane >= lanes_) {
    return std::unexpected(std::format("packed stream sets lag of lane {}, but has {} lanes", lane, lanes_));
  }
  lag_code_[lane] = record >> kLagCodeShift & (kLagSteps - 1);
  return {};
}

void PackedStream::encodeChanges(Lane& lane, std::span<const uint32_t> changes) {
  const size_t held_before = lane.segment.size() + lane.literal.size();
  uint8_t* out = encoded_.data();
  uint8_t* const literals = literal_bytes_.data();
  size_t literal_count = 0;
  uint8_t current = lane.current;
  uint8_t run_value = lane.run_value;
  uint64_t run_steps = lane.run_steps;
  uint64_t since = lane.since;
  const auto endRun = [&] {
    if (run_steps == 0) return;
    if (!isRunByte(run_value)) *out++ = kRepeat;
    *out++ = run_value;
    out = putCount(out, run_steps);
    run_steps = 0;
  };
  const auto endLiteral = [&] {
    if (!lane.literal.empty()) {
      lane.literal.insert(lane.literal.end(), literals, literals + literal_count);
      lane.segment.push_back(kLiteral);
      putCount(lane.segment, lane.literal.size());
      lane.segment.insert(lane.segment.end(), lane.literal.begin(), lane.literal.end());
      lane.literal.clear();
    } else if (literal_count != 0) {
      *out++ = kLiteral;
      out = putCount(out, literal_count);
      out = std::copy_n(literals, literal_count, out);
    }
    literal_count = 0;
  };
  for (const uint32_t change : changes) {
    const uint64_t step = steps_ + (change >> kChangeStepShift);
    const auto value = static_cast<uint8_t>(change);
    if (step > since) {
      if (run_steps != 0 && run_value == current) {
        run_steps += step - since;
      } else if (step - since <= kLiteralHoldSteps) {
        endRun();
        for (uint64_t held = since; held < step; ++held) literals[literal_count++] = current;
      } else {
        endLiteral();
        endRun();
        run_value = current;
        run_steps = step - since;
      }
    }
    current = value;
    if (isRunByte(value)) {
      since = step;
    } else {
      endRun();
      literals[literal_count++] = value;
      since = step + 1;
    }
  }
  lane.segment.insert(lane.segment.end(), encoded_.data(), out);
  lane.literal.insert(lane.literal.end(), literals, literals + literal_count);
  lane.current = current;
  lane.run_value = run_value;
  lane.run_steps = run_steps;
  lane.since = since;
  held_ += lane.segment.size() + lane.literal.size() - held_before;
}

void PackedStream::encodeConsecutive(Lane& lane, const uint8_t* values, size_t count) {
  const size_t held_before = lane.segment.size() + lane.literal.size();
  uint8_t* out = encoded_.data();
  uint8_t* const literals = literal_bytes_.data();
  size_t literal_count = 0;
  uint8_t current = lane.current;
  uint8_t run_value = lane.run_value;
  uint64_t run_steps = lane.run_steps;
  uint64_t since = lane.since;
  const auto endRun = [&] {
    if (run_steps == 0) return;
    if (!isRunByte(run_value)) *out++ = kRepeat;
    *out++ = run_value;
    out = putCount(out, run_steps);
    run_steps = 0;
  };
  const auto endLiteral = [&] {
    if (!lane.literal.empty()) {
      lane.literal.insert(lane.literal.end(), literals, literals + literal_count);
      lane.segment.push_back(kLiteral);
      putCount(lane.segment, lane.literal.size());
      lane.segment.insert(lane.segment.end(), lane.literal.begin(), lane.literal.end());
      lane.literal.clear();
    } else if (literal_count != 0) {
      *out++ = kLiteral;
      out = putCount(out, literal_count);
      out = std::copy_n(literals, literal_count, out);
    }
    literal_count = 0;
  };
  size_t at = 0;
  while (at < count) {
    const uint64_t step = steps_ + at;
    if (step > since) {
      if (run_steps != 0 && run_value == current) {
        run_steps += step - since;
      } else if (step - since == 1) {
        endRun();
        literals[literal_count++] = current;
      } else {
        endLiteral();
        endRun();
        run_value = current;
        run_steps = step - since;
      }
    }
    current = values[at];
    if (isRunByte(current)) {
      since = step;
      ++at;
      continue;
    }
    endRun();
    size_t end = at + 1;
    while (end < count && !isRunByte(values[end])) ++end;
    if (end - at < kBulkLiteralBytes) {
      while (at < end) literals[literal_count++] = values[at++];
    } else {
      std::copy_n(values + at, end - at, literals + literal_count);
      literal_count += end - at;
      at = end;
    }
    current = values[at - 1];
    since = steps_ + at;
  }
  lane.segment.insert(lane.segment.end(), encoded_.data(), out);
  lane.literal.insert(lane.literal.end(), literals, literals + literal_count);
  lane.current = current;
  lane.run_value = run_value;
  lane.run_steps = run_steps;
  lane.since = since;
  held_ += lane.segment.size() + lane.literal.size() - held_before;
}

std::optional<size_t> PackedStream::uniformBatch(std::span<const uint8_t> bytes, uint32_t max_records) {
  if (bytes.size() < kWordBytes) return std::nullopt;
  const uint32_t header = wordAt(bytes.data());
  const uint32_t mask = header >> kMaskShift;
  if (headerQuiet(header) != 0 || static_cast<uint32_t>(std::popcount(mask)) < kManyLanes || !hasLanes(mask)) {
    return std::nullopt;
  }
  const size_t record_bytes = (size_t{1} + dataWordsOf(mask)) * kWordBytes;
  uint32_t records = 0;
  for (size_t used = 0; records + 1 < max_records && used < bytes.size() && records <= kLastBatchStart;
       used += record_bytes, ++records) {
    if (wordAt(bytes.data() + used) != header) return std::nullopt;
    if (record_bytes > bytes.size() - used) break;
  }
  size_t count = records;
  const uint8_t* const first_value = bytes.data() + kWordBytes;
  uint32_t row = 0;
  for (uint32_t moved = mask; moved != 0; moved &= moved - 1, ++row) {
    const auto l = static_cast<uint32_t>(std::countr_zero(moved));
    uint8_t* const out = rows_.data() + size_t{row} * kMaxBatchRecords;
    const uint8_t* in = first_value + row;
    uint8_t previous = lane_[l].current;
    for (size_t r = 0; r < count; ++r, in += record_bytes) {
      if (*in == previous) {
        count = r;
        break;
      }
      out[r] = previous = *in;
    }
  }
  if (count < kMinBatchRecords) return std::nullopt;
  row = 0;
  for (uint32_t moved = mask; moved != 0; moved &= moved - 1, ++row) {
    const auto l = static_cast<uint32_t>(std::countr_zero(moved));
    const uint8_t* const values = rows_.data() + size_t{row} * kMaxBatchRecords;
    if (((kept_mask_ >> l) & 1u) != 0) {
      encodeConsecutive(lane_[l], values, count);
    } else {
      lane_[l].current = values[count - 1];
    }
  }
  steps_ += count;
  return count * record_bytes;
}

size_t PackedStream::recordsByLane(std::span<const uint8_t> bytes) {
  if (skip_left_ != 0) return 0;
  const uint64_t reserved = heldBytes() + kTokenGrowth * kept_.size();
  if (reserved >= max_payload_) return 0;
  const uint64_t records_that_fit = (max_payload_ - reserved) / (kChangeGrowth * kept_.size());
  if (records_that_fit < kMinBatchRecords) return 0;
  const auto max_records = static_cast<uint32_t>((std::min)(records_that_fit, uint64_t{kMaxBatchRecords}));
  if (!short_form_.value_or(false)) {
    if (const std::optional<size_t> used = uniformBatch(bytes, max_records)) return *used;
  }
  std::array<uint8_t, kMaxLanes> current{};
  std::array<uint32_t*, kMaxLanes> next{};
  for (uint32_t l = 0; l < lanes_; ++l) {
    current[l] = lane_[l].current;
    next[l] = changes_.data() + size_t{l} * kMaxBatchRecords;
  }
  const auto repeats = [&current](uint32_t mask, const uint8_t* values) {
    for (uint32_t moved = mask; moved != 0; moved &= moved - 1) {
      if (*values++ == current[static_cast<size_t>(std::countr_zero(moved))]) return true;
    }
    return false;
  };
  size_t used = 0;
  uint32_t step = 0;
  const bool short_form = short_form_.value_or(false);
  for (uint32_t records = 0; records + 1 < max_records && used < bytes.size() && step <= kLastBatchStart; ++records) {
    const uint8_t* record = bytes.data() + used;
    const uint32_t header = wordAt(record);
    if (short_form && (header & kShortRecord) != 0) {
      const uint32_t l = shortLane(header);
      const uint8_t byte = shortByte(header);
      const uint8_t level = levelAfter(byte);
      const bool settles = (header & kSettles) != 0;
      if (l >= lanes_ || byte == current[l] || (settles && level == byte)) break;
      step += shortQuiet(header);
      *next[l]++ = step << kChangeStepShift | byte;
      ++step;
      current[l] = byte;
      if (settles) {
        *next[l]++ = step << kChangeStepShift | level;
        ++step;
        current[l] = level;
        ++records;
      }
      used += kWordBytes;
      continue;
    }
    const uint32_t mask = header >> kMaskShift;
    const size_t record_bytes = (size_t{1} + dataWordsOf(mask)) * kWordBytes;
    const uint8_t* values = record + kWordBytes;
    if (record_bytes > bytes.size() - used || !hasLanes(mask) || repeats(mask, values)) break;
    step += headerQuiet(header);
    for (uint32_t moved = mask; moved != 0; moved &= moved - 1) {
      const auto l = static_cast<size_t>(std::countr_zero(moved));
      const uint8_t value = *values++;
      current[l] = value;
      *next[l]++ = step << kChangeStepShift | value;
    }
    if (mask != 0) ++step;
    used += record_bytes;
  }
  for (const uint32_t l : kept_) {
    const uint32_t* first = changes_.data() + size_t{l} * kMaxBatchRecords;
    if (next[l] != first) encodeChanges(lane_[l], std::span(first, next[l]));
  }
  for (uint32_t l = 0; l < lanes_; ++l) lane_[l].current = current[l];
  steps_ += step;
  return used;
}

uint8_t* PackedStream::lagRow(uint32_t l) {
  static_assert(kRowBlock == kLagSteps);
  return lag_rows_.data() + size_t{l} * kLagRowBytes + kRowBlock;
}

bool PackedStream::fillLagRow(uint32_t l, std::span<const uint32_t> named, uint32_t steps) {
  uint8_t* const row = lagRow(l);
  for (uint32_t j = 0; j < kLagSteps; ++j) *(row - kLagSteps + j) = lag_history_[l][(lag_at_ + j) % kLagSteps];
  return fillPeriodic(row, lag_code_[l] + 1, named, steps);
}

bool PackedStream::lagOneNamesOnlyChanges(uint32_t l, std::span<const uint32_t> named) const {
  uint8_t before = lag_history_[l][(lag_at_ - 1) % kLagSteps];
  for (const uint32_t change : named) {
    const auto value = static_cast<uint8_t>(change);
    if (value == before) return false;
    before = value;
  }
  return true;
}

uint32_t PackedStream::encodeLagOneLane(uint32_t l, std::span<const uint32_t> named, uint32_t steps) {
  std::array<uint8_t, kLagSteps>& history = lag_history_[l];
  uint8_t value = history[(lag_at_ - 1) % kLagSteps];
  size_t next = 0;
  const uint32_t first = steps > kLagSteps ? steps - kLagSteps : 0;
  for (uint32_t step = first; step < steps; ++step) {
    while (next < named.size() && (named[next] >> kChangeStepShift) <= step) value = static_cast<uint8_t>(named[next++]);
    history[(lag_at_ + step) % kLagSteps] = value;
  }
  Lane& lane = lane_[l];
  if (((kept_mask_ >> l) & 1u) != 0) encodeChanges(lane, named);
  lane.current = static_cast<uint8_t>(named.back());
  return named.back() >> kChangeStepShift;
}

std::optional<uint32_t> PackedStream::encodeLagRow(uint32_t l, uint32_t steps) {
  const uint8_t* const row = lagRow(l);
  Lane& lane = lane_[l];
  uint32_t* const first = changes_.data() + size_t{l} * kMaxBatchRecords;
  uint32_t* const next = listChanges(row, steps, first);
  for (uint32_t j = 0; j < kLagSteps; ++j) lag_history_[l][(lag_at_ + steps + j) % kLagSteps] = *(row + steps - kLagSteps + j);
  if (next == first) return std::nullopt;
  if (((kept_mask_ >> l) & 1u) != 0) encodeChanges(lane, std::span<const uint32_t>(first, next));
  lane.current = static_cast<uint8_t>(next[-1]);
  return next[-1] >> kChangeStepShift;
}

size_t PackedStream::lagRecordsByLane(std::span<const uint8_t> bytes) {
  if (skip_left_ != 0) return 0;
  const uint64_t reserved = heldBytes() + kTokenGrowth * kept_.size();
  if (reserved >= max_payload_) return 0;
  const uint64_t steps_that_fit = (max_payload_ - reserved) / (kChangeGrowth * kept_.size());
  if (steps_that_fit < kMinBatchRecords) return 0;
  const auto max_steps = static_cast<uint32_t>((std::min)(steps_that_fit, uint64_t{kMaxBatchRecords}));
  std::array<uint32_t*, kMaxLanes> next{};
  for (uint32_t l = 0; l < lanes_; ++l) next[l] = changes_.data() + size_t{l} * kMaxBatchRecords;
  const bool short_form = shortForm();
  size_t used = 0;
  uint32_t steps = 0;
  while (bytes.size() - used >= kWordBytes) {
    const uint8_t* const record = bytes.data() + used;
    const uint32_t header = wordAt(record);
    if ((header & kLagRecordMask) == kLagRecord) break;
    if (short_form && (header & kShortRecord) != 0) {
      const uint32_t l = shortLane(header);
      const bool settles = (header & kSettles) != 0;
      const uint32_t quiet = shortQuiet(header);
      if (l >= lanes_ || steps + quiet + 1 + (settles ? 1 : 0) > max_steps) break;
      steps += quiet;
      const uint8_t byte = shortByte(header);
      *next[l]++ = steps++ << kChangeStepShift | byte;
      if (settles) *next[l]++ = steps++ << kChangeStepShift | levelAfter(byte);
      used += kWordBytes;
      continue;
    }
    const uint32_t mask = header >> kMaskShift;
    const size_t record_bytes = (size_t{1} + dataWordsOf(mask)) * kWordBytes;
    if (record_bytes > bytes.size() - used || !hasLanes(mask)) break;
    const uint32_t quiet = headerQuiet(header);
    if (steps + quiet + (mask != 0 ? 1 : 0) > max_steps) break;
    steps += quiet;
    const uint8_t* values = record + kWordBytes;
    for (uint32_t moved = mask; moved != 0; moved &= moved - 1) {
      *next[static_cast<size_t>(std::countr_zero(moved))]++ = steps << kChangeStepShift | *values++;
    }
    if (mask != 0) ++steps;
    used += record_bytes;
  }
  if (steps == 0) return 0;
  for (uint32_t l = 0; l < lanes_; ++l) {
    const uint32_t* const first = changes_.data() + size_t{l} * kMaxBatchRecords;
    if (next[l] == first) continue;
    const std::span<const uint32_t> named(first, next[l]);
    if (lag_code_[l] == 0 ? !lagOneNamesOnlyChanges(l, named) : !fillLagRow(l, named, steps)) return 0;
  }
  std::optional<uint32_t> last_move;
  for (uint32_t l = 0; l < lanes_; ++l) {
    const uint32_t* const first = changes_.data() + size_t{l} * kMaxBatchRecords;
    std::optional<uint32_t> moved;
    if (next[l] == first) {
      moved = fillLane(l, steps);
    } else if (lag_code_[l] == 0) {
      moved = encodeLagOneLane(l, std::span<const uint32_t>(first, next[l]), steps);
    } else {
      moved = encodeLagRow(l, steps);
    }
    if (moved) {
      last_move = (std::max)(last_move.value_or(0), *moved);
    }
  }
  lag_at_ += steps;
  steps_ += steps;
  const uint64_t still = last_move ? steps - 1 - *last_move : uint64_t{lag_still_} + steps;
  lag_still_ = static_cast<uint32_t>((std::min)(still, uint64_t{kLagSteps}));
  return used;
}

std::expected<size_t, std::string> PackedStream::wholeRecords(std::span<const uint8_t> bytes, const RunChunkFn& emit) {
  const bool byLane = !lagMode() && (shortForm() || manyLanesChange(bytes));
  size_t used = 0;
  while (used < bytes.size() && !over_) {
    if (lagMode()) {
      if (const size_t batch = lagRecordsByLane(bytes.subspan(used)); batch != 0) {
        used += batch;
        continue;
      }
    }
    if (byLane) {
      if (const size_t batch = recordsByLane(bytes.subspan(used)); batch != 0) {
        used += batch;
        continue;
      }
    }
    const uint8_t* record = bytes.data() + used;
    const uint32_t value = wordAt(record);
    if (lagMode() && (value & kLagRecordMask) == kLagRecord) {
      if (auto done = setLag(value); !done) return std::unexpected(done.error());
      used += kWordBytes;
      continue;
    }
    if (shortForm() && (value & kShortRecord) != 0) {
      if (auto done = shortRecord(value, emit); !done) return std::unexpected(done.error());
      used += kWordBytes;
      emitIfNearlyFull(emit);
      continue;
    }
    const uint32_t mask = value >> kMaskShift;
    const size_t record_bytes = (size_t{1} + dataWordsOf(mask)) * kWordBytes;
    if (record_bytes > bytes.size() - used) break;
    if (!hasLanes(mask)) return std::unexpected(unknownLanesError(mask));
    if (const uint32_t steps = headerQuiet(value); steps != 0) {
      if (auto done = quietSteps(steps, emit); !done) return std::unexpected(done.error());
    }
    if (mask != 0) {
      if (auto done = stepChanged(mask, record + kWordBytes); !done) return std::unexpected(done.error());
    }
    used += record_bytes;
    emitIfNearlyFull(emit);
  }
  return used;
}

std::expected<bool, std::string> PackedStream::feed(std::span<const uint8_t> bytes, const RunChunkFn& emit) {
  if (over_) return false;
  try {
    size_t at = 0;
    while (at < bytes.size() && !over_) {
      if (partial_bytes_ == 0 && data_words_left_ == 0 && block_word_ != 0 &&
          block_data_left_ != 0) {
        const size_t words = (std::min)(size_t{block_data_left_}, (bytes.size() - at) / kWordBytes);
        const auto used = wholeRecords(bytes.subspan(at, words * kWordBytes), emit);
        if (!used) return std::unexpected(used.error());
        if (*used != 0) {
          const auto used_words = static_cast<uint32_t>(*used / kWordBytes);
          at += *used;
          block_word_ = (block_word_ + used_words) % kBlockWords;
          block_data_left_ -= used_words;
          continue;
        }
      }
      if (partial_bytes_ == 0 && bytes.size() - at >= partial_.size()) {
        const uint32_t value = wordAt(bytes.data() + at);
        at += partial_.size();
        if (auto handled = framed(value, emit); !handled) return std::unexpected(handled.error());
        continue;
      }
      partial_[partial_bytes_++] = bytes[at++];
      if (partial_bytes_ < partial_.size()) continue;
      partial_bytes_ = 0;
      const uint32_t value = wordAt(partial_.data());
      if (auto handled = framed(value, emit); !handled) return std::unexpected(handled.error());
    }
    return emitChunk(emit);
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::string("no memory to unpack DLA packed stream"));
  }
}

std::expected<bool, std::string> PackedStream::flush(const RunChunkFn& emit) {
  try {
    return emitChunk(emit);
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::string("no memory to unpack DLA packed stream"));
  }
}

}
