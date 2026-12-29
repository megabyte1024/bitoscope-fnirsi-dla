/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fnirsi {

struct UsbFingerprint {
  std::optional<std::string> manufacturer;
  std::optional<std::string> product;
  std::vector<uint8_t> bulkEndpoints;
  std::optional<std::string> serialNumber{};

  bool operator==(const UsbFingerprint&) const = default;
};

enum class UsbFingerprintKind { openFirmware, wchExample, withoutStrings, foreign };

UsbFingerprintKind classifyUsbFingerprint(const UsbFingerprint& seen);

std::vector<uint8_t> bulkEndpointsOfFirstInterface(std::span<const uint8_t> configuration);

using UsbDescriptorRead =
    std::function<std::expected<std::vector<uint8_t>, std::string>(uint8_t type, uint8_t index, uint16_t language)>;

std::expected<UsbFingerprint, std::string> readUsbFingerprint(const UsbDescriptorRead& read);

std::optional<uint16_t> firstUsbLanguageId(std::span<const uint8_t> descriptor);

std::optional<std::string> usbStringDescriptorText(std::span<const uint8_t> descriptor);

}
