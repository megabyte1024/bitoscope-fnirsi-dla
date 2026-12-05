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
#include "frame_sender.h"

namespace fnirsi {

enum class EndpointResetOutcome { notAttempted, done, failed };

struct EndpointReset {
  EndpointResetOutcome outcome = EndpointResetOutcome::notAttempted;
  std::string failure;
};

class SampleStreamDevice : public FramedCommandSender {
 public:
  virtual void streamSamples(bitoscope::plugin::Sink& sink, const bitoscope::plugin::UsbStream& stream) = 0;
  virtual EndpointReset endpointResetAfterStream() const { return {}; }
  virtual bool packedCapable() const { return false; }
  virtual std::optional<int32_t> appliedThresholdMillivolts() const { return std::nullopt; }
  virtual std::optional<std::string> fpgaRefusal() const { return std::nullopt; }
  virtual uint8_t lastStreamFault() const { return 0; }
  virtual void setOverflowCause([[maybe_unused]] std::function<std::string()> cause) {}
  virtual std::optional<uint16_t> readFpgaRegister([[maybe_unused]] uint16_t reg) { return std::nullopt; }
  [[nodiscard]] virtual std::expected<void, std::string> stopStream() {
    return sendFramed(FramedCommand::kStop, buildStopPayload());
  }
};

}
