/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bitoscope_driver_usb_cpp.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"
#include "sample_stream_device.h"

namespace fnirsi {

inline constexpr uint32_t kDefaultPrerollMs = 50;
inline constexpr uint32_t kMaxPrerollMs = 1000;
inline constexpr uint64_t kDeliveryLagLimitBytes = 80ull * 1024 * 1024;

inline constexpr uint32_t kDlaChannels = 16;

uint64_t prerollSamples(uint32_t preroll_ms, uint64_t hz);

bitoscope::plugin::LogicAnalyzerInfo dlaAnalyzerInfo(bool packed_capable);

class DlaAnalyzer final : public bitoscope::plugin::LogicAnalyzer {
 public:
  DlaAnalyzer(std::shared_ptr<SampleStreamDevice> device, DlaUsbDriver usb_driver);

  std::expected<void, std::string> prepare(const bitoscope::plugin::Capture& capture,
                                           bitoscope::plugin::Sink& sink) override;
  std::expected<void, std::string> capture(const bitoscope::plugin::Capture& capture,
                                           bitoscope::plugin::Sink& sink) override;

 private:
  std::expected<void, std::string> startDevice();
  std::expected<void, std::string> stopDevice();

  std::shared_ptr<SampleStreamDevice> device_;
  DlaUsbDriver usb_driver_;
  std::array<uint8_t, kParameterSettingSize> parameter_setting_{};
  std::array<uint8_t, kSimpleTriggerSize> simple_trigger_{};
  bitoscope::plugin::UsbStream stream_;
  bool packed_ = false;
  uint32_t packed_lanes_ = 0;
  uint64_t capture_rate_hz_ = 0;
  uint32_t capture_inputs_ = 0;
  uint64_t packed_skip_steps_ = 0;
  std::vector<uint32_t> packed_kept_;
  std::string started_line_;
  std::optional<int32_t> settled_threshold_millivolts_;
  bool start_attempted_ = false;
  int32_t starting_threshold_millivolts_ = 0;
  bool commands_answered_ = false;
  bool stop_answered_ = false;
  std::atomic<bool> replug_needed_ = false;
};

}
