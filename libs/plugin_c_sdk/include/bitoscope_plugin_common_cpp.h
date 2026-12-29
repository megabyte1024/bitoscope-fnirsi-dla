/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <format>
#include <string_view>

#include "bitoscope_plugin_common.h"

namespace bitoscope::plugin {

enum class LogLevel : int {
  debug = BITOSCOPE_LOG_DEBUG,
  info = BITOSCOPE_LOG_INFO,
  warning = BITOSCOPE_LOG_WARNING,
  error = BITOSCOPE_LOG_ERROR,
};

void logFormatted(LogLevel level, std::string_view format, std::format_args args) noexcept;

template <typename... Args>
void log(LogLevel level, std::format_string<Args...> format, Args&&... args) noexcept {
  logFormatted(level, format.get(), std::make_format_args(args...));
}

}
