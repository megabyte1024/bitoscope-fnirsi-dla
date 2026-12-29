/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <string>

namespace fnirsi {

uint32_t paddedChannelCount(uint32_t selected, uint32_t inputs);

std::expected<uint32_t, std::string> recordedChannelMask(uint32_t user_mask, uint32_t inputs);

}
