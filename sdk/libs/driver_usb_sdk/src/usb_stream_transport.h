/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "bitoscope_driver_usb_access.h"


struct bitoscope_usb_device;

namespace bitoscope::plugin_c_sdk {

class UsbStreamTransports {
 public:
  virtual ~UsbStreamTransports() = default;

  virtual uint64_t nowMs() = 0;
  virtual void sleepMs(uint32_t ms) = 0;
  virtual std::unique_ptr<UsbStreamTransport> open(bitoscope_usb_device* device) = 0;
};

}
