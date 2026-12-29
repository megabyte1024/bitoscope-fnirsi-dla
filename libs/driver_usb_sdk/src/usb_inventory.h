/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace bitoscope::plugin_c_sdk {

struct DeclaredUsbId {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0;
  std::string manufacturer{};
  std::string product{};
};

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

class UsbBus {
 public:
  virtual ~UsbBus() = default;
  virtual std::expected<std::vector<UsbDeviceRecord>, std::string> enumerate() = 0;
  virtual ExclusiveOpenResult tryExclusiveOpen(const FoundUsbDevice& device) = 0;
  virtual std::expected<UsbStrings, std::string> strings(const UsbDeviceRecord& record);
};

using UsbStringReader = std::function<std::expected<UsbStrings, std::string>(const UsbDeviceRecord& record)>;

using UsbDeviceDescriptorAsk = std::function<std::expected<std::vector<uint8_t>, std::string>()>;

std::expected<UsbStrings, std::string> stringsWhileAnsweringRight(
    const UsbDeviceRecord& record, const UsbDeviceDescriptorAsk& askDeviceDescriptor,
    const std::function<std::expected<UsbStrings, std::string>()>& readStrings);

std::string usbPortPath(uint8_t bus, std::span<const uint8_t> ports);

std::string usbDeviceId(uint8_t bus, std::span<const uint8_t> ports);

uint16_t usbAppearanceKey(uint8_t bus, uint8_t address);

std::vector<FoundUsbDevice> declaredDevices(std::span<const UsbDeviceRecord> records,
                                            std::span<const DeclaredUsbId> declared,
                                            const UsbStringReader& readStrings = {});

std::expected<std::vector<FoundUsbDevice>, std::string> usbInventory(UsbBus& bus,
                                                                     std::span<const DeclaredUsbId> declared);

class UsbStringMemory {
 public:
  void keepOnly(std::span<const UsbDeviceRecord> present);
  std::expected<UsbStrings, std::string> read(const UsbDeviceRecord& record, const UsbStringReader& readStrings);

 private:
  struct Known {
    uint8_t bus = 0;
    uint8_t address = 0;
    std::vector<uint8_t> ports;
    UsbStrings strings;
  };

  std::mutex mutex_;
  std::vector<Known> known_;
};

std::expected<std::vector<FoundUsbDevice>, std::string> usbInventory(UsbBus& bus,
                                                                     std::span<const DeclaredUsbId> declared,
                                                                     UsbStringMemory& memory);

}
