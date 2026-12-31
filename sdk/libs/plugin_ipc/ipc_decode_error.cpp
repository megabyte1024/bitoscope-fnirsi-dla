/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_decode_error.h"

#include <format>
#include <utility>

namespace bitoscope::ipc {

DecodeError missingField(std::string message) {
  return DecodeError{DecodeErrorKind::missingField, std::move(message), {}, 0};
}

DecodeError emptyUnion(std::string_view what) {
  return DecodeError{DecodeErrorKind::noMessage, std::format("{} (its union is `none`)", what), {}, 0};
}

DecodeError unknownMember(std::string_view what, uint16_t member) {
  return DecodeError{DecodeErrorKind::unknownMember,
                     std::format("unknown {} member {} (from newer peer that this build does not know)", what, member),
                     {},
                     member};
}

DecodeError unknownMessage(std::string_view sender, uint16_t member) {
  return DecodeError{DecodeErrorKind::unknownMember,
                     std::format("envelope member {} is no message of {} that this build knows ({} may be newer)", member,
                                 sender, sender),
                     {},
                     member};
}

std::optional<DecodeError> needsRequestId(uint64_t requestId, std::string_view what) {
  if (requestId != 0) return std::nullopt;
  return missingField(std::format("{} needs non-zero request id", what));
}

}
