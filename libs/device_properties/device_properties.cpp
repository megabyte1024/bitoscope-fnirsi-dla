/*
 * SPDX-License-Identifier: MIT
 */

#include "device_properties.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "numbers_as_text.h"
#include "magnitude.h"

namespace bitoscope::device_properties {

namespace props = bitoscope::ipc::props;

std::string_view unitSymbol(props::Unit unit) {
  switch (unit) {
    case props::Unit::none: return "";
    case props::Unit::volt: return "V";
    case props::Unit::second: return "s";
    case props::Unit::hertz: return "Hz";
    case props::Unit::percent: return "%";
    case props::Unit::samples: return "S";
  }
  return "";
}

namespace {

std::optional<int64_t> boundValue(const props::Bound& bound) {
  if (const auto* v = std::get_if<int64_t>(&bound)) return *v;
  return std::nullopt;
}

constexpr std::array<std::pair<std::string_view, int>, 7> kPrefixLetters = {{
    {"p", -12}, {"n", -9}, {"u", -6}, {"m", -3}, {"k", 3}, {"M", 6}, {"G", 9}}};

std::optional<int> prefixExponent(char c) {
  for (const auto& [letter, exp] : kPrefixLetters) {
    if (letter.front() == c) return exp;
  }
  return std::nullopt;
}

std::string formatExactDecimal(int64_t raw, int scale) {
  uint64_t magnitude = display_text::magnitudeOf(raw);
  for (; scale < 0; ++scale) magnitude *= 10;
  return std::format("{}{}", raw < 0 ? "-" : "", display_text::formatFixed(magnitude, static_cast<unsigned>(scale)));
}

std::expected<int, std::string> parseUnitSuffix(std::string_view rest, props::Unit unit,
                                                std::string_view propertyName) {
  const std::string_view symbol = unitSymbol(unit);
  const auto matches = [&](std::string_view remainder) { return remainder.empty() || remainder == symbol; };
  if (matches(rest)) return 0;
  if (!rest.empty()) {
    if (const auto exp = prefixExponent(rest.front())) {
      if (matches(rest.substr(1))) return *exp;
    }
  }
  if (symbol.empty()) {
    return std::unexpected(std::format("\"{}\": '{}' takes no unit or prefix", propertyName, rest));
  }
  return std::unexpected(
      std::format("\"{}\": '{}' is not recognized prefix or unit (expected {}, "
                  "optionally with p/n/u/m/k/M/G)",
                  propertyName, rest, symbol));
}

std::expected<int64_t, std::string> parseNumericText(std::string_view text, props::Unit unit,
                                                      uint32_t digits, std::string_view propertyName) {
  const auto number = display_text::readNumber(text, std::format("\"{}\"", propertyName));
  if (!number) return std::unexpected(number.error());
  if (number->digits.empty()) {
    return std::unexpected(std::format("\"{}\": '{}' is not number", propertyName, text));
  }
  const auto prefixExp = parseUnitSuffix(number->unit, unit, propertyName);
  if (!prefixExp) return std::unexpected(prefixExp.error());
  const auto magnitude = display_text::timesPowerOfTen(*number, *prefixExp + static_cast<int>(digits));
  if (!magnitude && magnitude.error() == display_text::NotWhole::Finer) {
    return std::unexpected(std::format(
        "\"{}\": '{}' is finer than its {} digit(s); it is never rounded", propertyName, text, digits));
  }
  const uint64_t most = uint64_t{std::numeric_limits<int64_t>::max()} + (number->negative ? 1 : 0);
  if (!magnitude || *magnitude > most) {
    return std::unexpected(std::format("\"{}\": '{}' is too large to represent", propertyName, text));
  }
  return static_cast<int64_t>(number->negative ? 0 - *magnitude : *magnitude);
}

std::string formatNumeric(int64_t raw, uint32_t propertyDigits, props::Unit unit) {
  const std::string_view symbol = unitSymbol(unit);
  if (unit == props::Unit::none) {
    return formatExactDecimal(raw, static_cast<int>(propertyDigits));
  }
  if (raw == 0) {
    return std::format("{} {}", formatExactDecimal(0, static_cast<int>(propertyDigits)), symbol);
  }

  const uint64_t magnitude = display_text::magnitudeOf(raw);
  const int numDigits = static_cast<int>(std::to_string(magnitude).size());

  static constexpr std::array<std::pair<std::string_view, int>, 8> kCandidates = {
      {{"G", 9}, {"M", 6}, {"k", 3}, {"", 0}, {"m", -3}, {"u", -6}, {"n", -9}, {"p", -12}}};
  for (const auto& [prefixSymbol, exp] : kCandidates) {
    if (numDigits > static_cast<int>(propertyDigits) + exp) {
      const int scale = static_cast<int>(propertyDigits) + exp;
      return std::format("{} {}{}", formatExactDecimal(raw, scale), prefixSymbol, symbol);
    }
  }
  const int scale = static_cast<int>(propertyDigits) - 12;
  return std::format("{} p{}", formatExactDecimal(raw, scale), symbol);
}

std::optional<bool> parseBoolean(std::string_view text) {
  std::string lower(text);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static constexpr std::array<std::string_view, 5> kTrue = {"on", "true", "1", "enable", "yes"};
  static constexpr std::array<std::string_view, 5> kFalse = {"off", "false", "0", "disable", "no"};
  for (const auto s : kTrue) {
    if (lower == s) return true;
  }
  for (const auto s : kFalse) {
    if (lower == s) return false;
  }
  return std::nullopt;
}

std::string withPath(const std::string& path, const std::string& name) {
  return path.empty() ? std::format("\"{}\"", name) : std::format("{} > \"{}\"", path, name);
}

std::expected<void, std::string> checkTypeSpec(const std::string& path, const std::string& name,
                                                const props::PropertyType& type) {
  return std::visit(
      [&](const auto& spec) -> std::expected<void, std::string> {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec>) {
          if (std::holds_alternative<props::UnknownMember>(spec.min) ||
              std::holds_alternative<props::UnknownMember>(spec.max)) {
            return std::unexpected(
                std::format("{}: has limit of kind this build does not recognize", withPath(path, name)));
          }
          const auto mn = boundValue(spec.min);
          const auto mx = boundValue(spec.max);
          if (mn && mx && *mn > *mx) {
            return std::unexpected(std::format("{}: its minimum is above its maximum", withPath(path, name)));
          }
          return {};
        } else if constexpr (std::is_same_v<T, props::DecimalSpec>) {
          if (spec.digits > 18) {
            return std::unexpected(std::format("{}: {} digits exceeds 18, most that int64 holds exactly",
                                               withPath(path, name), spec.digits));
          }
          if (std::holds_alternative<props::UnknownMember>(spec.min) ||
              std::holds_alternative<props::UnknownMember>(spec.max)) {
            return std::unexpected(
                std::format("{}: has limit of kind this build does not recognize", withPath(path, name)));
          }
          const auto mn = boundValue(spec.min);
          const auto mx = boundValue(spec.max);
          if (mn && mx && *mn > *mx) {
            return std::unexpected(std::format("{}: its minimum is above its maximum", withPath(path, name)));
          }
          return {};
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          return {};
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          if (spec.digits > 18) {
            return std::unexpected(std::format("{}: {} digits exceeds 18, most that int64 holds exactly",
                                               withPath(path, name), spec.digits));
          }
          if (spec.items.empty()) {
            return std::unexpected(std::format("{}: has no items", withPath(path, name)));
          }
          for (size_t i = 0; i < spec.items.size(); ++i) {
            const auto& item = spec.items[i];
            if (std::holds_alternative<props::UnknownMember>(item)) {
              return std::unexpected(std::format("{}: item {} is kind this build does not recognize",
                                                 withPath(path, name), i));
            }
            if (const auto* s = std::get_if<std::string>(&item); s != nullptr && s->empty()) {
              return std::unexpected(std::format("{}: item {} has empty name", withPath(path, name), i));
            }
          }
          return {};
        } else {
          return std::unexpected(
              std::format("{}: has property type this build does not recognize", withPath(path, name)));
        }
      },
      type);
}

std::expected<void, std::string> checkNodes(const std::vector<PropertyNode>& nodes, const std::string& path,
                                            std::set<std::string>& seenIds) {
  for (const PropertyNode& n : nodes) {
    if (std::holds_alternative<props::UnknownMember>(n.node)) {
      return std::unexpected(std::format(
          "{}: node of kind this build does not recognize", path.empty() ? std::string("(top level)") : path));
    }
    if (const auto* group = std::get_if<PropertyGroup>(&n.node)) {
      if (group->name.empty()) {
        return std::unexpected(
            std::format("{}: group has empty name", path.empty() ? std::string("(top level)") : path));
      }
      const std::string childPath = path.empty() ? group->name : std::format("{} > {}", path, group->name);
      if (auto r = checkNodes(group->nodes, childPath, seenIds); !r.has_value()) return r;
      continue;
    }
    const auto& property = std::get<Property>(n.node);
    if (property.id.empty()) {
      return std::unexpected(std::format("{}: has empty id", withPath(path, property.name)));
    }
    if (property.name.empty()) {
      return std::unexpected(
          std::format("{}: property \"{}\" has empty name", path.empty() ? std::string("(top level)") : path,
                     property.id));
    }
    if (!seenIds.insert(property.id).second) {
      return std::unexpected(
          std::format("property id \"{}\" is used more than once, at {}", property.id, withPath(path, property.name)));
    }
    if (auto r = checkTypeSpec(path, property.name, property.type); !r.has_value()) return r;
  }
  return {};
}

}

std::expected<PropertyValue, std::string> effectiveDefault(const Property& property) {
  return std::visit(
      [&](const auto& spec) -> std::expected<PropertyValue, std::string> {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec> || std::is_same_v<T, props::DecimalSpec>) {
          int64_t value = spec.defaultValue;
          if (const auto mn = boundValue(spec.min); mn.has_value() && value < *mn) value = *mn;
          if (const auto mx = boundValue(spec.max); mx.has_value() && value > *mx) value = *mx;
          return PropertyValue{property.id, value};
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          return PropertyValue{property.id, spec.defaultValue};
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          uint32_t index = spec.defaultIndex;
          if (index >= spec.items.size()) index = 0;
          return PropertyValue{property.id, props::EnumIndex{index}};
        } else {
          return std::unexpected(
              std::format("\"{}\": has property type this build does not recognize", property.name));
        }
      },
      property.type);
}

std::expected<void, std::string> checkValue(const Property& property, const PropertyValue& value,
                                            bool capturing) {
  auto rangeCheck = [&](int64_t v, uint32_t digits, const props::Bound& min,
                       const props::Bound& max) -> std::expected<void, std::string> {
    if (const auto mn = boundValue(min); mn.has_value() && v < *mn) {
      return std::unexpected(std::format("\"{}\": {} is below minimum, {}", property.name,
                                         formatNumeric(v, digits, property.unit),
                                         formatNumeric(*mn, digits, property.unit)));
    }
    if (const auto mx = boundValue(max); mx.has_value() && v > *mx) {
      return std::unexpected(std::format("\"{}\": {} is above maximum, {}", property.name,
                                         formatNumeric(v, digits, property.unit),
                                         formatNumeric(*mx, digits, property.unit)));
    }
    return {};
  };

  auto typeResult = std::visit(
      [&](const auto& spec) -> std::expected<void, std::string> {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec>) {
          const auto* v = std::get_if<int64_t>(&value.value);
          if (v == nullptr) {
            return std::unexpected(std::format("\"{}\": expects integer value", property.name));
          }
          return rangeCheck(*v, 0, spec.min, spec.max);
        } else if constexpr (std::is_same_v<T, props::DecimalSpec>) {
          const auto* v = std::get_if<int64_t>(&value.value);
          if (v == nullptr) {
            return std::unexpected(std::format("\"{}\": expects decimal value", property.name));
          }
          return rangeCheck(*v, spec.digits, spec.min, spec.max);
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          if (!std::holds_alternative<bool>(value.value)) {
            return std::unexpected(std::format("\"{}\": expects boolean value", property.name));
          }
          return {};
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          const auto* idx = std::get_if<props::EnumIndex>(&value.value);
          if (idx == nullptr) {
            return std::unexpected(std::format("\"{}\": expects one of its enumeration items", property.name));
          }
          if (idx->index >= spec.items.size()) {
            return std::unexpected(std::format("\"{}\": item {} does not exist ({} item(s))", property.name,
                                               idx->index, spec.items.size()));
          }
          if (std::holds_alternative<props::UnknownMember>(spec.items[idx->index])) {
            return std::unexpected(std::format("\"{}\": item {} is kind this build does not recognize",
                                               property.name, idx->index));
          }
          return {};
        } else {
          return std::unexpected(
              std::format("\"{}\": has property type this build does not recognize", property.name));
        }
      },
      property.type);
  if (!typeResult.has_value()) return typeResult;

  if (capturing && !property.changeableDuringCapture) {
    return std::unexpected(std::format("\"{}\" cannot change during capture", property.name));
  }
  return {};
}

std::expected<void, std::string> checkTree(const std::vector<PropertyNode>& nodes) {
  std::set<std::string> seenIds;
  return checkNodes(nodes, "", seenIds);
}

std::expected<PropertyValue, std::string> parseValue(const Property& property, std::string_view text) {
  return std::visit(
      [&](const auto& spec) -> std::expected<PropertyValue, std::string> {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec>) {
          const auto v = parseNumericText(text, property.unit, 0, property.name);
          if (!v.has_value()) return std::unexpected(v.error());
          return PropertyValue{property.id, *v};
        } else if constexpr (std::is_same_v<T, props::DecimalSpec>) {
          const auto v = parseNumericText(text, property.unit, spec.digits, property.name);
          if (!v.has_value()) return std::unexpected(v.error());
          return PropertyValue{property.id, *v};
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          const auto v = parseBoolean(text);
          if (!v.has_value()) {
            return std::unexpected(std::format(
                "\"{}\": '{}' is not on/off, true/false, 1/0, enable/disable or yes/no", property.name, text));
          }
          return PropertyValue{property.id, *v};
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          for (size_t i = 0; i < spec.items.size(); ++i) {
            if (const auto* s = std::get_if<std::string>(&spec.items[i]); s != nullptr && *s == text) {
              return PropertyValue{property.id, props::EnumIndex{static_cast<uint32_t>(i)}};
            }
          }
          const auto number = parseNumericText(text, property.unit, spec.digits, property.name);
          if (number.has_value()) {
            for (size_t i = 0; i < spec.items.size(); ++i) {
              if (const auto* n = std::get_if<int64_t>(&spec.items[i]); n != nullptr && *n == *number) {
                return PropertyValue{property.id, props::EnumIndex{static_cast<uint32_t>(i)}};
              }
            }
            return std::unexpected(
                std::format("\"{}\": '{}' does not match any of its items", property.name, text));
          }
          return std::unexpected(
              std::format("\"{}\": '{}' is not one of its items by name or by number", property.name, text));
        } else {
          return std::unexpected(
              std::format("\"{}\": has property type this build does not recognize", property.name));
        }
      },
      property.type);
}

std::expected<std::string, std::string> formatValue(const Property& property, const PropertyValue& value) {
  return std::visit(
      [&](const auto& spec) -> std::expected<std::string, std::string> {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec>) {
          const auto* v = std::get_if<int64_t>(&value.value);
          if (v == nullptr) return std::unexpected(std::format("\"{}\": not integer value", property.name));
          return formatNumeric(*v, 0, property.unit);
        } else if constexpr (std::is_same_v<T, props::DecimalSpec>) {
          const auto* v = std::get_if<int64_t>(&value.value);
          if (v == nullptr) return std::unexpected(std::format("\"{}\": not decimal value", property.name));
          return formatNumeric(*v, spec.digits, property.unit);
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          const auto* v = std::get_if<bool>(&value.value);
          if (v == nullptr) return std::unexpected(std::format("\"{}\": not boolean value", property.name));
          if (spec.style == props::BooleanStyle::enableDisable) {
            return std::string(*v ? "enabled" : "disabled");
          }
          return std::string(*v ? "on" : "off");
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          const auto* idx = std::get_if<props::EnumIndex>(&value.value);
          if (idx == nullptr || idx->index >= spec.items.size()) {
            return std::unexpected(std::format("\"{}\": not one of its enumeration items", property.name));
          }
          const auto& item = spec.items[idx->index];
          if (const auto* s = std::get_if<std::string>(&item)) return *s;
          if (const auto* n = std::get_if<int64_t>(&item)) return formatNumeric(*n, spec.digits, property.unit);
          return std::unexpected(std::format("\"{}\": item {} is kind this build does not recognize",
                                             property.name, idx->index));
        } else {
          return std::unexpected(
              std::format("\"{}\": has property type this build does not recognize", property.name));
        }
      },
      property.type);
}

const Property* findProperty(const std::vector<PropertyNode>& nodes, std::string_view id) {
  for (const PropertyNode& n : nodes) {
    if (const auto* p = std::get_if<Property>(&n.node)) {
      if (p->id == id) return p;
    } else if (const auto* g = std::get_if<PropertyGroup>(&n.node)) {
      if (const Property* found = findProperty(g->nodes, id)) return found;
    }
  }
  return nullptr;
}

namespace {
void collectListing(const std::vector<PropertyNode>& nodes, const std::string& path,
                    std::vector<PropertyListing>& out) {
  for (const PropertyNode& n : nodes) {
    if (const auto* p = std::get_if<Property>(&n.node)) {
      out.push_back(PropertyListing{path, p});
    } else if (const auto* g = std::get_if<PropertyGroup>(&n.node)) {
      const std::string childPath = path.empty() ? g->name : std::format("{} > {}", path, g->name);
      collectListing(g->nodes, childPath, out);
    }
  }
}
}

std::vector<PropertyListing> listProperties(const std::vector<PropertyNode>& nodes) {
  std::vector<PropertyListing> out;
  collectListing(nodes, "", out);
  return out;
}

std::expected<std::vector<PropertyValue>, std::string> readSettings(
    const std::vector<PropertyNode>& nodes, const std::map<std::string, std::string>& settings) {
  std::vector<PropertyValue> values;
  values.reserve(settings.size());
  for (const auto& [id, text] : settings) {
    const std::string typed = std::format("{}={}: ", id, text);
    const Property* property = findProperty(nodes, id);
    if (property == nullptr) {
      std::string ids;
      for (const PropertyListing& listed : listProperties(nodes)) {
        ids += std::format("{}{}", ids.empty() ? "" : ", ", listed.property->id);
      }
      return std::unexpected(std::format(
          "{}no property has id '{}'; {}", typed, id,
          ids.empty() ? std::string("this device lists no properties") : std::format("ids are: {}", ids)));
    }
    auto value = parseValue(*property, text);
    if (!value.has_value()) return std::unexpected(typed + value.error());
    constexpr bool capturing = false;
    if (auto allowed = checkValue(*property, *value, capturing); !allowed.has_value()) {
      return std::unexpected(typed + allowed.error());
    }
    values.push_back(std::move(*value));
  }
  return values;
}

}
