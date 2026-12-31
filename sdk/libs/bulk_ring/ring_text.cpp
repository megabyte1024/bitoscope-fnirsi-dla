/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_text.h"

#include <format>

namespace bitoscope::bulk_ring {

std::string inQuotes(std::string_view name) { return std::format("\"{}\"", name); }

std::string hexId(uint64_t id) { return std::format("0x{:016x}", id); }

}
