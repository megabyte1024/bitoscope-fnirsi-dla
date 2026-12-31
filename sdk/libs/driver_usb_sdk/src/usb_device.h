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
#include <string_view>
#include <vector>

#include "bitoscope_driver_usb_access.h"


namespace bitoscope::plugin_c_sdk {

enum class UsbOpenKind { shared, exclusive };

struct UsbPlatformRules {
  UsbOpenKind open = UsbOpenKind::shared;
  std::string_view permissionHint;
};

inline constexpr UsbPlatformRules kLinuxUsbRules{UsbOpenKind::shared, " (check udev rules)"};
inline constexpr UsbPlatformRules kWindowsUsbRules{UsbOpenKind::exclusive, ""};
inline constexpr UsbPlatformRules kOtherUsbRules{UsbOpenKind::shared, ""};

#if defined(_WIN32)
inline constexpr UsbPlatformRules kThisPlatformUsbRules = kWindowsUsbRules;
#elif defined(__linux__)
inline constexpr UsbPlatformRules kThisPlatformUsbRules = kLinuxUsbRules;
#else
inline constexpr UsbPlatformRules kThisPlatformUsbRules = kOtherUsbRules;
#endif

enum class UsbRefusal { busy, noPermission, other };

struct UsbOpenFailure {
  UsbRefusal refusal = UsbRefusal::other;
  std::string text;
};

std::string usbSubject(const UsbPlace& place);

UsbOpenFailure usbOpenFailureOf(const UsbCall& call, const UsbPlace& place, const UsbPlatformRules& rules);

UsbOpenFailure usbClaimFailureOf(const UsbCall& call, const UsbPlace& place);

class OpenedUsbDevice {
 public:
  OpenedUsbDevice(std::unique_ptr<UsbDeviceSystem> system, uint8_t claimedInterface);
  OpenedUsbDevice(const OpenedUsbDevice&) = delete;
  OpenedUsbDevice& operator=(const OpenedUsbDevice&) = delete;
  ~OpenedUsbDevice();

  UsbDeviceSystem& system() { return *system_; }

 private:
  std::unique_ptr<UsbDeviceSystem> system_;
  uint8_t claimedInterface_;
};

std::expected<std::unique_ptr<OpenedUsbDevice>, UsbOpenFailure> openUsbDevice(const UsbPlace& place,
                                                                              const UsbDeviceSystemFactory& factory,
                                                                              const UsbPlatformRules& rules);

std::expected<UsbStrings, UsbOpenFailure> usbStringsAt(const UsbPlace& place, const UsbDeviceSystemFactory& factory,
                                                       const UsbPlatformRules& rules);

}
