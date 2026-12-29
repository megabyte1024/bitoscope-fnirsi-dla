/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

namespace fnirsi {

enum class Crc32Way { slicingBy8, carrylessFolding };

inline constexpr uint32_t kCrc32ReflectedPolynomial = 0xEDB8'8320;

constexpr std::array<uint32_t, 256> makeCrc32Table() {
  std::array<uint32_t, 256> table{};
  for (uint32_t byte = 0; byte < table.size(); ++byte) {
    uint32_t crc = byte;
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1u) != 0 ? kCrc32ReflectedPolynomial : 0u);
    table[byte] = crc;
  }
  return table;
}

inline constexpr std::array<uint32_t, 256> kCrc32Table = makeCrc32Table();

uint32_t fastCrc32(std::span<const uint8_t> bytes, uint32_t before);

constexpr uint32_t crc32(std::span<const uint8_t> bytes, uint32_t before = 0) {
  if consteval {
    uint32_t crc = ~before;
    for (const uint8_t byte : bytes) crc = (crc >> 8) ^ kCrc32Table[(crc ^ byte) & 0xFF];
    return ~crc;
  } else {
    return fastCrc32(bytes, before);
  }
}

Crc32Way crc32Way();

std::expected<uint32_t, std::string> crc32By(Crc32Way way, std::span<const uint8_t> bytes, uint32_t before = 0);

}
