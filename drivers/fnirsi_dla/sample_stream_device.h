/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>

#include "bitoscope_driver_usb_cpp.h"
#include "deadline.h"
#include "dla_model.h"
#include "frame_sender.h"
#include "overflow_advice.h"

namespace fnirsi {

class SampleStreamDevice : public FramedCommandSender {
 public:
  virtual void streamSamples(bitoscope::plugin::Sink& sink, const bitoscope::plugin::UsbStream& stream) = 0;
  virtual DlaUsbLink usbLink() const = 0;
  virtual bool numberedBlocks() const = 0;
  virtual uint16_t keptBlocks() const = 0;
  virtual std::optional<int32_t> appliedThresholdMillivolts() const = 0;
  [[nodiscard]] virtual std::expected<std::optional<int32_t>, std::string> appliedThresholdWhenReady(
      const Deadline& deadline) = 0;
  virtual std::optional<std::string> fpgaRefusal() const = 0;
  virtual uint8_t lastStreamFault() const = 0;
  virtual bool lastStreamLeftUsb() const = 0;
  virtual OverflowFacts lastOverflowFacts() const = 0;
  virtual void setOverflowCause(std::function<std::string(const OverflowFacts&)> cause) = 0;
  virtual std::optional<uint16_t> readFpgaRegister(uint16_t reg, const Deadline& deadline) = 0;
  [[nodiscard]] virtual std::expected<void, std::string> writeFpgaRegister(uint16_t reg, uint16_t value,
                                                                           const Deadline& deadline) = 0;
  [[nodiscard]] virtual std::expected<bool, std::string> cameBackToUsb(const Deadline& deadline) = 0;
  [[nodiscard]] virtual std::expected<void, std::string> stopStream() = 0;
};

}
