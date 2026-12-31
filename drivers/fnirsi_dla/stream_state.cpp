/*
 * SPDX-License-Identifier: MIT
 */

#include "stream_state.h"

#include <format>

#include "numbers_as_text.h"


namespace fnirsi {

namespace {

using bitoscope::display_text::withThousands;

std::string faultName(uint8_t fault) {
  switch (fault) {
    case 1:
      return "FPGA block arrived with receive error";
    case 2:
      return "FPGA receive FIFO overflowed";
    case 3:
      return "FPGA block lost";
    case 4:
    case 5:
      return std::format("internal error of firmware (fault {})", fault);
    case 7:
      return "FPGA sample buffer overflowed, samples lost";
    case 8:
      return "analyzer memory check failed: unplug and replug analyzer";
    case 9:
      return "FPGA design has no packed or compressed mode";
    case 10:
      return "rate and input count exceed 2 Gbit/s";
    case 11:
      return "FPGA block number out of order, block lost or repeated";
    case 12:
      return "analyzer lost setting of this capture: start again";
    case 13:
      return "FPGA design does not fit: unplug and replug analyzer";
    case 14:
      return "link between FPGA and MCU lost acknowledgement of block: start again";
    case 15:
      return "FPGA sends no more blocks: start again; if that does not help, unplug and replug analyzer";
    default:
      return std::format("fault {}", fault);
  }
}

uint64_t littleEndian(std::span<const uint8_t> bytes) {
  uint64_t value = 0;
  for (size_t i = bytes.size(); i-- > 0;) value = value << 8 | bytes[i];
  return value;
}

}

std::expected<StreamState, std::string> parseStreamState(std::span<const uint8_t> reply) {
  if (reply.size() < kStreamStateBytes) {
    return std::unexpected(std::format("0a a3 reply has {} bytes, needs {}", reply.size(), kStreamStateBytes));
  }
  if (reply[0] != 0x0A || reply[1] != kStreamStateCommand) {
    return std::unexpected(std::format("reply to {:02x} {:02x}, not to 0a a3", reply[0], reply[1]));
  }
  if (reply[2] != 1) return std::unexpected(std::format("firmware answered 0a a3 with status {}", reply[2]));
  return StreamState{reply[3], littleEndian(reply.subspan(16, 8))};
}

std::string faultText(const StreamState& state) {
  if (state.fault == 0) return {};
  return std::format("DLA data path stopped at device byte {}: {}", withThousands(state.faultAt),
                     faultName(state.fault));
}

FaultReport endOfStreamFault(const StreamState& state, bool captureFailed) {
  if (state.fault == 0) return {};
  if (captureFailed) return {true, faultText(state)};
  return {false, std::format("DLA data path stopped at device byte {} after capture ended; captured samples complete. "
                             "Cause: {}",
                             withThousands(state.faultAt), faultName(state.fault))};
}

std::string faultCause(const StreamState& state) { return state.fault == 0 ? std::string() : faultName(state.fault); }

std::expected<void, std::string> stopOverControl(const ControlOut& control) {
  const auto sent = control(kVendorDeviceOut, kStreamStopCommand, 0, 0);
  if (!sent) return std::unexpected(std::format("stop over control endpoint failed: {}", sent.error()));
  return {};
}

std::expected<void, std::string> stopStreamOverControlFirst(
    bool overControl, const std::function<std::expected<void, std::string>()>& controlStop,
    const std::function<std::expected<void, std::string>()>& framedStop) {
  std::string controlFailure;
  if (overControl) {
    const auto viaControl = controlStop();
    if (viaControl) return {};
    controlFailure = viaControl.error();
  }
  const auto viaFrame = framedStop();
  if (viaFrame || controlFailure.empty()) return viaFrame;
  return std::unexpected(std::format("{}; {}", controlFailure, viaFrame.error()));
}

std::expected<std::vector<uint8_t>, std::string> askStreamStateOverControl(const ControlIn& control) {
  std::vector<uint8_t> reply(kStreamStateBytes, 0);
  const auto received = control(kVendorDeviceIn, kStreamStateCommand, 0, 0, reply);
  if (!received) return std::unexpected(std::format("stream state over control endpoint failed: {}", received.error()));
  reply.resize(*received);
  return reply;
}

}
