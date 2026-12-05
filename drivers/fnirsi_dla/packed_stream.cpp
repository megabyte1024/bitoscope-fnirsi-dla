/*
 * SPDX-License-Identifier: MIT
 */

#include "packed_stream.h"

#include <algorithm>
#include <bit>
#include <format>
#include <new>
#include <utility>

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
constexpr uint32_t kFrameCheckMask = 0xFFFF'F800;
constexpr uint32_t kFrameCountMask = 0x0000'07FF;
constexpr uint32_t kMaxBatchRecords = 2 * (kBlockWords - 1);
constexpr uint64_t kMinBatchRecords = 8;
constexpr uint32_t kSampledRecords = 8;
constexpr uint32_t kManyLanes = 4;
constexpr uint64_t kChangeGrowth = 32;
constexpr unsigned kChangeStepShift = 8;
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
    stream.encoded_.resize(size_t{kMaxBatchRecords} * kChangeGrowth);
    stream.literal_bytes_.resize(kMaxBatchRecords);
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
    if ((mark != kFrameMark && mark != kShortFormMark) || (value & kFrameCountMask) > kBlockWords - 1) {
      return std::unexpected(std::format(
          "packed stream from analyzer lost block framing: block starts with {:#010x}; capture not usable", value));
    }
    const bool short_form = mark == kShortFormMark;
    if (short_form_ && *short_form_ != short_form) {
      return std::unexpected(std::format(
          "packed stream from analyzer changed form at block starting with {:#010x}; capture not usable", value));
    }
    short_form_ = short_form;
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
      if (const auto lane = repeatedLane(mask_, record_values_.data())) {
        return std::unexpected(repeatedLaneError(*lane));
      }
      changed(mask_, record_values_.data());
    }
  } else {
    if (short_form_.value_or(false) && (value & kShortRecord) != 0) {
      if (auto done = shortRecord(value); !done) return done;
      emitIfNearlyFull(emit);
      return {};
    }
    const uint32_t mask = value >> kMaskShift;
    const uint32_t steps = headerQuiet(value);
    if (!hasLanes(mask)) return std::unexpected(unknownLanesError(mask));
    if (steps != 0) quiet(steps);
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

std::expected<void, std::string> PackedStream::shortRecord(uint32_t value) {
  const uint32_t lane = shortLane(value);
  const uint8_t byte = shortByte(value);
  if (!hasLanes(1u << lane)) return std::unexpected(unknownLanesError(1u << lane));
  if (const uint32_t steps = shortQuiet(value); steps != 0) quiet(steps);
  if (byte == lane_[lane].current) return std::unexpected(repeatedLaneError(lane));
  changed(1u << lane, &byte);
  if ((value & kSettles) != 0) {
    const uint8_t level = levelAfter(byte);
    if (level == byte) return std::unexpected(repeatedLaneError(lane));
    changed(1u << lane, &level);
  }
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

size_t PackedStream::recordsByLane(std::span<const uint8_t> bytes) {
  if (skip_left_ != 0) return 0;
  const uint64_t reserved = heldBytes() + kTokenGrowth * kept_.size();
  if (reserved >= max_payload_) return 0;
  const uint64_t records_that_fit = (max_payload_ - reserved) / (kChangeGrowth * kept_.size());
  if (records_that_fit < kMinBatchRecords) return 0;
  const auto max_records = static_cast<uint32_t>((std::min)(records_that_fit, uint64_t{kMaxBatchRecords}));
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

std::expected<size_t, std::string> PackedStream::wholeRecords(std::span<const uint8_t> bytes, const RunChunkFn& emit) {
  const bool byLane = short_form_.value_or(false) || manyLanesChange(bytes);
  size_t used = 0;
  while (used < bytes.size() && !over_) {
    if (byLane) {
      if (const size_t batch = recordsByLane(bytes.subspan(used)); batch != 0) {
        used += batch;
        continue;
      }
    }
    const uint8_t* record = bytes.data() + used;
    const uint32_t value = wordAt(record);
    if (short_form_.value_or(false) && (value & kShortRecord) != 0) {
      if (auto done = shortRecord(value); !done) return std::unexpected(done.error());
      used += kWordBytes;
      emitIfNearlyFull(emit);
      continue;
    }
    const uint32_t mask = value >> kMaskShift;
    const size_t record_bytes = (size_t{1} + dataWordsOf(mask)) * kWordBytes;
    if (record_bytes > bytes.size() - used) break;
    if (!hasLanes(mask)) return std::unexpected(unknownLanesError(mask));
    if (const uint32_t steps = headerQuiet(value); steps != 0) quiet(steps);
    if (mask != 0) {
      const uint8_t* values = record + kWordBytes;
      if (const auto lane = repeatedLane(mask, values)) return std::unexpected(repeatedLaneError(*lane));
      changed(mask, values);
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
      if (partial_bytes_ == 0 && data_words_left_ == 0 && block_word_ != 0 && block_data_left_ != 0) {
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
