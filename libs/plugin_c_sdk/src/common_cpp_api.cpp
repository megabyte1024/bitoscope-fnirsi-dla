/*
 * SPDX-License-Identifier: MIT
 */

#include "bitoscope_plugin_common_cpp.h"

namespace bitoscope::plugin {

void logFormatted(LogLevel level, std::string_view format, std::format_args args) noexcept {
  try {
    bitoscope_log(static_cast<int>(level), "%s", std::vformat(format, args).c_str());
  } catch (...) {
  }
}

}
