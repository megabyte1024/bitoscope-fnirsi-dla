/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>

#include "ipc_messages.h"

namespace bitoscope::host {

struct OpenedDevice {
  ipc::DeviceInfo device;
  std::string pluginVersion{};
  uint64_t opening = 0;
  bool operator==(const OpenedDevice&) const = default;
};

struct OpenRefusal {
  std::string message;
  ipc::UnavailableReason unavailable = ipc::UnavailableReason::none;
  bool driverEnded = false;
};

}
