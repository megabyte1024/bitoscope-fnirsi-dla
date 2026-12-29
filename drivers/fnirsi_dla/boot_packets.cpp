/*
 * SPDX-License-Identifier: MIT
 */

#include "boot_packets.h"

#include <algorithm>
#include <format>
#include <initializer_list>

namespace fnirsi::boot_packets {

namespace {

constexpr size_t kBootSelectSize = 10;
constexpr size_t kImageStartHeader = 6;
constexpr size_t kChunkHeader = 4;
constexpr size_t kShownReplyBytes = 16;
static_assert(kImageStartHeader + kLongestImageName < kPacketSize);
static_assert(kChunkHeader + kChunkSize <= kPacketSize);

Packet padded(std::initializer_list<uint8_t> head) {
  Packet packet(kPacketSize, 0x00);
  std::ranges::copy(head, packet.begin());
  return packet;
}

void putU32(Packet& packet, size_t at, uint32_t value) {
  for (size_t i = 0; i < 4; ++i) packet[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

}

Packet flush() { return padded({kPrefix, kFlush}); }

Packet versionQuery() { return padded({kPrefix, kVersion}); }

Packet release() { return padded({kPrefix, kRelease, 0x01}); }

Packet reset() { return padded({kPrefix, kReset}); }

Packet bootSelect(bool bootloader) {
  Packet packet(kBootSelectSize, 0x00);
  packet[0] = kPrefix;
  packet[1] = kBootSelect;
  packet[2] = bootloader ? 0x01 : 0x00;
  return packet;
}

Packet imageStart(Command command, uint32_t size, std::string_view name) {
  Packet packet = padded({kPrefix, command});
  putU32(packet, 2, size);
  std::ranges::copy(name.substr(0, kLongestImageName), packet.begin() + kImageStartHeader);
  return packet;
}

Packet chunk(Command command, std::span<const uint8_t> bytes) {
  Packet packet = padded({kPrefix, command});
  packet[2] = static_cast<uint8_t>(bytes.size() & 0xFF);
  packet[3] = static_cast<uint8_t>(bytes.size() >> 8);
  std::ranges::copy(bytes, packet.begin() + kChunkHeader);
  return packet;
}

Packet flashQuery(uint32_t address, uint32_t length, uint32_t crc_in) {
  Packet packet = padded({kPrefix, kFlashQuery});
  putU32(packet, 2, address);
  putU32(packet, 6, length);
  putU32(packet, 10, crc_in);
  return packet;
}

std::string shownReply(std::span<const uint8_t> bytes) {
  std::string hex;
  for (const uint8_t b : bytes.first((std::min)(bytes.size(), kShownReplyBytes))) {
    hex += std::format("{}{:02x}", hex.empty() ? "" : " ", b);
  }
  return hex.empty() ? std::string("nothing") : hex;
}

uint32_t milliseconds(std::chrono::milliseconds duration) { return static_cast<uint32_t>(duration.count()); }

}
