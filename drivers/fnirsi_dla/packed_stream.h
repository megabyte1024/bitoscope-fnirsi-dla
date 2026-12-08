/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fnirsi {

using RunChunkFn = std::function<bool(std::span<const uint8_t> payload, uint64_t num_samples)>;

class PackedStream {
 public:
  static std::expected<PackedStream, std::string> create(uint32_t lanes, std::vector<uint32_t> kept_lanes,
                                                         uint64_t max_payload_bytes, uint64_t skip_steps = 0);

  std::expected<bool, std::string> feed(std::span<const uint8_t> bytes, const RunChunkFn& emit);

  std::expected<bool, std::string> flush(const RunChunkFn& emit);

 private:
  static constexpr uint32_t kMaxLanes = 16;
  static constexpr uint32_t kLagSteps = 16;

  struct Lane {
    uint8_t current = 0;
    uint8_t run_value = 0;
    uint64_t run_steps = 0;
    uint64_t since = 0;
    std::vector<uint8_t> literal;
    std::vector<uint8_t> segment;
  };

  PackedStream(uint32_t lanes, std::vector<uint32_t> kept_lanes, uint64_t max_payload_bytes, uint64_t skip_steps);

  std::expected<void, std::string> framed(uint32_t value, const RunChunkFn& emit);
  std::expected<void, std::string> word(uint32_t value, const RunChunkFn& emit);
  std::expected<size_t, std::string> wholeRecords(std::span<const uint8_t> bytes, const RunChunkFn& emit);
  size_t recordsByLane(std::span<const uint8_t> bytes);
  size_t lagRecordsByLane(std::span<const uint8_t> bytes);
  uint8_t* lagRow(uint32_t l);
  bool fillLagRow(uint32_t l, std::span<const uint32_t> named, uint32_t steps);
  bool lagOneNamesOnlyChanges(uint32_t l, std::span<const uint32_t> named) const;
  uint32_t encodeLagOneLane(uint32_t l, std::span<const uint32_t> named, uint32_t steps);
  std::optional<uint32_t> encodeLagRow(uint32_t l, uint32_t steps);
  void encodeChanges(Lane& lane, std::span<const uint32_t> changes);
  void encodeConsecutive(Lane& lane, const uint8_t* values, size_t count);
  std::optional<size_t> uniformBatch(std::span<const uint8_t> bytes, uint32_t max_records);
  std::expected<void, std::string> shortRecord(uint32_t value, const RunChunkFn& emit);
  std::expected<void, std::string> quietSteps(uint64_t steps, const RunChunkFn& emit);
  std::expected<void, std::string> stepChanged(uint32_t mask, const uint8_t* values);
  std::expected<void, std::string> lagStep(uint32_t mask, const uint8_t* values);
  uint64_t periodicFill(uint64_t steps);
  std::optional<uint32_t> fillLane(uint32_t l, uint32_t count);
  void encodePeriodic(Lane& lane, const std::array<uint8_t, kLagSteps>& pattern, uint32_t lag, uint32_t count,
                      uint32_t* changes);
  std::expected<void, std::string> setLag(uint32_t record);
  bool lagMode() const { return lag_mode_.value_or(false); }
  bool shortForm() const { return short_form_.value_or(false); }
  uint32_t headerQuiet(uint32_t value) const;
  void quiet(uint64_t steps);
  void closeHeld(Lane& lane);
  bool hasLanes(uint32_t mask) const;
  std::string unknownLanesError(uint32_t mask) const;
  std::optional<uint32_t> repeatedLane(uint32_t mask, const uint8_t* values) const;
  std::string repeatedLaneError(uint32_t lane) const;
  void changed(uint32_t mask, const uint8_t* values);
  void extend(Lane& lane, uint64_t steps);
  void literal(Lane& lane, uint8_t value);
  void flushRun(Lane& lane);
  void flushLiteral(Lane& lane);
  uint64_t heldBytes() const;
  void emitIfNearlyFull(const RunChunkFn& emit);
  bool emitChunk(const RunChunkFn& emit);

  uint32_t lanes_ = 0;
  std::vector<uint32_t> kept_;
  uint32_t kept_mask_ = 0;
  uint64_t max_payload_ = 0;
  std::vector<Lane> lane_;
  uint64_t steps_ = 0;
  uint64_t skip_left_ = 0;
  uint64_t held_ = 0;
  std::array<uint8_t, 4> partial_{};
  uint32_t partial_bytes_ = 0;
  uint32_t mask_ = 0;
  uint32_t data_words_left_ = 0;
  uint32_t block_word_ = 0;
  uint32_t block_data_left_ = 0;
  std::array<uint8_t, kMaxLanes> record_values_{};
  size_t record_size_ = 0;
  std::vector<uint8_t> payload_;
  std::vector<uint32_t> changes_;
  std::vector<uint8_t> rows_;
  std::vector<uint8_t> encoded_;
  std::vector<uint8_t> literal_bytes_;
  std::vector<uint8_t> lag_rows_;
  bool over_ = false;
  std::optional<bool> short_form_;
  std::optional<bool> lag_mode_;
  std::array<std::array<uint8_t, kLagSteps>, kMaxLanes> lag_history_{};
  std::array<uint32_t, kMaxLanes> lag_code_{};
  uint32_t lag_at_ = 0;
  uint32_t lag_still_ = kLagSteps;
};

}
