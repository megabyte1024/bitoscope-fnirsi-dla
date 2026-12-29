/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <string>

namespace fnirsi {

inline constexpr uint64_t kBlocksCutInTwo = 1;
inline constexpr uint64_t kBlocksInMcu = 12;
inline constexpr uint64_t kSpareKeptBlocks = 16;
inline constexpr uint64_t kMostKeptBlocks = 65'535;

std::expected<uint16_t, std::string> keptBlocksFor(uint64_t postedBytes);

}
