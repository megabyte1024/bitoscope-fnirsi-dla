/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace bitoscope::bulk_ring {

std::string inQuotes(std::string_view name);

std::string hexId(uint64_t id);

}
