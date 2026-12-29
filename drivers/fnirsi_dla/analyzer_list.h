/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <expected>
#include <functional>
#include <string>
#include <vector>

#include "bitoscope_driver_usb_cpp.h"

namespace fnirsi {

using AnalyzerList = std::function<std::expected<std::vector<bitoscope::plugin::FoundDevice>, std::string>()>;

}
