/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_frame.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

#include "numbers_as_text.h"

namespace bitoscope::ipc {

using display_text::withThousands;

namespace {

constexpr std::size_t kReadChunkBytes = 64 * 1024;

uint32_t lengthAt(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

}

std::array<uint8_t, kFrameHeaderBytes> frameHeader(uint32_t bodyBytes) {
  return {static_cast<uint8_t>(bodyBytes), static_cast<uint8_t>(bodyBytes >> 8), static_cast<uint8_t>(bodyBytes >> 16),
          static_cast<uint8_t>(bodyBytes >> 24)};
}

Frame::Frame(std::size_t bodyBytes)
    : storage_(std::make_unique_for_overwrite<uint8_t[]>(kFrameHeaderBytes + bodyBytes)), bodyBytes_(bodyBytes) {
  const auto header = frameHeader(static_cast<uint32_t>(bodyBytes));
  std::copy(header.begin(), header.end(), storage_.get());
}

FrameReader::FrameReader(ByteSource& source, uint32_t maxFrameBytes)
    : source_(source), maxFrameBytes_(maxFrameBytes) {}

std::expected<bool, FrameError> FrameReader::fill() {
  if (consumed_ > 0) {
    buffered_.erase(buffered_.begin(), buffered_.begin() + static_cast<std::ptrdiff_t>(consumed_));
    consumed_ = 0;
  }
  const std::size_t had = buffered_.size();
  buffered_.resize(had + kReadChunkBytes);
  auto got = source_.read(std::span<uint8_t>(buffered_.data() + had, kReadChunkBytes));
  if (!got) {
    buffered_.resize(had);
    return std::unexpected(FrameError{FrameErrorKind::streamFailed,
                                      std::format("reading stream failed: {}", got.error())});
  }
  buffered_.resize(had + (std::min)(*got, kReadChunkBytes));
  return *got > 0;
}

std::expected<std::optional<std::vector<uint8_t>>, FrameError> FrameReader::next() {
  if (failed_) return std::unexpected(*failed_);
  if (ended_) return std::optional<std::vector<uint8_t>>{};

  auto fail = [this](FrameError error) -> std::expected<std::optional<std::vector<uint8_t>>, FrameError> {
    failed_ = error;
    return std::unexpected(std::move(error));
  };
  auto available = [this] { return buffered_.size() - consumed_; };

  while (available() < kFrameHeaderBytes) {
    auto more = fill();
    if (!more) return fail(more.error());
    if (!*more) {
      if (available() == 0) {
        ended_ = true;
        return std::optional<std::vector<uint8_t>>{};
      }
      return fail({FrameErrorKind::truncated, std::format("stream ended inside frame's length ({} of {} bytes)",
                                                          withThousands(available()),
                                                          withThousands(kFrameHeaderBytes))});
    }
  }
  const uint32_t length = lengthAt(buffered_.data() + consumed_);
  if (length > maxFrameBytes_) {
    return fail({FrameErrorKind::tooLarge, std::format("frame of {} bytes is over limit of {} bytes",
                                                       withThousands(length), withThousands(maxFrameBytes_))});
  }

  while (available() < kFrameHeaderBytes + length) {
    auto more = fill();
    if (!more) return fail(more.error());
    if (!*more) {
      return fail({FrameErrorKind::truncated, std::format("stream ended inside frame ({} of {} bytes)",
                                                          withThousands(available() - kFrameHeaderBytes),
                                                          withThousands(length))});
    }
  }
  const auto begin = buffered_.begin() + static_cast<std::ptrdiff_t>(consumed_ + kFrameHeaderBytes);
  std::vector<uint8_t> body(begin, begin + static_cast<std::ptrdiff_t>(length));
  consumed_ += kFrameHeaderBytes + length;
  return std::optional<std::vector<uint8_t>>{std::move(body)};
}

FrameWriter::FrameWriter(ByteSink& sink, uint32_t maxFrameBytes) : sink_(sink), maxFrameBytes_(maxFrameBytes) {}

std::expected<void, FrameError> FrameWriter::checkSize(std::size_t messageBytes) const {
  if (messageBytes == 0) return std::unexpected(FrameError{FrameErrorKind::empty, "empty message is not frame"});
  if (messageBytes > maxFrameBytes_) {
    return std::unexpected(FrameError{FrameErrorKind::tooLarge, std::format("message of {} bytes is over frame limit "
                                                                            "of {} bytes", withThousands(messageBytes),
                                                                            withThousands(maxFrameBytes_))});
  }
  return {};
}

std::expected<void, FrameError> FrameWriter::write(std::span<const uint8_t> message) {
  if (auto fits = checkSize(message.size()); !fits) return fits;
  Frame frame(message.size());
  std::copy(message.begin(), message.end(), frame.body().begin());
  return write(frame);
}

std::expected<void, FrameError> FrameWriter::write(const Frame& frame) {
  if (auto fits = checkSize(frame.body().size()); !fits) return fits;
  if (auto wrote = sink_.write(frame.bytes()); !wrote) {
    return std::unexpected(FrameError{FrameErrorKind::streamFailed,
                                      std::format("writing stream failed: {}", wrote.error())});
  }
  return {};
}

}
