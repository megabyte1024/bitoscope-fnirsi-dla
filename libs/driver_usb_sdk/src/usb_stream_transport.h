/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "thread_cpu.h"

struct bitoscope_usb_device;

namespace bitoscope::plugin_c_sdk {

enum class TransferStatus { completed, error, timedOut, cancelled, stall, noDevice, overflow, unknown };

struct UsbError {
  bool noDevice = false;
  std::string name;
};

struct TransferDone {
  uint32_t transfer = 0;
  TransferStatus status = TransferStatus::completed;
  uint64_t bytes = 0;
  std::optional<uint64_t> completedAtMs;
};

class UsbStreamTransport {
 public:
  virtual ~UsbStreamTransport() = default;

  virtual uint64_t nowMs() = 0;
  virtual std::optional<ThreadCpu> threadCpu() { return std::nullopt; }
  virtual std::optional<uint64_t> memoryLimitBytes() { return std::nullopt; }
  virtual std::expected<uint64_t, UsbError> readNow(std::span<uint8_t> into, uint32_t timeoutMs) = 0;
  virtual std::expected<void, std::string> allocate(uint32_t transfers, uint32_t transferBytes, bool rawIo) = 0;
  virtual std::span<const uint8_t> received(uint32_t transfer) const = 0;
  virtual std::expected<void, UsbError> submit(uint32_t transfer) = 0;
  virtual void cancel(uint32_t transfer) = 0;
  virtual void resubmitCompletedFor([[maybe_unused]] uint32_t ms) {}
  virtual bool deviceIsGone() { return false; }
  virtual std::expected<void, UsbError> clearHalt([[maybe_unused]] uint8_t endpoint) {
    return std::unexpected(UsbError{false, "clear halt not supported"});
  }
  virtual std::expected<void, UsbError> resetDevice() {
    return std::unexpected(UsbError{false, "USB reset not supported"});
  }
  virtual void waitForCompletions(uint32_t timeoutMs, std::vector<TransferDone>& done) = 0;
};

class UsbStreamTransports {
 public:
  virtual ~UsbStreamTransports() = default;

  virtual uint64_t nowMs() = 0;
  virtual void sleepMs(uint32_t ms) = 0;
  virtual std::unique_ptr<UsbStreamTransport> open(bitoscope_usb_device* device) = 0;
};

}
