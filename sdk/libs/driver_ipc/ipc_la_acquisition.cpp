/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_la_acquisition.h"

#include <format>
#include <optional>
#include <string>
#include <utility>

#include <capnp/message.h>

#include "ipc_capnp_boundary.h"
#include "ipc_capnp_values.h"
#include "la_acquisition.capnp.h"

namespace bitoscope::ipc::la {

namespace {

namespace w = bitoscope::ipc::wire::la;
using detail::asText;

std::optional<DecodeError> read(w::StartCapture::Reader in, StartCapture& out) {
  const auto mode = static_cast<uint16_t>(in.getMode());
  if (mode > static_cast<uint16_t>(AcquisitionMode::buffered)) {
    return DecodeError{DecodeErrorKind::unknownEnum,
                       std::format("unsupported acquisition mode {}: this build knows streaming (0) and buffered (1)",
                                   mode),
                       {},
                       0};
  }
  out.mode = static_cast<AcquisitionMode>(mode);
  out.sampleRateMilliHz = in.getSampleRateMilliHz();
  out.channelMask = in.getChannelMask();
  out.sampleLimit = in.getSampleLimit();
  out.captureId = in.getCaptureId();
  out.bulkRingName = detail::toString(in.getBulkRingName());
  if (out.sampleRateMilliHz == 0) return missingField("START has no sample rate");
  if (out.channelMask == 0) return missingField("START selects no channels");
  if (out.bulkRingName.empty()) {
    return missingField("START names no bulk ring: capture's samples travel only through ring host creates for it");
  }
  return std::nullopt;
}

}

std::expected<Bytes, std::string> encodeInfo(const LaAcquisitionInfo& info) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::LaAcquisitionInfo>();
    root.setNumChannels(info.numChannels);
    if (!info.supportedSampleRatesMilliHz.empty()) {
      auto rates = root.initSupportedSampleRatesMilliHz(static_cast<unsigned>(info.supportedSampleRatesMilliHz.size()));
      for (unsigned i = 0; i < rates.size(); ++i) rates.set(i, info.supportedSampleRatesMilliHz[i]);
    }
    root.setBulkRing(info.bulkRing);
    if (!info.rateCeilingsMilliHz.empty()) {
      auto ceilings = root.initRateCeilingsMilliHz(static_cast<unsigned>(info.rateCeilingsMilliHz.size()));
      for (unsigned i = 0; i < ceilings.size(); ++i) ceilings.set(i, info.rateCeilingsMilliHz[i]);
    }
    root.setDefaultSampleRateMilliHz(info.defaultSampleRateMilliHz);
    if (!info.channelPresets.empty()) {
      auto presets = root.initChannelPresets(static_cast<unsigned>(info.channelPresets.size()));
      for (unsigned i = 0; i < presets.size(); ++i) {
        const ChannelPreset& preset = info.channelPresets[i];
        presets[i].setChannel(preset.channel);
        if (!preset.name.empty()) presets[i].setName(asText(preset.name));
        if (!preset.colorId.empty()) presets[i].setColorId(asText(preset.colorId));
      }
    }
    if (!info.rateGroups.empty()) {
      auto groups = root.initRateGroups(static_cast<unsigned>(info.rateGroups.size()));
      for (unsigned i = 0; i < groups.size(); ++i) {
        groups[i].setChannelMask(info.rateGroups[i].channelMask);
        groups[i].setRateCeilingMilliHz(info.rateGroups[i].rateCeilingMilliHz);
      }
    }
  });
}

std::expected<Bytes, std::string> encodeEvent(const LaAcquisitionEvent& event) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::LaAcquisitionEvent>();
    const auto& ended = std::get<CaptureEnded>(event);
    auto out = root.initCaptureEnded();
    out.setCaptureId(ended.captureId);
    out.setReason(static_cast<w::EndReason>(static_cast<uint16_t>(ended.reason)));
    if (!ended.message.empty()) out.setMessage(asText(ended.message));
  });
}

std::expected<LaAcquisitionCommand, DecodeError> decodeCommand(std::span<const uint8_t> bytes) {
  LaAcquisitionCommand out;
  auto error = detail::readMessage(bytes, [&](capnp::MessageReader& reader) -> std::optional<DecodeError> {
    auto root = reader.getRoot<w::LaAcquisitionCommand>();
    switch (root.which()) {
      case w::LaAcquisitionCommand::NONE:
        return emptyUnion("la.acquisition command holds no command");
      case w::LaAcquisitionCommand::START: {
        StartCapture start;
        if (auto e = read(root.getStart(), start)) return e;
        out = std::move(start);
        return std::nullopt;
      }
      case w::LaAcquisitionCommand::STOP:
        out = StopCapture{};
        return std::nullopt;
    }
    return unknownMember("la.acquisition command", static_cast<uint16_t>(root.which()));
  });
  if (error) return std::unexpected(std::move(*error));
  return out;
}

}
