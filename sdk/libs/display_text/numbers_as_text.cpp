/*
 * SPDX-License-Identifier: MIT
 */

#include "numbers_as_text.h"
#include "magnitude.h"

#include <bit>
#include <charconv>
#include <format>

namespace bitoscope::display_text {

std::string withThousands(std::uint64_t value) {
  const std::string digits = std::to_string(value);
  std::string out;
  for (std::size_t i = 0; i < digits.size(); ++i) {
    if (i != 0 && (digits.size() - i) % 3 == 0) {
      out += '\'';
    }
    out += digits[i];
  }
  return out;
}

std::string withThousandsSigned(std::int64_t value) {
  if (value >= 0) return withThousands(static_cast<std::uint64_t>(value));
  return std::format("-{}", withThousands(magnitudeOf(value)));
}

std::string formatFixed(std::uint64_t value, unsigned decimals) {
  std::string digits = std::to_string(value);
  if (digits.size() <= decimals) {
    digits.insert(0, decimals + 1 - digits.size(), '0');
  }
  const std::size_t point = digits.size() - decimals;
  std::string fraction = digits.substr(point);
  while (!fraction.empty() && fraction.back() == '0') {
    fraction.pop_back();
  }
  std::uint64_t whole = 0;
  std::from_chars(digits.data(), digits.data() + point, whole);
  std::string out = withThousands(whole);
  if (!fraction.empty()) {
    out += '.';
    out += fraction;
  }
  return out;
}

std::string formatFrequency(std::uint64_t milliHz) {
  struct Unit {
    std::uint64_t milliHz;
    unsigned decimals;
    const char* name;
  };
  static constexpr Unit kUnits[] = {
    {1'000'000'000'000, 12, "GHz"}, {1'000'000'000, 9, "MHz"}, {1'000'000, 6, "kHz"}, {1'000, 3, "Hz"}};
  if (milliHz == 0) {
    return "0 Hz";
  }
  for (const Unit& unit : kUnits) {
    if (milliHz >= unit.milliHz) {
      return std::format("{} {}", formatFixed(milliHz, unit.decimals), unit.name);
    }
  }
  return std::format("{} mHz", milliHz);
}

std::string channelNumbers(std::uint32_t channelMask) {
  std::string text;
  for (std::uint64_t left = channelMask; left != 0;) {
    const int first = std::countr_zero(left);
    const int end = first + std::countr_one(left >> first);
    const std::string run = end - first == 1 ? std::to_string(first) : std::format("{}-{}", first, end - 1);
    text += std::format("{}{}", text.empty() ? "" : ", ", run);
    left = left >> end << end;
  }
  return text;
}

std::string channelsText(std::uint32_t channelMask) {
  return std::format("channel{} {}", std::has_single_bit(channelMask) ? "" : "s", channelNumbers(channelMask));
}

}
