/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_signal_generator.h"

#include <format>
#include <optional>
#include <string>
#include <utility>

#include <capnp/message.h>

#include "ipc_capnp_boundary.h"
#include "ipc_capnp_values.h"
#include "signal_generator.capnp.h"

namespace bitoscope::ipc::siggen {

namespace {

namespace w = bitoscope::ipc::wire::siggen;
using detail::asData;
using detail::asText;

Waveform read(w::Waveform::Reader in) { return Waveform{detail::toString(in.getName()), detail::toBytes(in.getParams())}; }

}

std::expected<Bytes, std::string> encodeInfo(const SignalGeneratorInfo& info) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::SignalGeneratorInfo>();
    root.setNumChannels(info.numChannels);
    if (!info.supportedWaveforms.empty()) {
      auto names = root.initSupportedWaveforms(static_cast<unsigned>(info.supportedWaveforms.size()));
      for (unsigned i = 0; i < names.size(); ++i) names.set(i, asText(info.supportedWaveforms[i]));
    }
    root.setMinFrequencyMilliHz(info.minFrequencyMilliHz);
    root.setMaxFrequencyMilliHz(info.maxFrequencyMilliHz);
    root.setSupportsSynchronizedStart(info.supportsSynchronizedStart);
  });
}

std::expected<SignalGeneratorCommand, DecodeError> decodeCommand(std::span<const uint8_t> bytes) {
  SignalGeneratorCommand out;
  auto error = detail::readMessage(bytes, [&](capnp::MessageReader& reader) -> std::optional<DecodeError> {
    auto root = reader.getRoot<w::SignalGeneratorCommand>();
    switch (root.which()) {
      case w::SignalGeneratorCommand::NONE:
        return emptyUnion("siggen command holds no command");
      case w::SignalGeneratorCommand::START:
        out.action = StartOutput{read(root.getStart())};
        break;
      case w::SignalGeneratorCommand::STOP:
        out.action = StopOutput{};
        break;
      case w::SignalGeneratorCommand::CONFIGURE: {
        ConfigureOutput configure{read(root.getConfigure())};
        if (configure.waveform.name.empty()) return missingField("CONFIGURE names no waveform");
        out.action = std::move(configure);
        break;
      }
      default:
        return unknownMember("siggen command", static_cast<uint16_t>(root.which()));
    }
    out.channelMask = root.getChannelMask();
    if (out.channelMask == 0) return missingField("siggen command selects no channels");
    return std::nullopt;
  });
  if (error) return std::unexpected(std::move(*error));
  return out;
}

std::expected<SquareWaveParams, DecodeError> decodeSquare(std::span<const uint8_t> bytes) {
  SquareWaveParams out;
  auto error = detail::readMessage(bytes, [&](capnp::MessageReader& reader) -> std::optional<DecodeError> {
    auto root = reader.getRoot<w::SquareWaveParams>();
    out.frequencyMilliHz = root.getFrequencyMilliHz();
    out.dutyPercent = root.getDutyPercent();
    if (out.frequencyMilliHz == 0) return missingField("square wave has no frequency");
    return std::nullopt;
  });
  if (error) return std::unexpected(std::move(*error));
  return out;
}

}
