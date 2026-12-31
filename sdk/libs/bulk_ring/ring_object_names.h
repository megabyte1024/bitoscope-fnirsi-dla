/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <string>
#include <string_view>

#include "ring_layout.h"

namespace bitoscope::bulk_ring {

std::string systemErrorText(int error);

#if defined(_WIN32)
std::wstring systemObjectName(std::string_view name);
#else
struct ObjectPath {
  char text[kMaxNameLength + 2] = {};
};

ObjectPath systemObjectName(std::string_view name) noexcept;
#endif

}
