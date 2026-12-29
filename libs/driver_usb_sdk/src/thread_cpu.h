/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>

namespace bitoscope::plugin_c_sdk {

struct ThreadCpu {
  uint64_t totalUs = 0;
  uint64_t kernelUs = 0;
};

std::optional<ThreadCpu> currentThreadCpu();

}
