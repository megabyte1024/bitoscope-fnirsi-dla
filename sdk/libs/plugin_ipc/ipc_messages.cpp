/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_messages.h"

#include <format>
#include <optional>
#include <string>
#include <utility>

#include <capnp/message.h>

#include "envelope.capnp.h"
#include "ipc_capnp_values.h"
#include "ipc_envelope_wire.h"
#include "ipc_properties_wire.h"

namespace bitoscope::ipc {

namespace {

namespace w = bitoscope::ipc::wire;
using detail::asData;
using detail::asText;
using detail::toBytes;

void build(w::Version::Builder out, const Version& in) {
  out.setMajor(in.major);
  out.setMinor(in.minor);
}

template <typename Init>
void buildTexts(const std::vector<std::string>& in, Init init) {
  if (in.empty()) return;
  auto list = init(static_cast<unsigned>(in.size()));
  for (unsigned i = 0; i < in.size(); ++i) list.set(i, asText(in[i]));
}

void build(w::FacetInfo::Builder out, const FacetInfo& in) {
  if (!in.name.empty()) out.setName(asText(in.name));
  build(out.initVersion(), in.version);
  if (!in.info.empty()) out.setInfo(asData(in.info));
  buildTexts(in.capabilities, [&](unsigned n) { return out.initCapabilities(n); });
  if (!in.unusable.empty()) out.setUnusable(asText(in.unusable));
  if (!in.majors.empty()) {
    auto majors = out.initMajors(static_cast<unsigned>(in.majors.size()));
    for (unsigned i = 0; i < in.majors.size(); ++i) majors.set(i, in.majors[i]);
  }
  if (!in.properties.empty()) {
    props::detail::build(out.initProperties(static_cast<unsigned>(in.properties.size())), in.properties);
  }
}

void build(w::DeviceInfo::Builder out, const DeviceInfo& in) {
  if (!in.id.empty()) out.setId(asText(in.id));
  if (!in.name.empty()) out.setName(asText(in.name));
  if (!in.facets.empty()) {
    auto facets = out.initFacets(static_cast<unsigned>(in.facets.size()));
    for (unsigned i = 0; i < in.facets.size(); ++i) build(facets[i], in.facets[i]);
  }
  if (!in.serialNumber.empty()) out.setSerialNumber(asText(in.serialNumber));
  out.setUnavailable(static_cast<w::UnavailableReason>(static_cast<uint16_t>(in.unavailable)));
  if (!in.unavailableDetail.empty()) out.setUnavailableDetail(asText(in.unavailableDetail));
  out.setIdentified(in.identified);
}

void buildBody(w::Envelope::Builder root, const HandshakeReply& in) {
  auto out = root.initHandshakeReply();
  out.setAccepted(in.accepted);
  out.setMajor(in.major);
  out.setMinor(in.minor);
  if (!in.message.empty()) out.setMessage(asText(in.message));
  build(out.initDevice(), in.device);
  out.setUnavailable(static_cast<w::UnavailableReason>(static_cast<uint16_t>(in.unavailable)));
  if (!in.pluginVersion.empty()) out.setPluginVersion(asText(in.pluginVersion));
}

void buildBody(w::Envelope::Builder root, const FacetReply& in) {
  auto out = root.initFacetReply();
  out.setOk(in.ok);
  if (!in.message.empty()) out.setMessage(asText(in.message));
  if (!in.payload.empty()) out.setPayload(asData(in.payload));
  if (!in.refusedProperty.empty()) out.setRefusedProperty(asText(in.refusedProperty));
}

void buildBody(w::Envelope::Builder root, const FacetEvent& in) {
  auto out = root.initFacetEvent();
  if (!in.facet.empty()) out.setFacet(asText(in.facet));
  if (!in.payload.empty()) out.setPayload(asData(in.payload));
}

void buildBody(w::Envelope::Builder root, const LogEvent& in) {
  auto out = root.initLogEvent();
  out.setLevel(static_cast<w::LogLevel>(static_cast<uint16_t>(in.level)));
  if (!in.message.empty()) out.setMessage(asText(in.message));
  if (!in.source.empty()) out.setSource(asText(in.source));
}

void buildBody(w::Envelope::Builder root, const DeviceList& in) {
  auto out = root.initDeviceList();
  if (!in.devices.empty()) {
    auto devices = out.initDevices(static_cast<unsigned>(in.devices.size()));
    for (unsigned i = 0; i < in.devices.size(); ++i) build(devices[i], in.devices[i]);
  }
  out.setSupportsWatch(in.supportsWatch);
  if (!in.driverName.empty()) out.setDriverName(asText(in.driverName));
  if (!in.pluginVersion.empty()) out.setPluginVersion(asText(in.pluginVersion));
}

void buildBody(w::Envelope::Builder root, const DeviceListed& in) {
  build(root.initDeviceListed().initDevice(), in.device);
}

void buildBody(w::Envelope::Builder root, const DeviceDetached& in) {
  auto out = root.initDeviceDetached();
  if (!in.id.empty()) out.setId(asText(in.id));
  if (!in.reason.empty()) out.setReason(asText(in.reason));
}

void buildBody(w::Envelope::Builder root, const WatchFailed& in) {
  auto out = root.initWatchFailed();
  if (!in.reason.empty()) out.setReason(asText(in.reason));
}

void buildBody(w::Envelope::Builder root, const OpenProgress& in) {
  auto out = root.initOpenProgress();
  out.setCode(static_cast<w::OpenProgressCode>(static_cast<uint16_t>(in.code)));
  if (!in.detail.empty()) out.setDetail(asText(in.detail));
}

void buildBody(w::Envelope::Builder root, const Refusal& in) {
  auto out = root.initRefusal();
  if (!in.message.empty()) out.setMessage(asText(in.message));
}

std::optional<DecodeError> read(capnp::List<w::FacetRequest>::Reader in, std::vector<FacetRequest>& out) {
  out.reserve(in.size());
  for (w::FacetRequest::Reader request : in) {
    FacetRequest value{detail::toString(request.getName()), request.getMinMajor(), request.getMaxMajor()};
    if (value.name.empty()) return missingField("requested facet has no name");
    if (value.maxMajor != 0 && value.minMajor > value.maxMajor) {
      return missingField(std::format("handshake's request for {}: {}'s version range is empty (minMajor {} > maxMajor {})",
                                 value.name, value.name, value.minMajor, value.maxMajor));
    }
    out.push_back(std::move(value));
  }
  return std::nullopt;
}

std::optional<DecodeError> readBody(w::Envelope::Reader root, HostBody& body) {
  const uint64_t requestId = root.getRequestId();
  switch (root.which()) {
    case w::Envelope::NONE:
      return emptyUnion("envelope holds no message");
    case w::Envelope::HANDSHAKE: {
      if (auto error = needsRequestId(requestId, "handshake")) return error;
      auto in = root.getHandshake();
      Handshake out{in.getMinMajor(), in.getMaxMajor(), in.getMinor(), {}};
      if (auto error = read(in.getRequestedFacets(), out.requestedFacets)) return error;
      if (out.maxMajor == 0) return missingField("handshake offers no protocol version (maxMajor is 0)");
      if (out.minMajor > out.maxMajor) {
        return missingField(std::format("handshake's version range is empty (minMajor {} > maxMajor {})", out.minMajor,
                                   out.maxMajor));
      }
      body = std::move(out);
      return std::nullopt;
    }
    case w::Envelope::FACET_COMMAND: {
      if (auto error = needsRequestId(requestId, "facet command")) return error;
      auto in = root.getFacetCommand();
      FacetCommand out{detail::toString(in.getFacet()), toBytes(in.getPayload())};
      if (out.facet.empty()) return missingField("facet command names no facet");
      body = std::move(out);
      return std::nullopt;
    }
    case w::Envelope::SET_PROPERTIES: {
      if (auto error = needsRequestId(requestId, "setProperties request")) return error;
      props::SetProperties out;
      if (auto error = props::detail::read(root.getSetProperties(), out)) return error;
      body = std::move(out);
      return std::nullopt;
    }
    case w::Envelope::LIST_AGAIN: {
      body = ListAgain{};
      return std::nullopt;
    }
    default:
      return unknownMessage("host", static_cast<uint16_t>(root.which()));
  }
}

}

std::expected<Frame, std::string> encodeFrame(const PluginMessage& message) {
  return detail::encodeEnvelope(message, [](w::Envelope::Builder root, const auto& body) { buildBody(root, body); });
}

std::expected<HostMessage, DecodeError> decodeHostMessage(std::span<const uint8_t> bytes) {
  return detail::decodeEnvelope<HostMessage>(bytes, readBody);
}

}
