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

#include "applied_threshold.h"
#include "bitoscope_driver_usb_cpp.h"
#include "capture_lock.h"
#include "deadline.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"
#include "sample_stream_device.h"

namespace fnirsi {

inline constexpr uint32_t kDefaultPrerollMs = 50;
inline constexpr uint32_t kMaxPrerollMs = 1000;
inline constexpr uint64_t kDeliveryLagLimitBytes = 80ull * 1024 * 1024;
inline constexpr uint64_t kBlockChunkBlocks = 64;

uint64_t prerollSamples(uint32_t preroll_ms, uint64_t hz);

bitoscope::plugin::LogicAnalyzerInfo dlaAnalyzerInfo(const DlaModel& model, DlaUsbLink link);

class DlaAnalyzer final : public bitoscope::plugin::LogicAnalyzer {
 public:
  DlaAnalyzer(const DlaModel& model, std::shared_ptr<SampleStreamDevice> device, DlaUsbDriver usb_driver,
              std::shared_ptr<CaptureLock> capture_lock, WaitClock clock = steadyWaitClock());

  std::expected<void, std::string> prepare(const bitoscope::plugin::Capture& capture,
                                           bitoscope::plugin::Sink& sink) override;
  std::expected<void, std::string> capture(const bitoscope::plugin::Capture& capture,
                                           bitoscope::plugin::Sink& sink) override;

 private:
  std::expected<void, std::string> startDevice();
  std::expected<void, std::string> sendStart();
  std::expected<void, std::string> stopDevice();

  DlaModel model_;
  std::shared_ptr<SampleStreamDevice> device_;
  DlaUsbDriver usb_driver_;
  std::shared_ptr<CaptureLock> capture_lock_;
  WaitClock clock_;
  std::array<uint8_t, kParameterSettingSize> parameter_setting_{};
  uint32_t recorded_mask_ = 0;
  bitoscope::plugin::UsbStream stream_;
  bool numbered_ = false;
  uint32_t device_channels_ = 0;
  uint64_t block_skip_bytes_ = 0;
  std::string started_line_;
  AppliedThreshold applied_threshold_;
  int32_t starting_threshold_millivolts_ = 0;
  bool commands_answered_ = false;
  bool stop_answered_ = false;
  std::atomic<bool> replug_needed_ = false;
};

}
