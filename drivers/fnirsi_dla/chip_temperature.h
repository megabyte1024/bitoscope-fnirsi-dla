/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace fnirsi {

inline constexpr uint16_t kAdcAddressRegister = 0x00D8;
inline constexpr uint16_t kAdcValueRegister = 0x00D9;
inline constexpr uint16_t kAdcDieTemperature = 0x18;
inline constexpr uint16_t kHotCode = 953;
inline constexpr uint16_t kColdCode = 800;

int32_t boardCelsius(uint16_t code);

std::optional<std::string> chipTemperatureWarning(uint16_t code);

inline constexpr std::string_view kChipTemperatureUnreadable = "chip temperature could not be read";

struct ChipTemperatureCheck {
  std::optional<std::string> warning;
  bool unreadable = false;
};

ChipTemperatureCheck checkChipTemperature(const std::function<std::optional<uint16_t>()>& readCode);

}
