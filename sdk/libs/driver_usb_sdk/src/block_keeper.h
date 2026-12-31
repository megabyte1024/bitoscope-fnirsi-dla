/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace bitoscope::plugin_c_sdk {

class BlockKeeper {
 public:
  using Check = std::function<bool(std::span<const uint8_t> block, uint64_t number)>;
  using Emit = std::function<bool(std::span<const uint8_t> blocks)>;

  enum class Fed { taken, broken, over };

  BlockKeeper(uint32_t blockBytes, Check check);

  Fed feed(std::span<const uint8_t> bytes, const Emit& emit);

  uint64_t held() const { return held_; }
  bool broken() const { return broken_; }
  uint32_t blockBytes() const { return blockBytes_; }

  void resumeAtHeld();

 private:
  uint32_t blockBytes_;
  Check check_;
  std::vector<uint8_t> partial_;
  size_t partialBytes_ = 0;
  uint64_t held_ = 0;
  bool broken_ = false;
};

}
