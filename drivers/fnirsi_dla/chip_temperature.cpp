/*
 * SPDX-License-Identifier: MIT
 */

#include "chip_temperature.h"

#include <format>

namespace fnirsi {

namespace {

constexpr int64_t kTenThousandthsPerCode = 4575;
constexpr int64_t kTenThousandthsAtCodeZero = -3'658'000;
constexpr int64_t kTenThousandths = 10'000;
constexpr int32_t kHotLimitCelsius = 70;
constexpr int32_t kColdLimitCelsius = 0;
constexpr uint16_t kLowestRealCode = 712;
constexpr uint16_t kHighestCode = 1023;
constexpr int kReads = 2;

}

int32_t boardCelsius(uint16_t code) {
  const int64_t scaled = kTenThousandthsPerCode * code + kTenThousandthsAtCodeZero;
  const int64_t half = scaled < 0 ? -kTenThousandths / 2 : kTenThousandths / 2;
  return static_cast<int32_t>((scaled + half) / kTenThousandths);
}

std::optional<std::string> chipTemperatureWarning(uint16_t code) {
  if (code >= kHotCode) {
    return std::format("analyzer chip at about {} \xC2\xB0" "C, above {} \xC2\xB0" "C: let analyzer cool down; capture kept",
                       boardCelsius(code), kHotLimitCelsius);
  }
  if (code < kColdCode) {
    return std::format("analyzer chip at about {} \xC2\xB0" "C, below {} \xC2\xB0" "C: captures may be unreliable; capture kept",
                       boardCelsius(code), kColdLimitCelsius);
  }
  return std::nullopt;
}

ChipTemperatureCheck checkChipTemperature(const std::function<std::optional<uint16_t>()>& readCode) {
  for (int read = 0; read < kReads; ++read) {
    const std::optional<uint16_t> code = readCode();
    if (code && *code >= kLowestRealCode && *code <= kHighestCode) return {chipTemperatureWarning(*code), false};
  }
  return {std::nullopt, true};
}

}
