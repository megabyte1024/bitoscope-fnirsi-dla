/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include "bitoscope_driver_usb_cpp.h"
#include "usb_device.h"
#include "usb_fingerprint.h"
#include "usb_inventory.h"

namespace fnirsi::wch {

class WchRoute {
 public:
  virtual ~WchRoute() = default;
  virtual bool openedOnWch() const = 0;
  virtual bitoscope::plugin_c_sdk::UsbCall resetInEndpoint(uint8_t endpointAddress) = 0;
  virtual std::expected<std::vector<uint8_t>, std::string> descriptor([[maybe_unused]] uint8_t type,
                                                                      [[maybe_unused]] uint8_t index,
                                                                      [[maybe_unused]] uint16_t language) const {
    return std::unexpected(std::string("descriptor not read"));
  }
};

bool openedOnWch(const bitoscope::plugin::UsbDevice& device);

std::expected<UsbFingerprint, std::string> openedWchFingerprint(const bitoscope::plugin::UsbDevice& device);

std::expected<void, std::string> resetWchInEndpoint(const bitoscope::plugin::UsbDevice& device,
                                                    uint8_t endpointAddress);

std::optional<bitoscope::plugin_c_sdk::ExclusiveOpenResult> namedWchAnswer(
    std::optional<bitoscope::plugin_c_sdk::ExclusiveOpenResult> answer);

std::optional<bitoscope::plugin_c_sdk::ExclusiveOpenResult> wchSecondOpen(
    const bitoscope::plugin_c_sdk::FoundUsbDevice& device);

void useWchDriverWhereBound();

}
