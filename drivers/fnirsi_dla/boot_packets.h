/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fnirsi::boot_packets {

using Packet = std::vector<uint8_t>;

inline constexpr size_t kPacketSize = 512;
inline constexpr size_t kChunkSize = 256;
inline constexpr size_t kLongestImageName = 505;

inline constexpr uint8_t kPrefix = 0x0A;
inline constexpr uint8_t kRefused = 0x00;
inline constexpr uint8_t kAccepted = 0x01;

enum Command : uint8_t {
  kFlush = 0x0B,
  kVersion = 0x81,
  kMcuStart = 0x82,
  kMcuChunk = 0x83,
  kFpgaStart = 0x85,
  kFpgaChunk = 0x86,
  kRelease = 0x87,
  kBootSelect = 0x89,
  kReset = 0x90,
  kFlashQuery = 0xB2,
};

Packet flush();
Packet versionQuery();
Packet release();
Packet reset();
Packet bootSelect(bool bootloader);
Packet imageStart(Command command, uint32_t size, std::string_view name);
Packet chunk(Command command, std::span<const uint8_t> bytes);
Packet flashQuery(uint32_t address, uint32_t length, uint32_t crc_in);

std::string shownReply(std::span<const uint8_t> bytes);
uint32_t milliseconds(std::chrono::milliseconds duration);

}
