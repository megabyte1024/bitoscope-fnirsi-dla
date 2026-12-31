/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_capnp_builder.h"

#include <array>
#include <cstddef>
#include <cstring>

namespace bitoscope::ipc::detail {

struct ReusedSegment {
  kj::Array<capnp::word> words;
  bool busy = false;
};

namespace {

constexpr std::size_t kReusedSegmentWords = 65536;
static_assert(kReusedSegmentWords >= capnp::SUGGESTED_FIRST_SEGMENT_WORDS);

kj::Array<capnp::word> wordsOfZeros(std::size_t count) {
  auto words = kj::heapArray<capnp::word>(count);
  std::memset(words.begin(), 0, words.size() * sizeof(capnp::word));
  return words;
}

thread_local std::array<ReusedSegment, 2> tReused;

}

ReusedBuilder::ReusedBuilder() {
  for (ReusedSegment& segment : tReused) {
    if (!segment.busy) {
      held_ = &segment;
      break;
    }
  }
  if (held_ == nullptr) {
    message_.emplace();
    return;
  }
  if (held_->words == nullptr) {
    held_->words = wordsOfZeros(kReusedSegmentWords);
  }
  message_.emplace(held_->words.asPtr());
  held_->busy = true;
}

ReusedBuilder::~ReusedBuilder() {
  if (held_ != nullptr) held_->busy = false;
}

}
