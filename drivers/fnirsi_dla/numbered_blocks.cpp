/*
 * SPDX-License-Identifier: MIT
 */

#include "numbered_blocks.h"

#include <algorithm>
#include <format>
#include <new>

#include "numbers_as_text.h"


namespace fnirsi {

namespace {

using bitoscope::display_text::withThousands;

constexpr uint32_t kFrameWord = 0x5AC4'03FC;
constexpr uint32_t kEndMark = 0x5AC4'B10C;
constexpr size_t kWordBytes = 4;
constexpr size_t kPayloadAt = kWordBytes;
constexpr size_t kNumberAt = kPayloadAt + kBlockPayloadBytes;
constexpr size_t kInvertedAt = kNumberAt + kWordBytes;
constexpr size_t kEndMarkAt = kInvertedAt + kWordBytes;
constexpr size_t kZeroWordAt = kEndMarkAt + kWordBytes;
constexpr size_t kChecksumAt = kZeroWordAt + kWordBytes;
constexpr size_t kPaddingAt = kChecksumAt + kWordBytes;

uint32_t wordAt(std::span<const uint8_t> bytes, size_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 |
         uint32_t{bytes[at + 3]} << 24;
}

}

bool dlaBlockIsWhole(std::span<const uint8_t> block, uint64_t number) {
  if (block.size() != kBlockBytes) return false;
  const auto device_number = static_cast<uint32_t>(number);
  return wordAt(block, 0) == kFrameWord && wordAt(block, kNumberAt) == device_number &&
         wordAt(block, kInvertedAt) == ~device_number && wordAt(block, kEndMarkAt) == kEndMark &&
         wordAt(block, kZeroWordAt) == 0 &&
         std::all_of(block.begin() + kPaddingAt, block.end(), [](uint8_t b) { return b == 0; }) &&
         wordAt(block, kChecksumAt) == crc32(block.subspan(kPayloadAt, kBlockPayloadBytes));
}

BlockPayload::BlockPayload(uint64_t skip_bytes, uint64_t chunk_bytes)
    : skip_left_(skip_bytes), chunk_bytes_(chunk_bytes) {}

std::expected<BlockPayload, std::string> BlockPayload::create(uint64_t skip_bytes, uint64_t chunk_bytes) {
  if (chunk_bytes == 0 || chunk_bytes % kBlockPayloadBytes != 0) {
    return std::unexpected(std::format("chunk of {} bytes is not whole block payloads of {} bytes",
                                       withThousands(chunk_bytes), withThousands(kBlockPayloadBytes)));
  }
  try {
    BlockPayload payload(skip_bytes, chunk_bytes);
    payload.chunk_.reserve(static_cast<size_t>(chunk_bytes));
    return payload;
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::format("no memory for chunk of {} bytes", withThousands(chunk_bytes)));
  }
}

std::expected<bool, std::string> BlockPayload::feed(std::span<const uint8_t> blocks, const PayloadWrite& write) {
  if (blocks.size() % kBlockBytes != 0) {
    return std::unexpected(std::format("{} bytes are not whole blocks of {} bytes", withThousands(blocks.size()),
                                       withThousands(kBlockBytes)));
  }
  for (size_t at = 0; at < blocks.size(); at += kBlockBytes) {
    if (!append(blocks.subspan(at + kPayloadAt, kBlockPayloadBytes), write)) return false;
  }
  if (chunk_.empty()) return true;
  const bool more = write(chunk_);
  chunk_.clear();
  return more;
}

bool BlockPayload::append(std::span<const uint8_t> payload, const PayloadWrite& write) {
  if (skip_left_ != 0) {
    const auto drop = static_cast<size_t>(std::min<uint64_t>(skip_left_, payload.size()));
    skip_left_ -= drop;
    payload = payload.subspan(drop);
  }
  while (!payload.empty()) {
    const size_t take = std::min(static_cast<size_t>(chunk_bytes_) - chunk_.size(), payload.size());
    chunk_.insert(chunk_.end(), payload.begin(), payload.begin() + static_cast<std::ptrdiff_t>(take));
    payload = payload.subspan(take);
    if (chunk_.size() == chunk_bytes_) {
      const bool more = write(chunk_);
      chunk_.clear();
      if (!more) return false;
    }
  }
  return true;
}

}
