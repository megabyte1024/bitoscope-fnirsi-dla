/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "analyzer_list.h"
#include "bitoscope_driver_usb_cpp.h"
#include "update_transport.h"

namespace fnirsi {

struct ReopenTiming {
  std::chrono::milliseconds give_up{15'000};
  std::chrono::milliseconds retry{250};
};

using ReopenSleep = std::function<void(std::chrono::milliseconds)>;

using UsbForeignCheck = std::function<bool(bitoscope::plugin::UsbDevice&)>;

class UsbUpdateTransport final : public UpdateTransport {
 public:
  UsbUpdateTransport(bitoscope::plugin::UsbDevice device, bitoscope::plugin::FoundDevice unit, AnalyzerList candidates,
                     UsbForeignCheck is_foreign, ReopenTiming timing = {}, ReopenSleep sleep = nullptr);

  TransferResult writeCommand(std::span<const uint8_t> packet, uint32_t timeout_ms) override;
  TransferResult readReply(std::span<uint8_t> reply, uint32_t timeout_ms) override;
  void clearHalts() override;
  void close() override;
  std::expected<void, std::string> reopen() override;
  [[nodiscard]] std::string deviceId() const override;

 private:
  struct OpenedUnit {
    bitoscope::plugin::UsbDevice device;
    bitoscope::plugin::FoundDevice unit;
  };

  [[nodiscard]] bool isAtOldPlace(const bitoscope::plugin::UsbLocation& place) const;
  [[nodiscard]] bool isNew(const bitoscope::plugin::UsbLocation& place) const;
  [[nodiscard]] std::expected<std::optional<OpenedUnit>, std::string> openAnalyzerAmong(
      const std::vector<bitoscope::plugin::FoundDevice>& listed, std::string& why);

  bitoscope::plugin::UsbDevice device_;
  bitoscope::plugin::FoundDevice unit_;
  AnalyzerList candidates_;
  UsbForeignCheck is_foreign_;
  std::optional<std::vector<bitoscope::plugin::UsbLocation>> others_;
  ReopenTiming timing_;
  ReopenSleep sleep_;
};

}
