/*
 * SPDX-License-Identifier: MIT
 */

#include "path_text.h"

namespace bitoscope::display_text {

std::string pathText(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return {text.begin(), text.end()};
}

}
