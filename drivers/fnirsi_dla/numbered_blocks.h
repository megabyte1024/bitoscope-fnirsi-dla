/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "crc32.h"

namespace fnirsi {

inline constexpr size_t kBlockBytes = 4096;
inline constexpr size_t kBlockPayloadBytes = 4064;
inline constexpr uint64_t kAnalyzerMemoryBytes = 512ull * 1024 * 1024;

bool dlaBlockIsWhole(std::span<const uint8_t> block, uint64_t number);

using PayloadWrite = std::function<bool(std::span<const uint8_t> payload)>;

class BlockPayload {
 public:
  static std::expected<BlockPayload, std::string> create(uint64_t skip_bytes, uint64_t chunk_bytes);

  std::expected<bool, std::string> feed(std::span<const uint8_t> blocks, const PayloadWrite& write);

 private:
  BlockPayload(uint64_t skip_bytes, uint64_t chunk_bytes);

  bool append(std::span<const uint8_t> payload, const PayloadWrite& write);

  uint64_t skip_left_ = 0;
  uint64_t chunk_bytes_ = 0;
  std::vector<uint8_t> chunk_;
};

}
