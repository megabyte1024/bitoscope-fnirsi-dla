/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <memory>

#include "bitoscope_driver_usb_access.h"
#include "bitoscope_driver_usb.h"
#include "usb_device.h"

struct bitoscope_usb_device {
  std::unique_ptr<bitoscope::plugin_c_sdk::OpenedUsbDevice> opened;
};

namespace bitoscope::plugin_c_sdk {

bitoscope_usb_device* adoptedUsbDevice(std::unique_ptr<OpenedUsbDevice> opened);

}
