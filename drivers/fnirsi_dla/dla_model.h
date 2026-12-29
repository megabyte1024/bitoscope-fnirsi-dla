/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace fnirsi {

struct DlaModel {
  std::string_view device_name;
  std::string_view display_name;
  std::string_view open_firmware_usb_product;
  uint32_t inputs = 0;
  bool captures_with_vendor_firmware = false;
};

inline constexpr std::string_view kDlaFamilyName = "FNIRSI DLA";
inline constexpr std::string_view kDlaBootloaderDisplayName = "FNIRSI DLA (bootloader)";

enum class DlaUsbDriver { unnamed, winusb, wch };

enum class DlaUsbLink { usb2, usb3 };

inline constexpr std::string_view kWchReplugAdvice = "unplug and replug analyzer: WCH driver cannot recover it otherwise";
inline constexpr std::string_view kReplugAdvice = "unplug and replug analyzer";
inline constexpr std::string_view kNoLongerOpen = "analyzer is no longer open";
inline constexpr std::string_view kOpenAgainAdvice = "start capture to open analyzer again";

struct DlaIdentity {
  bool in_bootloader = false;
  std::string device_name;
  DlaUsbDriver usb_driver = DlaUsbDriver::unnamed;
  DlaUsbLink usb_link = DlaUsbLink::usb3;
};
inline constexpr DlaModel kDla16Plus{"DL16", "FNIRSI DLA-16 Plus", "DLA-16 Plus (open firmware)", 16, true};
inline constexpr DlaModel kDla32Plus{"DL32", "FNIRSI DLA-32 Plus", "DLA-32 Plus (open firmware)", 32, false};
inline constexpr std::array kDlaModels{kDla16Plus, kDla32Plus};
inline constexpr uint32_t kMostDlaInputs = std::ranges::max_element(kDlaModels, {}, &DlaModel::inputs)->inputs;

constexpr const DlaModel* dlaModelNamed(std::string_view device_name) {
  for (const DlaModel& model : kDlaModels) {
    if (model.device_name == device_name) return &model;
  }
  return nullptr;
}

constexpr std::string dlaDisplayName(std::string_view device_name) {
  if (const DlaModel* model = dlaModelNamed(device_name)) return std::string(model->display_name);
  std::string printable;
  for (const char c : device_name) printable.push_back(c >= ' ' && c <= '~' ? c : '?');
  return std::format("{} (model \"{}\")", kDlaFamilyName, printable);
}

constexpr std::string dlaListedName(std::string_view device_name, DlaUsbDriver usb_driver) {
  switch (usb_driver) {
    case DlaUsbDriver::winusb:
      return std::format("{} (WinUSB)", dlaDisplayName(device_name));
    case DlaUsbDriver::wch:
      return std::format("{} (WCH driver)", dlaDisplayName(device_name));
    case DlaUsbDriver::unnamed:
      break;
  }
  return dlaDisplayName(device_name);
}

}
