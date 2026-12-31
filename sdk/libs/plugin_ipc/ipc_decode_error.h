/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bitoscope::ipc {

enum class DecodeErrorKind {
  empty,
  notWholeWords,
  malformed,
  trailingBytes,
  noMessage,
  unknownMember,
  missingField,
  unknownEnum
};

struct DecodeError {
  DecodeErrorKind kind = DecodeErrorKind::malformed;
  std::string message;
  std::optional<uint64_t> requestId;
  uint16_t member = 0;
};

DecodeError missingField(std::string message);

DecodeError emptyUnion(std::string_view what);

DecodeError unknownMember(std::string_view what, uint16_t member);

DecodeError unknownMessage(std::string_view sender, uint16_t member);

std::optional<DecodeError> needsRequestId(uint64_t requestId, std::string_view what);

}
