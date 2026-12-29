/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_capnp_boundary.h"

#include <array>
#include <cstring>
#include <exception>
#include <format>
#include <new>

#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/exception.h>
#include <kj/io.h>

namespace bitoscope::ipc {

std::string_view toString(DecodeErrorKind kind) {
  switch (kind) {
    case DecodeErrorKind::empty:
      return "empty";
    case DecodeErrorKind::notWholeWords:
      return "not whole words";
    case DecodeErrorKind::malformed:
      return "malformed";
    case DecodeErrorKind::trailingBytes:
      return "trailing bytes";
    case DecodeErrorKind::noMessage:
      return "no message";
    case DecodeErrorKind::unknownMember:
      return "unknown member";
    case DecodeErrorKind::missingField:
      return "missing field";
    case DecodeErrorKind::unknownEnum:
      return "unknown enum value";
  }
  return "unknown error kind";
}

}

namespace bitoscope::ipc::detail {

namespace {

class NoStackTraceCallback final : public kj::ExceptionCallback {
 public:
  StackTraceMode stackTraceMode() override { return StackTraceMode::NONE; }
};

DecodeError malformed(std::string message) { return DecodeError{DecodeErrorKind::malformed, std::move(message), {}, 0}; }

constexpr std::size_t kReusedSegmentWords = 65536;
static_assert(kReusedSegmentWords >= capnp::SUGGESTED_FIRST_SEGMENT_WORDS);

struct ReusedSegment {
  kj::Array<capnp::word> words;
  bool busy = false;
};

kj::Array<capnp::word> wordsOfZeros(std::size_t count) {
  auto words = kj::heapArray<capnp::word>(count);
  std::memset(words.begin(), 0, words.size() * sizeof(capnp::word));
  return words;
}

thread_local std::array<ReusedSegment, 2> tReused;

class PooledBuilder {
 public:
  PooledBuilder() {
    for (ReusedSegment& segment : tReused) {
      if (!segment.busy) {
        held_ = &segment;
        break;
      }
    }
    if (held_ == nullptr) {
      message_.emplace();
      return;
    }
    if (held_->words == nullptr) {
      held_->words = wordsOfZeros(kReusedSegmentWords);
    }
    message_.emplace(held_->words.asPtr());
    held_->busy = true;
  }
  ~PooledBuilder() {
    if (held_ != nullptr) held_->busy = false;
  }
  PooledBuilder(const PooledBuilder&) = delete;
  PooledBuilder& operator=(const PooledBuilder&) = delete;

  capnp::MessageBuilder& get() { return *message_; }

 private:
  ReusedSegment* held_ = nullptr;
  std::optional<capnp::MallocMessageBuilder> message_;
};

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
    PooledBuilder message;
    build(message.get());
    std::vector<uint8_t> out(serializedBytes(message.get()));
    serializeInto(message.get(), out);
    return out;
  });
}

std::expected<Frame, std::string> buildFrame(const MessageBuildFn& build) {
  return guarded([&] {
    PooledBuilder message;
    build(message.get());
    return framed(message.get());
  });
}

std::expected<Frame, std::string> buildFrame(const MessageBuildFn& inner, const NestedBuildFn& build) {
  return guarded([&] {
    PooledBuilder payload;
    inner(payload.get());
    PooledBuilder message;
    build(message.get(), payload.get());
    return framed(message.get());
  });
}

}
