/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_properties.h"

#include <format>
#include <string>
#include <utility>

#include "ipc_capnp_values.h"
#include "ipc_properties_wire.h"

namespace bitoscope::ipc::props {

bool PropertyGroup::operator==(const PropertyGroup& other) const {
  return name == other.name && nodes == other.nodes;
}

namespace detail {

namespace {

namespace w = bitoscope::ipc::wire::props;
using ipc::detail::asText;

void build(w::Bound::Builder out, const Bound& in) {
  if (const auto* value = std::get_if<int64_t>(&in)) {
    out.setValue(*value);
  } else {
    out.setNone();
  }
}

void build(w::EnumItem::Builder out, const EnumItem& in) {
  if (const auto* name = std::get_if<std::string>(&in)) {
    out.setName(asText(*name));
  } else if (const auto* number = std::get_if<int64_t>(&in)) {
    out.setNumber(*number);
  }
}

void build(w::Property::Builder out, const Property& in) {
  if (!in.id.empty()) out.setId(asText(in.id));
  if (!in.name.empty()) out.setName(asText(in.name));
  if (!in.help.empty()) out.setHelp(asText(in.help));
  out.setChangeableDuringCapture(in.changeableDuringCapture);
  out.setUnit(static_cast<w::Unit>(static_cast<uint16_t>(in.unit)));
  auto type = out.getType();
  if (const auto* integer = std::get_if<IntegerSpec>(&in.type)) {
    auto spec = type.initInteger();
    build(spec.initMin(), integer->min);
    build(spec.initMax(), integer->max);
    spec.setDefaultValue(integer->defaultValue);
  } else if (const auto* decimal = std::get_if<DecimalSpec>(&in.type)) {
    auto spec = type.initDecimal();
    spec.setDigits(decimal->digits);
    build(spec.initMin(), decimal->min);
    build(spec.initMax(), decimal->max);
    spec.setDefaultValue(decimal->defaultValue);
  } else if (const auto* boolean = std::get_if<BooleanSpec>(&in.type)) {
    auto spec = type.initBoolean();
    spec.setDefaultValue(boolean->defaultValue);
    spec.setStyle(static_cast<w::BooleanStyle>(static_cast<uint16_t>(boolean->style)));
  } else if (const auto* enumeration = std::get_if<EnumerationSpec>(&in.type)) {
    auto spec = type.initEnumeration();
    if (!enumeration->items.empty()) {
      auto items = spec.initItems(static_cast<unsigned>(enumeration->items.size()));
      for (unsigned i = 0; i < items.size(); ++i) build(items[i], enumeration->items[i]);
    }
    spec.setDigits(enumeration->digits);
    spec.setDefaultIndex(enumeration->defaultIndex);
  }
}

void build(w::PropertyNode::Builder out, const PropertyNode& in) {
  if (const auto* group = std::get_if<PropertyGroup>(&in.node)) {
    auto g = out.initGroup();
    if (!group->name.empty()) g.setName(asText(group->name));
    if (!group->nodes.empty()) detail::build(g.initNodes(static_cast<unsigned>(group->nodes.size())), group->nodes);
  } else if (const auto* property = std::get_if<Property>(&in.node)) {
    build(out.initProperty(), *property);
  }
}

}

void build(capnp::List<w::PropertyNode>::Builder out, const std::vector<PropertyNode>& in) {
  for (unsigned i = 0; i < out.size(); ++i) build(out[i], in[i]);
}

std::optional<DecodeError> read(w::SetProperties::Reader in, SetProperties& out) {
  out.facet = ipc::detail::toString(in.getFacet());
  if (out.facet.empty()) return missingField("setProperties request names no facet");
  for (w::PropertyValue::Reader value : in.getValues()) {
    PropertyValue v;
    v.id = ipc::detail::toString(value.getId());
    switch (value.which()) {
      case w::PropertyValue::NONE:
        return missingField(std::format("value for {} holds nothing (its union is `none`)", describedId(v.id)));
      case w::PropertyValue::INTEGER:
        v.value = value.getInteger();
        break;
      case w::PropertyValue::BOOLEAN:
        v.value = value.getBoolean();
        break;
      case w::PropertyValue::ENUM_INDEX:
        v.value = EnumIndex{value.getEnumIndex()};
        break;
      default:
        v.value = UnknownMember{static_cast<uint16_t>(value.which())};
        break;
    }
    out.values.push_back(std::move(v));
  }
  return std::nullopt;
}

}

}
