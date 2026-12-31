/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>

#include "bitoscope_driver_usb_access.h"

namespace bitoscope::plugin_c_sdk {

std::optional<ThreadCpu> currentThreadCpu();

}
