/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace fnirsi {

inline constexpr uint8_t kStreamStateCommand = 0xA3;
inline constexpr uint8_t kVendorDeviceIn = 0xC0;
inline constexpr uint8_t kVendorDeviceOut = 0x40;
inline constexpr size_t kStreamStateBytes = 24;
inline constexpr uint8_t kStreamStopCommand = 0xA4;
inline constexpr uint8_t kFaultSampleBufferOverflow = 7;

using ControlIn = std::function<std::expected<size_t, std::string>(uint8_t requestType, uint8_t request, uint16_t value,
                                                                    uint16_t index, std::span<uint8_t> data)>;
using ControlOut = std::function<std::expected<void, std::string>(uint8_t requestType, uint8_t request, uint16_t value,
                                                                  uint16_t index)>;

struct StreamState {
  uint8_t fault = 0;
  uint64_t faultAt = 0;
};

std::expected<StreamState, std::string> parseStreamState(std::span<const uint8_t> reply);

std::string faultText(const StreamState& state);

struct FaultReport {
  bool warning = false;
  std::string text;
};

FaultReport endOfStreamFault(const StreamState& state, bool captureFailed);
std::string faultCause(const StreamState& state);

std::expected<std::vector<uint8_t>, std::string> askStreamStateOverControl(const ControlIn& control);

std::expected<void, std::string> stopOverControl(const ControlOut& control);

std::expected<void, std::string> stopStreamOverControlFirst(
    bool overControl, const std::function<std::expected<void, std::string>()>& controlStop,
    const std::function<std::expected<void, std::string>()>& framedStop);

}
