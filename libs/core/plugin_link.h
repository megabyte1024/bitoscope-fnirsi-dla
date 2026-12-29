/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "ipc_byte_stream.h"
#include "ipc_frame.h"

namespace bitoscope::host {

inline constexpr std::chrono::milliseconds kShutdownGrace{2000};

inline constexpr int kSignalExitBase = 128;

std::string exitText(int code);

using Deadline = std::chrono::steady_clock::time_point;

enum class WriteFailure { TimedOut, Cut, Failed };

struct WriteError {
  WriteFailure kind = WriteFailure::Failed;
  std::string message;
};

class PluginLink {
 public:
  virtual ~PluginLink() = default;

  virtual const std::string& name() const = 0;

  virtual ipc::ByteSource& fromPlugin() = 0;
  virtual std::expected<void, WriteError> write(std::span<const uint8_t> bytes, Deadline until) = 0;

  virtual bool shutdown(std::chrono::milliseconds grace) = 0;

  virtual std::optional<int> waitForExit(std::chrono::milliseconds wait) = 0;
};

std::string endingText(PluginLink& link);
std::string brokenOffText(PluginLink& link, std::string_view mode, const ipc::FrameError& error);

std::expected<void, WriteError> writeFrame(PluginLink& link, std::span<const uint8_t> message, Deadline until);

}
