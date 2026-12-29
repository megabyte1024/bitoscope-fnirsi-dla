/*
 * SPDX-License-Identifier: MIT
 */

#include "usb_inventory.h"

#include <algorithm>
#include <format>
#include <optional>

namespace bitoscope::plugin_c_sdk {

namespace {

bool sameAppearance(const UsbDeviceRecord& record, uint8_t bus, uint8_t address, std::span<const uint8_t> ports) {
  return record.bus == bus && record.address == address && std::ranges::equal(record.ports, ports);
}

bool namesStrings(const DeclaredUsbId& id) { return !id.manufacturer.empty() || !id.product.empty(); }

bool reportsNoStrings(const UsbStrings& strings) { return strings.manufacturer.empty() && strings.product.empty(); }

bool stringsMatch(const DeclaredUsbId& id, const UsbStrings& strings) {
  return (id.manufacturer.empty() || id.manufacturer == strings.manufacturer) &&
         (id.product.empty() || id.product == strings.product);
}

bool isDeviceDescriptorOf(const UsbDeviceRecord& record, std::span<const uint8_t> answer) {
  constexpr uint8_t kDeviceDescriptorBytes = 18;
  constexpr uint8_t kDeviceDescriptorType = 1;
  constexpr size_t kVendorIdAt = 8;
  constexpr size_t kProductIdAt = 10;
  const auto wordAt = [answer](size_t at) { return static_cast<uint16_t>(answer[at] | (answer[at + 1] << 8)); };
  return answer.size() == kDeviceDescriptorBytes && answer[0] == kDeviceDescriptorBytes &&
         answer[1] == kDeviceDescriptorType && wordAt(kVendorIdAt) == record.vendorId &&
         wordAt(kProductIdAt) == record.productId;
}

const DeclaredUsbId* declarationOf(const UsbDeviceRecord& record, std::span<const DeclaredUsbId> declared,
                                   const UsbStringReader& readStrings) {
  std::optional<std::expected<UsbStrings, std::string>> strings;
  for (const DeclaredUsbId& id : declared) {
    if (id.vendorId != record.vendorId || id.productId != record.productId) continue;
    if (!namesStrings(id)) return &id;
    if (!strings) {
      strings = readStrings ? readStrings(record) : std::unexpected(std::string("strings not read"));
    }
    if (!strings->has_value() || reportsNoStrings(**strings) || stringsMatch(id, **strings)) return &id;
  }
  return nullptr;
}

}

std::expected<UsbStrings, std::string> UsbBus::strings(const UsbDeviceRecord&) {
  return std::unexpected(std::string("strings not read"));
}

std::expected<UsbStrings, std::string> stringsWhileAnsweringRight(
    const UsbDeviceRecord& record, const UsbDeviceDescriptorAsk& askDeviceDescriptor,
    const std::function<std::expected<UsbStrings, std::string>()>& readStrings) {
  const auto answersRight = [&record, &askDeviceDescriptor]() -> std::expected<void, std::string> {
    const auto answer = askDeviceDescriptor();
    if (!answer) return std::unexpected(answer.error());
    if (!isDeviceDescriptorOf(record, *answer)) return std::unexpected(std::string("device answers with wrong bytes"));
    return {};
  };
  if (auto before = answersRight(); !before) return std::unexpected(std::move(before.error()));
  auto strings = readStrings();
  if (auto after = answersRight(); !after) return std::unexpected(std::move(after.error()));
  return strings;
}

std::string usbPortPath(uint8_t bus, std::span<const uint8_t> ports) {
  std::string path = std::format("{}-", bus);
  for (size_t i = 0; i < ports.size(); ++i) path += std::format("{}{}", i > 0 ? "." : "", ports[i]);
  return path;
}

std::string usbDeviceId(uint8_t bus, std::span<const uint8_t> ports) {
  return std::format("usb-{}", usbPortPath(bus, ports));
}

uint16_t usbAppearanceKey(uint8_t bus, uint8_t address) {
  constexpr unsigned kBitsPerByte = 8;
  return static_cast<uint16_t>((unsigned{bus} << kBitsPerByte) | unsigned{address});
}

std::vector<FoundUsbDevice> declaredDevices(std::span<const UsbDeviceRecord> records,
                                            std::span<const DeclaredUsbId> declared,
                                            const UsbStringReader& readStrings) {
  std::vector<FoundUsbDevice> found;
  for (const UsbDeviceRecord& record : records) {
    if (record.ports.empty()) continue;
    const DeclaredUsbId* declaration = declarationOf(record, declared, readStrings);
    if (declaration == nullptr) continue;
    FoundUsbDevice device;
    device.id = usbDeviceId(record.bus, record.ports);
    device.appearanceKey = usbAppearanceKey(record.bus, record.address);
    device.vendorId = record.vendorId;
    device.productId = record.productId;
    device.interfaceNumber = declaration->interfaceNumber;
    device.bus = record.bus;
    device.address = record.address;
    device.ports = record.ports;
    found.push_back(std::move(device));
  }
  return found;
}

std::expected<std::vector<FoundUsbDevice>, std::string> usbInventory(UsbBus& bus,
                                                                     std::span<const DeclaredUsbId> declared) {
  auto records = bus.enumerate();
  if (!records) return std::unexpected(std::move(records.error()));
  return declaredDevices(*records, declared,
                         [&bus](const UsbDeviceRecord& record) { return bus.strings(record); });
}

void UsbStringMemory::keepOnly(std::span<const UsbDeviceRecord> present) {
  std::lock_guard lock(mutex_);
  std::erase_if(known_, [present](const Known& known) {
    return std::ranges::none_of(present, [&known](const UsbDeviceRecord& record) {
      return sameAppearance(record, known.bus, known.address, known.ports);
    });
  });
}

std::expected<UsbStrings, std::string> UsbStringMemory::read(const UsbDeviceRecord& record,
                                                             const UsbStringReader& readStrings) {
  const auto knownHere = [this, &record] {
    return std::ranges::find_if(known_, [&record](const Known& known) {
      return sameAppearance(record, known.bus, known.address, known.ports);
    });
  };
  {
    std::lock_guard lock(mutex_);
    if (const auto known = knownHere(); known != known_.end()) return known->strings;
  }
  auto strings = readStrings(record);
  if (strings) {
    std::lock_guard lock(mutex_);
    if (knownHere() == known_.end()) known_.push_back(Known{record.bus, record.address, record.ports, *strings});
  }
  return strings;
}

std::expected<std::vector<FoundUsbDevice>, std::string> usbInventory(UsbBus& bus,
                                                                     std::span<const DeclaredUsbId> declared,
                                                                     UsbStringMemory& memory) {
  auto records = bus.enumerate();
  if (!records) return std::unexpected(std::move(records.error()));
  memory.keepOnly(*records);
  return declaredDevices(*records, declared, [&bus, &memory](const UsbDeviceRecord& record) {
    return memory.read(record, [&bus](const UsbDeviceRecord& asked) { return bus.strings(asked); });
  });
}

}
