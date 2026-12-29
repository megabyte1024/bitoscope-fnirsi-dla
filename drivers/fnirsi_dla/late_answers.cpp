/*
 * SPDX-License-Identifier: MIT
 */

#include "late_answers.h"

#include <cstddef>

namespace fnirsi {

bool isAnswerTo(std::span<const uint8_t> reply, uint8_t command) {
  constexpr uint8_t kDirectCommandMark = 0x0A;
  return reply.size() >= 2 && reply[0] == kDirectCommandMark && reply[1] == command;
}

std::optional<McuVersion> lateVersion(const VersionQuery& askVersion) {
  constexpr size_t kReplyBytes = 64;
  constexpr size_t kUsbPacketBytes = 1024;
  constexpr size_t kQueries = kUsbPacketBytes / kReplyBytes + 1;
  std::vector<uint8_t> received;
  for (size_t query = 0; query < kQueries; ++query) {
    const auto reply = askVersion();
    if (!reply) return std::nullopt;
    received.insert(received.end(), reply->begin(), reply->end());
  }
  const std::span<const uint8_t> all(received);
  for (size_t at = 0; at < all.size(); ++at) {
    if (const auto version = parseMcuVersionReply(all.subspan(at))) return version;
  }
  return std::nullopt;
}

}
