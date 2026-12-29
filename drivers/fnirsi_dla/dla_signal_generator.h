/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "bitoscope_driver_usb_cpp.h"
#include "capture_lock.h"
#include "deadline.h"
#include "frame_sender.h"

namespace fnirsi {

inline constexpr uint32_t kSigGenOutputs = 4;
inline constexpr uint32_t kDefaultPwmFrequencyHz = 1000;
inline constexpr uint32_t kDefaultPwmDutyPercent = 50;
inline constexpr uint32_t kMinPwmFrequencyHz = 1;
inline constexpr uint32_t kMaxPwmFrequencyHz = 100'000'000;

uint64_t nearestPwmFrequencyHz(uint64_t wanted_hz);

std::vector<bitoscope::plugin::PropertyNode> dlaGeneratorProperties();

bitoscope::plugin::SignalGeneratorInfo dlaGeneratorInfo();

class DlaSignalGenerator final : public bitoscope::plugin::SignalGenerator {
 public:
  DlaSignalGenerator(std::shared_ptr<FramedCommandSender> device, std::shared_ptr<CaptureLock> capture_lock,
                     WaitClock clock = steadyWaitClock());

  std::expected<std::string, std::string> start(uint32_t channelMask,
                                                const bitoscope::plugin::Waveform& waveform) override;
  std::expected<std::string, std::string> stop(uint32_t channelMask) override;
  std::expected<std::string, std::string> configure(uint32_t channelMask,
                                                    const bitoscope::plugin::Waveform& waveform) override;

  std::expected<void, bitoscope::plugin::PropertyRefusal> applyProperties(
      std::span<const bitoscope::plugin::PropertyValue> values, bool capturing) override;

 private:
  struct Output {
    bool enabled = false;
    uint64_t frequency_hz = kDefaultPwmFrequencyHz;
    uint32_t duty_percent = kDefaultPwmDutyPercent;

    bool operator==(const Output&) const = default;
  };
  using Outputs = std::array<Output, kSigGenOutputs>;
  struct PutBack {
    std::vector<uint32_t> failed;
    std::string errors;
  };

  std::expected<std::vector<uint32_t>, std::string> portsOf(uint32_t channelMask) const;
  std::expected<std::optional<bitoscope::plugin::SquareWave>, std::string> squareOf(
      const bitoscope::plugin::Waveform& waveform) const;
  std::expected<void, std::string> send(uint32_t port, const Output& output, const Deadline& deadline);
  PutBack putBack(const std::vector<uint32_t>& ports, const Deadline& deadline);
  std::string realFrequencies(const std::vector<uint32_t>& ports) const;
  std::string rollBackStart(const std::vector<uint32_t>& started, uint32_t failedPort, const std::string& error,
                            const Deadline& deadline);

  std::shared_ptr<FramedCommandSender> device_;
  std::shared_ptr<CaptureLock> capture_lock_;
  WaitClock clock_;
  Outputs outputs_{};
  std::array<bool, kSigGenOutputs> needs_frame_{};
};

}
