/*
 * SPDX-License-Identifier: MIT
 */

#include "usb_fingerprint.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>
#include <string_view>

#include "dla_model.h"
#include "fnirsi_protocol.h"

namespace fnirsi {

namespace {

constexpr std::array<std::string_view, 2> kWchExampleProducts{"WCH USB3.0 DEVICE ", "WCH USB2.0 DEVICE "};
constexpr std::array<uint8_t, 14> kAnalyzerLayout{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                                  0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87};
constexpr std::array<uint8_t, 3> kBootloaderLayout{0x02, 0x81, 0x82};

constexpr uint8_t kInterfaceDescriptor = 4;
constexpr uint8_t kEndpointDescriptor = 5;
constexpr uint8_t kTransferTypeMask = 0x03;
constexpr uint8_t kBulkTransfer = 0x02;
constexpr size_t kInterfaceNumberAt = 2;
constexpr size_t kAlternateSettingAt = 3;
constexpr size_t kEndpointAddressAt = 2;
constexpr size_t kEndpointAttributesAt = 3;
constexpr size_t kEndpointDescriptorBytes = 7;
constexpr size_t kInterfaceDescriptorBytes = 9;
constexpr size_t kDescriptorHeaderBytes = 2;

bool isWchExampleProduct(const std::optional<std::string>& product) {
  return product && std::ranges::find(kWchExampleProducts, std::string_view(*product)) != kWchExampleProducts.end();
}

bool isOpenFirmwareProduct(const std::optional<std::string>& product) {
  return product && std::ranges::contains(kDlaModels, std::string_view(*product), &DlaModel::open_firmware_usb_product);
}

bool hasKnownLayout(std::vector<uint8_t> endpoints) {
  std::ranges::sort(endpoints);
  return std::ranges::equal(endpoints, kAnalyzerLayout) || std::ranges::equal(endpoints, kBootloaderLayout);
}

}

namespace {

constexpr uint8_t kUsbStringDescriptorType = 3;

std::optional<std::span<const uint8_t>> stringDescriptorBody(std::span<const uint8_t> descriptor) {
  if (descriptor.size() < 2 || descriptor[1] != kUsbStringDescriptorType) return std::nullopt;
  const size_t length = descriptor[0];
  if (length < 2 || length % 2 != 0 || length > descriptor.size()) return std::nullopt;
  return descriptor.subspan(2, length - 2);
}

void appendUtf8(std::string& out, uint32_t code) {
  if (code < 0x80) {
    out.push_back(static_cast<char>(code));
  } else if (code < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (code >> 6)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
  } else if (code < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (code >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (code >> 18)));
    out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
  }
}

}

std::optional<uint16_t> firstUsbLanguageId(std::span<const uint8_t> descriptor) {
  const auto body = stringDescriptorBody(descriptor);
  if (!body || body->size() < 2) return std::nullopt;
  return static_cast<uint16_t>((*body)[0] | ((*body)[1] << 8));
}

std::optional<std::string> usbStringDescriptorText(std::span<const uint8_t> descriptor) {
  const auto body = stringDescriptorBody(descriptor);
  if (!body) return std::nullopt;
  std::string text;
  for (size_t i = 0; i + 1 < body->size(); i += 2) {
    uint32_t code = static_cast<uint32_t>((*body)[i] | ((*body)[i + 1] << 8));
    if (code >= 0xD800 && code < 0xDC00 && i + 3 < body->size()) {
      const uint32_t low = static_cast<uint32_t>((*body)[i + 2] | ((*body)[i + 3] << 8));
      if (low >= 0xDC00 && low < 0xE000) {
        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        i += 2;
      }
    }
    appendUtf8(text, code);
  }
  return text;
}

UsbFingerprintKind classifyUsbFingerprint(const UsbFingerprint& seen) {
  if (seen.manufacturer == kOpenFirmwareUsbManufacturer && isOpenFirmwareProduct(seen.product)) {
    return UsbFingerprintKind::openFirmware;
  }
  if (!hasKnownLayout(seen.bulkEndpoints)) return UsbFingerprintKind::foreign;
  if (seen.manufacturer == kUsbManufacturer && isWchExampleProduct(seen.product)) {
    return UsbFingerprintKind::wchExample;
  }
  if (!seen.manufacturer && !seen.product) return UsbFingerprintKind::withoutStrings;
  return UsbFingerprintKind::foreign;
}

std::vector<uint8_t> bulkEndpointsOfFirstInterface(std::span<const uint8_t> configuration) {
  std::vector<uint8_t> endpoints;
  bool inFirstInterface = false;
  size_t at = 0;
  while (at + kDescriptorHeaderBytes <= configuration.size()) {
    const size_t length = configuration[at];
    if (length < kDescriptorHeaderBytes || at + length > configuration.size()) break;
    const auto descriptor = configuration.subspan(at, length);
    if (descriptor[1] == kInterfaceDescriptor && length >= kInterfaceDescriptorBytes) {
      inFirstInterface = descriptor[kInterfaceNumberAt] == 0 && descriptor[kAlternateSettingAt] == 0;
    } else if (descriptor[1] == kEndpointDescriptor && length >= kEndpointDescriptorBytes && inFirstInterface &&
               (descriptor[kEndpointAttributesAt] & kTransferTypeMask) == kBulkTransfer) {
      endpoints.push_back(descriptor[kEndpointAddressAt]);
    }
    at += length;
  }
  return endpoints;
}

namespace {

std::optional<std::string> readUsbSerialNumber(const UsbDescriptorRead& read, uint8_t index,
                                               std::optional<uint16_t> language) {
  if (!language) {
    const auto languages = read(kUsbStringDescriptorType, 0, 0);
    if (!languages) return std::nullopt;
    language = firstUsbLanguageId(*languages);
    if (!language) return std::nullopt;
  }
  const auto descriptor = read(kUsbStringDescriptorType, index, *language);
  if (!descriptor) return std::nullopt;
  return usbStringDescriptorText(*descriptor);
}

}

std::expected<UsbFingerprint, std::string> readUsbFingerprint(const UsbDescriptorRead& read) {
  constexpr uint8_t kDeviceDescriptorType = 1;
  constexpr uint8_t kConfigurationDescriptorType = 2;
  constexpr size_t kDeviceDescriptorBytes = 18;
  constexpr size_t kManufacturerIndexAt = 14;
  constexpr size_t kProductIndexAt = 15;
  constexpr size_t kSerialIndexAt = 16;
  const auto device = read(kDeviceDescriptorType, 0, 0);
  if (!device) return std::unexpected(device.error());
  if (device->size() < kDeviceDescriptorBytes || (*device)[1] != kDeviceDescriptorType) {
    return std::unexpected(std::string("device descriptor is malformed"));
  }
  const uint8_t manufacturerIndex = (*device)[kManufacturerIndexAt];
  const uint8_t productIndex = (*device)[kProductIndexAt];
  const uint8_t serialIndex = (*device)[kSerialIndexAt];
  UsbFingerprint seen;
  std::optional<uint16_t> language;
  if (manufacturerIndex != 0 || productIndex != 0) {
    const auto languages = read(kUsbStringDescriptorType, 0, 0);
    if (!languages) return std::unexpected(languages.error());
    language = firstUsbLanguageId(*languages);
    if (!language) return std::unexpected(std::string("device lists no string language"));
    for (const auto& [index, text] : {std::pair{manufacturerIndex, &seen.manufacturer},
                                      std::pair{productIndex, &seen.product}}) {
      if (index == 0) continue;
      const auto descriptor = read(kUsbStringDescriptorType, index, *language);
      if (!descriptor) return std::unexpected(descriptor.error());
      *text = usbStringDescriptorText(*descriptor);
      if (!*text) return std::unexpected(std::format("string descriptor {} is malformed", index));
    }
  }
  const auto configuration = read(kConfigurationDescriptorType, 0, 0);
  if (!configuration) return std::unexpected(configuration.error());
  seen.bulkEndpoints = bulkEndpointsOfFirstInterface(*configuration);
  if (serialIndex != 0) seen.serialNumber = readUsbSerialNumber(read, serialIndex, language);
  return seen;
}

}
