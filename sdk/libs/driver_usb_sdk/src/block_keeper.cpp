/*
 * SPDX-License-Identifier: MIT
 */

#include "block_keeper.h"

#include <algorithm>
#include <utility>

namespace bitoscope::plugin_c_sdk {

BlockKeeper::BlockKeeper(uint32_t blockBytes, Check check)
    : blockBytes_(blockBytes), check_(std::move(check)), partial_(blockBytes) {}

BlockKeeper::Fed BlockKeeper::feed(std::span<const uint8_t> bytes, const Emit& emit) {
  if (broken_) return Fed::broken;
  if (partialBytes_ != 0) {
    const size_t take = (std::min)(partial_.size() - partialBytes_, bytes.size());
    std::ranges::copy(bytes.first(take), partial_.begin() + static_cast<std::ptrdiff_t>(partialBytes_));
    partialBytes_ += take;
    bytes = bytes.subspan(take);
    if (partialBytes_ < partial_.size()) return Fed::taken;
    partialBytes_ = 0;
    if (!check_(partial_, held_)) {
      broken_ = true;
      return Fed::broken;
    }
    ++held_;
    if (!emit(partial_)) return Fed::over;
  }
  uint64_t good = 0;
  while (bytes.size() - good * blockBytes_ >= blockBytes_) {
    if (!check_(bytes.subspan(static_cast<size_t>(good * blockBytes_), blockBytes_), held_ + good)) {
      broken_ = true;
      break;
    }
    ++good;
  }
  if (good != 0) {
    held_ += good;
    if (!emit(bytes.first(static_cast<size_t>(good * blockBytes_)))) return Fed::over;
  }
  if (broken_) return Fed::broken;
  const auto rest = bytes.subspan(static_cast<size_t>(good * blockBytes_));
  std::ranges::copy(rest, partial_.begin());
  partialBytes_ = rest.size();
  return Fed::taken;
}

void BlockKeeper::resumeAtHeld() {
  broken_ = false;
  partialBytes_ = 0;
}

}
