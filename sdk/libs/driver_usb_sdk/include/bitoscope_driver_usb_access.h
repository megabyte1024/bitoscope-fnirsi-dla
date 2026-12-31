/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bitoscope::plugin {
class UsbDevice;
}

namespace bitoscope::plugin_c_sdk {

struct UsbStrings {
  std::string manufacturer;
  std::string product;
};

struct UsbDeviceRecord {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t bus = 0;
  uint8_t address = 0;
  std::vector<uint8_t> ports;
};

struct FoundUsbDevice {
  std::string id;
  uint16_t appearanceKey = 0;
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0;
  uint8_t bus = 0;
  uint8_t address = 0;
  std::vector<uint8_t> ports;
};

enum class ExclusiveOpenOutcome { opened, held, noWinUsbDriver, failed };

struct ExclusiveOpenResult {
  ExclusiveOpenOutcome outcome = ExclusiveOpenOutcome::failed;
  std::string detail;
};

enum class UsbCallKind { ok, access, busy, noDevice, notFound, timeout, halted, notSupported, other };

struct UsbCall {
  UsbCallKind kind = UsbCallKind::ok;
  std::string name;
  size_t transferred = 0;
};

enum class UsbLinkSpeed { unknown, low, full, high, super, superPlus };

enum class UsbStringKind { manufacturer, product, serialNumber };

struct UsbSetup {
  uint8_t requestType = 0;
  uint8_t request = 0;
  uint16_t value = 0;
  uint16_t index = 0;
};

struct ThreadCpu {
  uint64_t totalUs = 0;
  uint64_t kernelUs = 0;
};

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

// IMPLEMENT: How the SDK reads a stream of your USB driver. allocate() makes the memory of all transfers, submit() lets
// one wait at the endpoint, waitForCompletions() returns within `timeoutMs` and adds each transfer that came back, also a
// cancelled one, once and in any order; received() is what it brought. All calls come from the thread of the capture.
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

// IMPLEMENT: A USB driver other than libusb's, for a device that libusb cannot open. The SDK calls list(), open() with the
// place in that list and claim(); release() and close() end it. UsbCall::transferred is what bulk() and control() moved.
// streamTransport() gives a capture its stream; without one the device cannot be streamed from.
class UsbDeviceSystem {
 public:
  virtual ~UsbDeviceSystem() = default;
  virtual std::expected<std::vector<UsbDeviceRecord>, UsbCall> list() = 0;
  virtual UsbCall open(size_t listed) = 0;
  virtual UsbCall claim(uint8_t interfaceNumber) = 0;
  virtual void release(uint8_t interfaceNumber) = 0;
  virtual void close() = 0;
  virtual UsbLinkSpeed speed() = 0;
  virtual std::expected<UsbStrings, UsbCall> strings(size_t listed);
  virtual std::expected<std::string, UsbCall> string(UsbStringKind kind);
  virtual UsbCall bulk(uint8_t endpoint, std::span<uint8_t> data, uint32_t timeoutMs) = 0;
  virtual UsbCall control(const UsbSetup& setup, std::span<uint8_t> data, uint32_t timeoutMs) = 0;
  virtual UsbCall clearHalt(uint8_t endpoint) = 0;
  virtual std::unique_ptr<UsbStreamTransport> streamTransport([[maybe_unused]] uint8_t endpoint) { return nullptr; }
  virtual void* libusbContext() { return nullptr; }
  virtual void* libusbHandle() { return nullptr; }
};

using UsbDeviceSystemFactory = std::function<std::expected<std::unique_ptr<UsbDeviceSystem>, UsbCall>()>;

struct UsbPlace {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0;
  uint8_t bus = 0;
  uint8_t address = 0;
  std::vector<uint8_t> ports;
};

std::optional<size_t> listedAt(std::span<const UsbDeviceRecord> listed, const UsbPlace& place);

std::string usbDeviceId(uint8_t bus, std::span<const uint8_t> ports);

std::expected<std::vector<UsbDeviceRecord>, std::string> listUsbDevices();

std::expected<std::unique_ptr<UsbDeviceSystem>, UsbCall> makeLibusbDeviceSystem();

UsbDeviceSystemFactory setUsbDeviceSystems(UsbDeviceSystemFactory factory);

using UsbSecondOpen = std::function<std::optional<ExclusiveOpenResult>(const FoundUsbDevice& device)>;

UsbSecondOpen setUsbSecondOpen(UsbSecondOpen secondOpen);

UsbDeviceSystem* systemOf(const plugin::UsbDevice& device);

}
