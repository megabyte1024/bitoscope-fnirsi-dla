/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include <capnp/message.h>

#include "envelope.capnp.h"
#include "ipc_capnp_boundary.h"
#include "ipc_decode_error.h"
#include "ipc_frame.h"

namespace bitoscope::ipc::detail {

template <typename Message, typename BuildBody>
std::expected<Frame, std::string> encodeEnvelope(const Message& message, const BuildBody& buildBody) {
  return buildFrame([&](capnp::MessageBuilder& builder) {
    auto root = builder.initRoot<wire::Envelope>();
    root.setRequestId(message.requestId);
    std::visit([&](const auto& body) { buildBody(root, body); }, message.body);
  });
}

template <typename Message, typename ReadBody>
std::expected<Message, DecodeError> decodeEnvelope(std::span<const uint8_t> bytes, const ReadBody& readBody) {
  Message out;
  std::optional<uint64_t> requestId;
  auto error = readMessage(bytes, [&](capnp::MessageReader& reader) -> std::optional<DecodeError> {
    auto root = reader.getRoot<wire::Envelope>();
    requestId = root.getRequestId();
    out.requestId = *requestId;
    return readBody(root, out.body);
  });
  if (error) {
    error->requestId = requestId;
    return std::unexpected(std::move(*error));
  }
  return out;
}

}
