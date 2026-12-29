/*
 * SPDX-License-Identifier: MIT
 */

#include "numbers_as_text.h"
#include "magnitude.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <format>
#include <limits>

namespace bitoscope::display_text {

namespace {

constexpr std::uint64_t kMost = (std::numeric_limits<std::uint64_t>::max)();
constexpr std::string_view kGrouping = "digits are grouped only with ' (1'000'000)";
constexpr std::string_view kSpaces = " \t\r\n";

bool isSpace(char c) { return kSpaces.contains(c); }

std::string_view trimmed(std::string_view text) {
  const std::size_t first = text.find_first_not_of(kSpaces);
  if (first == std::string_view::npos) return {};
  return text.substr(first, text.find_last_not_of(kSpaces) - first + 1);
}

struct Digits {
  std::string_view text;
  std::uint64_t base = 10;
};

constexpr std::uint64_t kNoDigit = 255;

std::uint64_t digitValue(char c) {
  if (c >= '0' && c <= '9') return static_cast<std::uint64_t>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<std::uint64_t>(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return static_cast<std::uint64_t>(c - 'A' + 10);
  return kNoDigit;
}

Digits digitsWithBase(std::string_view text) {
  if (text.starts_with("0x") || text.starts_with("0X")) return {text.substr(2), 16};
  if (text.ends_with('h') || text.ends_with('H')) return {text.substr(0, text.size() - 1), 16};
  if (text.starts_with("0b") || text.starts_with("0B")) return {text.substr(2), 2};
  return {text, 10};
}

std::unexpected<std::string> notWhole(std::string_view name, WrittenAs written) {
  const std::string_view examples = written == WrittenAs::AnyBase ? ", such as 63 or 0x3F" : "";
  return std::unexpected(std::format("{} must be whole number{}", name, examples));
}

}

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

std::string formatFrequencyRounded(std::uint64_t milliHz, unsigned maxDecimals) {
  struct Unit {
    std::uint64_t milliHz;
    unsigned decimals;
    const char* name;
  };
  static constexpr Unit kUnits[] = {{1'000'000'000'000, 12, "GHz"},
                                    {1'000'000'000, 9, "MHz"},
                                    {1'000'000, 6, "kHz"},
                                    {1'000, 3, "Hz"},
                                    {1, 0, "mHz"}};
  if (milliHz == 0) {
    return "0 Hz";
  }
  std::size_t u = 0;
  while (milliHz < kUnits[u].milliHz) {
    ++u;
  }
  for (;;) {
    const unsigned decimals = (std::min)(maxDecimals, kUnits[u].decimals);
    std::uint64_t step = kUnits[u].milliHz;
    for (unsigned i = 0; i < decimals; ++i) {
      step /= 10;
    }
    std::uint64_t q = milliHz / step;
    if ((milliHz % step) * 2 >= step) {
      ++q;
    }
    std::uint64_t thousand = 1000;
    for (unsigned i = 0; i < decimals; ++i) {
      thousand *= 10;
    }
    if (q >= thousand && u > 0) {
      --u;
      continue;
    }
    return std::format("{} {}", formatFixed(q, decimals), kUnits[u].name);
  }
}

std::string formatTime(std::uint64_t picoseconds) {
  struct Unit {
    std::uint64_t ps;
    unsigned decimals;
    const char* name;
  };
  static constexpr Unit kUnits[] = {
    {1'000'000'000'000, 12, "s"}, {1'000'000'000, 9, "ms"}, {1'000'000, 6, "us"}, {1'000, 3, "ns"}};
  if (picoseconds == 0) return "0 s";
  for (const Unit& unit : kUnits) {
    if (picoseconds >= unit.ps) return std::format("{} {}", formatFixed(picoseconds, unit.decimals), unit.name);
  }
  return std::format("{} ps", picoseconds);
}

std::string formatTimePs(std::int64_t picoseconds) {
  if (picoseconds >= 0) return formatTime(static_cast<std::uint64_t>(picoseconds));
  return std::format("-{}", formatTime(magnitudeOf(picoseconds)));
}

std::string formatExpectedTime(std::uint32_t seconds) {
  constexpr std::uint32_t kLongestInSeconds = 119;
  if (seconds <= kLongestInSeconds) return std::format("{} s", seconds);
  const std::uint64_t minutes = (std::uint64_t{seconds} + 59) / 60;
  return std::format("{} min", withThousands(minutes));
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

std::expected<TypedNumber, std::string> readNumber(std::string_view text, std::string_view name) {
  text = trimmed(text);
  if (text.empty()) return std::unexpected(std::format("{} is empty", name));
  TypedNumber number;
  if (text.front() == '-') {
    number.negative = true;
    text.remove_prefix(1);
  }
  bool space = false;
  std::size_t at = 0;
  for (; at < text.size(); ++at) {
    const char c = text[at];
    if (c == ',') {
      return std::unexpected(std::format("{} has ',': {}, decimal point is '.'", name, kGrouping));
    }
    if (isSpace(c)) {
      space = true;
      continue;
    }
    const bool digit = c >= '0' && c <= '9';
    if (!digit && c != '.' && c != '\'') break;
    if (space) return std::unexpected(std::format("{} has space inside number", name));
    if (c == '.') {
      if (number.point) return std::unexpected(std::format("{} has more than one decimal point", name));
      number.point = true;
    } else if (digit) {
      number.digits += c;
      if (number.point) ++number.decimals;
    }
  }
  number.unit = trimmed(text.substr(at));
  return number;
}

std::expected<std::uint64_t, NotWhole> timesPowerOfTen(const TypedNumber& number, int exponent) {
  std::string digits = number.digits;
  long long zeros = static_cast<long long>(exponent) - static_cast<long long>(number.decimals);
  for (; zeros < 0 && !digits.empty(); ++zeros) {
    if (digits.back() != '0') return std::unexpected(NotWhole::Finer);
    digits.pop_back();
  }
  std::uint64_t value = 0;
  const auto append = [&value](std::uint64_t digit) {
    if (value > (kMost - digit) / 10) return false;
    value = value * 10 + digit;
    return true;
  };
  for (const char c : digits) {
    if (!append(static_cast<std::uint64_t>(c - '0'))) return std::unexpected(NotWhole::TooLarge);
  }
  if (value == 0) return value;
  for (; zeros > 0; --zeros) {
    if (!append(0)) return std::unexpected(NotWhole::TooLarge);
  }
  return value;
}

std::expected<WholeNumber, std::string> readWholeNumber(std::string_view text, std::string_view name,
                                                        WrittenAs written) {
  text = trimmed(text);
  if (text.empty()) return std::unexpected(std::format("{} is empty", name));
  if (text.contains(',')) {
    return std::unexpected(std::format("{} has ',': {}, and number is whole", name, kGrouping));
  }
  WholeNumber number{.negative = text.front() == '-', .magnitude = 0};
  if (number.negative) text.remove_prefix(1);
  const Digits digits = written == WrittenAs::AnyBase ? digitsWithBase(text) : Digits{text, 10};
  bool any = false;
  for (const char c : digits.text) {
    if (c == '\'') continue;
    const std::uint64_t digit = digitValue(c);
    if (digit >= digits.base) return notWhole(name, written);
    any = true;
    if (number.magnitude && *number.magnitude > (kMost - digit) / digits.base) number.magnitude.reset();
    if (number.magnitude) number.magnitude = *number.magnitude * digits.base + digit;
  }
  if (!any) return notWhole(name, written);
  return number;
}

std::expected<std::uint64_t, std::string> parseCount(std::string_view text, std::string_view name,
                                                     std::uint64_t minimum, std::uint64_t maximum, WrittenAs written) {
  const auto number = readWholeNumber(text, name, written);
  if (!number) return std::unexpected(number.error());
  if (number->negative) return notWhole(name, written);
  if (!number->magnitude || *number->magnitude < minimum || *number->magnitude > maximum) {
    return std::unexpected(
        std::format("{} must be from {} to {}", name, withThousands(minimum), withThousands(maximum)));
  }
  return *number->magnitude;
}

}
