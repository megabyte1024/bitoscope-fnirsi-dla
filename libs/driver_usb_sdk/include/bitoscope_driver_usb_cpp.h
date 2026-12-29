/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bitoscope_driver_cpp.h"
#include "bitoscope_driver_usb.h"

namespace bitoscope::plugin {

struct UsbLocation {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0;
  uint8_t bus = 0;
  uint8_t address = 0;
  std::vector<uint8_t> ports;
  bool operator==(const UsbLocation&) const = default;
};

Location toLocation(const UsbLocation& location);

std::optional<UsbLocation> usbLocationOf(const Location& location);

struct UsbNames {
  std::string manufacturer;
  std::string product;
};

std::expected<UsbNames, DeviceFailure> usbNamesOf(const FoundDevice& device);

enum class UsbSpeed : int {
  unknown = BITOSCOPE_USB_SPEED_UNKNOWN,
  low = BITOSCOPE_USB_SPEED_LOW,
  full = BITOSCOPE_USB_SPEED_FULL,
  high = BITOSCOPE_USB_SPEED_HIGH,
  super = BITOSCOPE_USB_SPEED_SUPER,
  superPlus = BITOSCOPE_USB_SPEED_SUPER_PLUS,
};

enum class UsbString : int {
  manufacturer = BITOSCOPE_USB_STRING_MANUFACTURER,
  product = BITOSCOPE_USB_STRING_PRODUCT,
  serialNumber = BITOSCOPE_USB_STRING_SERIAL_NUMBER,
};

struct UsbSetup {
  uint8_t requestType = 0;
  uint8_t request = 0;
  uint16_t value = 0;
  uint16_t index = 0;
};

struct UsbError {
  int status = BITOSCOPE_ERROR;
  std::string text;
  size_t transferred = 0;
};

class UsbDevice {
 public:
  static std::expected<UsbDevice, DeviceFailure> open(const FoundDevice& device);

  UsbDevice() = default;
  explicit UsbDevice(bitoscope_usb_device* device) : device_(device) {}
  UsbDevice(UsbDevice&& other) noexcept : device_(std::exchange(other.device_, nullptr)) {}
  UsbDevice& operator=(UsbDevice&& other) noexcept;
  UsbDevice(const UsbDevice&) = delete;
  UsbDevice& operator=(const UsbDevice&) = delete;
  ~UsbDevice() { close(); }

  void close();
  bool isOpen() const { return device_ != nullptr; }
  UsbSpeed speed() const;
  std::expected<std::string, UsbError> string(UsbString which);
  std::expected<size_t, UsbError> bulkOut(uint8_t endpoint, std::span<const uint8_t> data, uint32_t timeoutMs);
  std::expected<size_t, UsbError> bulkIn(uint8_t endpoint, std::span<uint8_t> data, uint32_t timeoutMs);
  std::expected<size_t, UsbError> control(const UsbSetup& setup, std::span<uint8_t> data, uint32_t timeoutMs);
  std::expected<void, UsbError> clearHalt(uint8_t endpoint);
  void* libusbContext() const;
  void* libusbHandle() const;

  bitoscope_usb_device* get() const { return device_; }

 private:
  bitoscope_usb_device* device_ = nullptr;
};

// IMPLEMENT: Why resume failed: refused, your device no longer holds the block (the capture fails, saying why); not
// refused, the request did not get through (the stream mends again).
struct UsbResumeFailure {
  bool refused = false;
  std::string why;
};

// IMPLEMENT: For a device that sends again from any block it still holds: bitoscope_usb_resend's fields of the same
// names (bitoscope_driver_usb.h), the functions as std::function's.
struct UsbResend {
  uint32_t blockBytes = 0;
  uint64_t memoryBytes = 0;
  std::function<bool(std::span<const uint8_t> block, uint64_t number)> check;
  std::function<std::expected<void, UsbResumeFailure>(uint64_t block)> resume;
  // IMPLEMENT: returns the bytes your device keeps; an error fails the capture with it as the reason.
  std::function<std::expected<uint64_t, std::string>(uint64_t postedBytes)> keepSent;
  // IMPLEMENT: optional: reopen your device into the UsbDevice the stream's `device` points to, then true; false: not
  // back yet; an error fails the capture with it as the reason.
  std::function<std::expected<bool, std::string>()> reopen;
  // IMPLEMENT: optional, as bitoscope_usb_mended_fn: why the stream broke and how long it was down.
  std::function<void(std::string_view cause, uint64_t downMs)> mended;
  std::vector<uint8_t> clearEndpoints;
};

// IMPLEMENT: How streamUsb() streams your device's bulk IN endpoint into the sink: bitoscope_usb_stream's fields of
// the same names (bitoscope_driver_usb.h), with `user` gone: the functions are std::function's.
struct UsbStream {
  UsbDevice* device = nullptr;  // IMPLEMENT: required: your device, as UsbDevice::open() gave it
  uint8_t endpoint = 0;
  // IMPLEMENT: started: an error fails the capture with it as the reason; stop: an error is logged as a warning.
  std::function<std::expected<void, std::string>()> started;
  std::function<std::expected<void, std::string>()> stop;
  // IMPLEMENT: optional, as bitoscope_usb_stalled_fn: why your device stopped sending, if it knows; empty: nothing.
  std::function<std::string()> stalled;
  bool drain = false;
  bool rawIo = false;
  // IMPLEMENT: optional, as bitoscope_usb_stream.wait_for_room: wait for ring room instead of failing.
  bool waitForRoom = false;
  uint64_t prerollSamples = 0;
  uint64_t lagLimitBytes = 0;
  std::string deviceName;
  // IMPLEMENT: optional, as bitoscope_usb_deliver_fn: every endpoint byte in order; true: go on, false: capture over;
  // an error fails the capture with it as the reason.
  std::function<std::expected<bool, std::string>(std::span<const uint8_t> bytes)> deliver;
  std::optional<UsbResend> resend;  // IMPLEMENT: optional, as bitoscope_usb_stream.resend
  bool keepCoreAwake = false;  // IMPLEMENT: optional, as bitoscope_usb_stream.keep_core_awake
  bool stopWhileReading = false;  // IMPLEMENT: optional, as bitoscope_usb_stream.stop_while_reading
};

void streamUsb(Sink& sink, const UsbStream& stream);

void addUsbStreamProperties(std::vector<PropertyNode>& properties);

// IMPLEMENT: One USB product your driver drives (bitoscope_usb_id); genericName is optional (empty: displayName), and
// so are manufacturer and product, the strings that tell your device from others with its USB id (empty: any).
struct UsbId {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0;
  std::string genericName;
  std::string manufacturer{};
  std::string product{};
};

Finder usbFinder(const std::vector<UsbId>& ids);

}
