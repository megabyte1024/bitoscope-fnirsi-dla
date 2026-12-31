/*
 * SPDX-License-Identifier: MIT
 */

#include "wch/wch_route.h"

#include <format>
#include <utility>

#include "wch/routed_device_system.h"
#include "wch/wch_device_system.h"

namespace fnirsi::wch {

namespace sdk = bitoscope::plugin_c_sdk;

bool openedOnWch(const bitoscope::plugin::UsbDevice& device) {
  const auto* route = dynamic_cast<const WchRoute*>(sdk::systemOf(device));
  return route != nullptr && route->openedOnWch();
}

bool keepsRequest(const bitoscope::plugin::UsbDevice& device) {
  auto* route = dynamic_cast<WchRoute*>(sdk::systemOf(device));
  return route != nullptr && route->keepsRequest();
}

std::expected<UsbFingerprint, std::string> openedWchFingerprint(const bitoscope::plugin::UsbDevice& device) {
  const sdk::UsbDeviceSystem* system = sdk::systemOf(device);
  if (system == nullptr) return std::unexpected(std::string("device not open"));
  const auto* route = dynamic_cast<const WchRoute*>(system);
  if (route == nullptr || !route->openedOnWch()) return std::unexpected(std::string("device is not on WCH driver"));
  return readUsbFingerprint([route](uint8_t type, uint8_t index, uint16_t language) {
    return route->descriptor(type, index, language);
  });
}

std::optional<sdk::ExclusiveOpenResult> namedWchAnswer(std::optional<sdk::ExclusiveOpenResult> answer) {
  if (answer && answer->outcome == sdk::ExclusiveOpenOutcome::failed) {
    answer->detail = std::format("WCH driver: {}", answer->detail);
  }
  return answer;
}

std::optional<sdk::ExclusiveOpenResult> wchSecondOpen(const sdk::FoundUsbDevice& device) {
  return namedWchAnswer(tryWindowsWchExclusiveOpen(device));
}

void useWchDriverWhereBound() {
#if defined(_WIN32)
  (void)sdk::setUsbDeviceSystems(makeDlaDeviceSystem);
  (void)sdk::setUsbSecondOpen(wchSecondOpen);
#endif
}

}
