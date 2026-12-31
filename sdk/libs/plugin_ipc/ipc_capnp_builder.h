/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <optional>

#include <capnp/message.h>

namespace bitoscope::ipc::detail {

struct ReusedSegment;

class ReusedBuilder {
 public:
  ReusedBuilder();
  ~ReusedBuilder();
  ReusedBuilder(const ReusedBuilder&) = delete;
  ReusedBuilder& operator=(const ReusedBuilder&) = delete;

  capnp::MessageBuilder& get() { return *message_; }

 private:
  ReusedSegment* held_ = nullptr;
  std::optional<capnp::MallocMessageBuilder> message_;
};

}
