/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_capnp_boundary.h"

#include <cstring>
#include <exception>
#include <format>
#include <new>

#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/exception.h>
#include <kj/io.h>

#include "ipc_capnp_builder.h"

namespace bitoscope::ipc::detail {

namespace {

class NoStackTraceCallback final : public kj::ExceptionCallback {
 public:
  StackTraceMode stackTraceMode() override { return StackTraceMode::NONE; }
};

DecodeError malformed(std::string message) { return DecodeError{DecodeErrorKind::malformed, std::move(message), {}, 0}; }

Frame framed(capnp::MessageBuilder& message) {
  Frame frame(serializedBytes(message));
  serializeInto(message, frame.body());
  return frame;
}

template <class Build>
auto guarded(const Build& build) -> std::expected<decltype(build()), std::string> {
  NoStackTraceCallback noStackTraces;
  try {
    return build();
  } catch (const kj::Exception& e) {
    return std::unexpected(std::format("message could not be built: {}", e.getDescription().cStr()));
  } catch (const std::bad_alloc&) {
    return std::unexpected(std::string("out of memory while building message"));
  } catch (const std::exception& e) {
    return std::unexpected(std::format("message could not be built: {}", e.what()));
  } catch (...) {
    return std::unexpected(std::string("message could not be built (unknown exception)"));
  }
}

}

std::optional<DecodeError> readMessage(std::span<const uint8_t> bytes, const MessageReadFn& read) {
  constexpr std::size_t kWord = sizeof(capnp::word);
  if (bytes.empty()) return DecodeError{DecodeErrorKind::empty, "message is empty", {}, 0};
  if (bytes.size() % kWord != 0) {
    return DecodeError{DecodeErrorKind::notWholeWords,
                       std::format("message of {} bytes is not whole number of 8-byte words", bytes.size()),
                       {},
                       0};
  }

  NoStackTraceCallback noStackTraces;
  try {
    const std::size_t words = bytes.size() / kWord;
    auto aligned = kj::heapArray<capnp::word>(words);
    std::memcpy(aligned.begin(), bytes.data(), bytes.size());

    capnp::ReaderOptions options;
    options.traversalLimitInWords = kTraversalWordsPerWord * words + kTraversalFloorWords;
    options.nestingLimit = kNestingLimit;
    capnp::FlatArrayMessageReader reader(aligned.asPtr(), options);
    if (reader.getEnd() != aligned.end()) {
      const auto used = static_cast<std::size_t>(reader.getEnd() - aligned.begin());
      return DecodeError{DecodeErrorKind::trailingBytes,
                         std::format("{} bytes after end of message", (words - used) * kWord), {}, 0};
    }
    return read(reader);
  } catch (const kj::Exception& e) {
    return malformed(std::format("malformed message: {}", e.getDescription().cStr()));
  } catch (const std::bad_alloc&) {
    return malformed("out of memory while decoding message");
  } catch (const std::exception& e) {
    return malformed(std::format("message could not be decoded: {}", e.what()));
  } catch (...) {
    return malformed("message could not be decoded (unknown exception)");
  }
}

std::size_t serializedBytes(capnp::MessageBuilder& message) {
  return capnp::computeSerializedSizeInWords(message) * sizeof(capnp::word);
}

void serializeInto(capnp::MessageBuilder& message, std::span<uint8_t> out) {
  kj::ArrayOutputStream stream(kj::arrayPtr(reinterpret_cast<kj::byte*>(out.data()), out.size()));
  capnp::writeMessage(stream, message);
}

std::expected<std::vector<uint8_t>, std::string> buildMessage(const MessageBuildFn& build) {
  return guarded([&] {
    ReusedBuilder message;
    build(message.get());
    std::vector<uint8_t> out(serializedBytes(message.get()));
    serializeInto(message.get(), out);
    return out;
  });
}

std::expected<Frame, std::string> buildFrame(const MessageBuildFn& build) {
  return guarded([&] {
    ReusedBuilder message;
    build(message.get());
    return framed(message.get());
  });
}

}
