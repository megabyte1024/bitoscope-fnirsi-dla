/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace bitoscope::display_text {

std::string pathText(const std::filesystem::path& path);

std::filesystem::path pathOf(std::string_view utf8);

}
