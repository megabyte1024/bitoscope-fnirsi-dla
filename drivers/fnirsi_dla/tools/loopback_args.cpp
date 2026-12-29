/*
 * SPDX-License-Identifier: MIT
 */

#include "loopback_args.h"

namespace fnirsi::tools {

LoopbackAsk loopbackArgsAsk(std::span<const char* const> args) {
  if (args.empty()) return LoopbackAsk::check;
  const std::string_view first = args.front();
  return args.size() == 1 && (first == "--help" || first == "-h") ? LoopbackAsk::help : LoopbackAsk::unknown;
}

}
