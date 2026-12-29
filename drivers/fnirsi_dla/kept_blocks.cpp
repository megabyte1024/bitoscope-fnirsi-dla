/*
 * SPDX-License-Identifier: MIT
 */

#include "kept_blocks.h"

#include <format>

#include "numbered_blocks.h"
#include "numbers_as_text.h"

namespace fnirsi {

namespace {

using bitoscope::display_text::withThousands;

constexpr uint64_t kBytesPerMiB = 1024 * 1024;
constexpr uint64_t kBlocksBesidePosted = kBlocksCutInTwo + kBlocksInMcu + kSpareKeptBlocks;
constexpr uint64_t kMostPostedBytes = (kMostKeptBlocks - kBlocksBesidePosted) * kBlockBytes;

constexpr uint64_t wholeUnitsFor(uint64_t bytes, uint64_t unit) { return bytes / unit + (bytes % unit != 0 ? 1 : 0); }

}

std::expected<uint16_t, std::string> keptBlocksFor(uint64_t postedBytes) {
  if (postedBytes > kMostPostedBytes) {
    return std::unexpected(std::format(
        "{} MiB of USB transfers posted, analyzer keeps at most {} MiB for sending again: choose fewer or smaller USB "
        "transfers",
        withThousands(wholeUnitsFor(postedBytes, kBytesPerMiB)), withThousands(kMostPostedBytes / kBytesPerMiB)));
  }
  return static_cast<uint16_t>(wholeUnitsFor(postedBytes, kBlockBytes) + kBlocksBesidePosted);
}

}
