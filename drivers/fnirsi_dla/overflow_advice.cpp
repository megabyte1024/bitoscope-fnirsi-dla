/*
 * SPDX-License-Identifier: MIT
 */

#include "overflow_advice.h"

#include <array>
#include <format>
#include <optional>

#include "data_rate_limit.h"
#include "number_text.h"

namespace fnirsi {

namespace {

bool signalsTooBusy(const OverflowFacts& facts) {
  if (!facts.packed) return false;
  if (facts.deliveredSamples == 0) return true;
  const double packedBytesPerSecond =
      static_cast<double>(facts.deliveredBytes) * static_cast<double>(facts.rateHz) /
      static_cast<double>(facts.deliveredSamples);
  return packedBytesPerSecond >= static_cast<double>(kPackedBytesPerSecondAnalyzerMemoryCarries);
}

}

std::string sampleRateText(uint64_t hz) {
  struct Unit {
    uint64_t hz;
    const char* name;
  };
  constexpr std::array<Unit, 3> kUnits{{{1'000'000'000, "GS/s"}, {1'000'000, "MS/s"}, {1'000, "kS/s"}}};
  for (const Unit& unit : kUnits) {
    if (hz >= unit.hz && hz % unit.hz == 0) return std::format("{} {}", withThousands(hz / unit.hz), unit.name);
  }
  return std::format("{} S/s", withThousands(hz));
}

std::string overflowAdvice(const OverflowFacts& facts) {
  if (!signalsTooBusy(facts)) {
    return "computer did not take samples fast enough: start again, or choose lower sample rate or fewer inputs";
  }
  std::string advice = std::format(
      "sample rate {} is too high for these signals on {} inputs: choose lower sample rate or fewer inputs",
      sampleRateText(facts.rateHz), facts.inputs);
  if (const std::optional<uint64_t> always = rateCeilingHz(facts.inputs)) {
    advice += std::format("; {} works on {} inputs whatever signals do", sampleRateText(*always), facts.inputs);
  }
  return advice;
}

}
