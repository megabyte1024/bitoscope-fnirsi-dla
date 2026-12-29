/*
 * SPDX-License-Identifier: MIT
 */

#include "block_keeper.h"

#include <algorithm>
#include <utility>

namespace bitoscope::plugin_c_sdk {

BlockKeeper::BlockKeeper(uint32_t blockBytes, Check check) : blockBytes_(blockBytes), check_(std::move(check)) {
  partial_.reserve(blockBytes_);
}

BlockKeeper::Fed BlockKeeper::feed(std::span<const uint8_t> bytes, const Emit& emit) {
  if (broken_) return Fed::broken;
  if (!partial_.empty()) {
    const size_t take = (std::min)(size_t{blockBytes_} - partial_.size(), bytes.size());
    partial_.insert(partial_.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(take));
    bytes = bytes.subspan(take);
    if (partial_.size() < blockBytes_) return Fed::taken;
    if (!check_(partial_, held_)) {
      broken_ = true;
      partial_.clear();
      return Fed::broken;
    }
    ++held_;
    const bool more = emit(partial_);
    partial_.clear();
    if (!more) return Fed::over;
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
  partial_.assign(rest.begin(), rest.end());
  return Fed::taken;
}

void BlockKeeper::resumeAtHeld() {
  broken_ = false;
  partial_.clear();
}

}
