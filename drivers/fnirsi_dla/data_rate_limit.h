/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "dla_model.h"

namespace fnirsi {

inline constexpr uint64_t kMaxDataRateBitsPerSecond = 2'000'000'000;
inline constexpr uint64_t kMaxUsb2DataRateBitsPerSecond = 320'000'000;

constexpr uint64_t maxDataRateBitsPerSecond(DlaUsbLink link) {
  return link == DlaUsbLink::usb2 ? kMaxUsb2DataRateBitsPerSecond : kMaxDataRateBitsPerSecond;
}

std::string rateCeilingReason(uint32_t inputs, DlaUsbLink link);

std::optional<uint64_t> rateCeilingHz(uint32_t selected_channels, uint32_t inputs, DlaUsbLink link);

}
