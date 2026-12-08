/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bitoscope_driver_usb_cpp.h"
#include "command_link.h"
#include "connect_sequence.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"
#include "sample_stream_device.h"
#include "usb_fingerprint.h"

namespace fnirsi {

#if defined(_WIN32)
inline constexpr bool kOnWindows = true;
#else
inline constexpr bool kOnWindows = false;
#endif

DlaUsbDriver dlaUsbDriverOf(bool on_wch, bool on_windows);

std::optional<bitoscope::plugin::DeviceFailure> foreignUsbDevice(const std::expected<UsbFingerprint, std::string>& seen);

struct ConnectInfo {
  McuVersion mcu_version;
  DeviceData device_data;
  bool packed_capable = false;
  bool signal_generator = true;
  std::optional<std::string> fpga_refusal{};
};

class FnirsiDevice final : public SampleStreamDevice {
 public:
  FnirsiDevice() = default;
  ~FnirsiDevice();

  FnirsiDevice(const FnirsiDevice&) = delete;
  FnirsiDevice& operator=(const FnirsiDevice&) = delete;

  [[nodiscard]] std::expected<void, bitoscope::plugin::DeviceFailure> openAt(const bitoscope::plugin::FoundDevice& unit);

  [[nodiscard]] std::expected<DlaIdentity, bitoscope::plugin::DeviceFailure> readIdentityAt(
      const bitoscope::plugin::FoundDevice& unit, bool keep_open = false);

  void close();
  [[nodiscard]] bitoscope::plugin::UsbDevice handOverUsb();

  bool isOpen() const { return usb_.isOpen(); }
  bool inBootloader() const { return in_bootloader_; }
  bool firstQueryUnansweredByUnknownUnit() const { return first_query_unanswered_ && !ours_by_strings_; }
  const ConnectInfo& connectInfo() const { return info_; }
  bool packedCapable() const override { return info_.packed_capable; }
  std::optional<int32_t> appliedThresholdMillivolts() const override {
    return info_.mcu_version.applied_threshold_millivolts;
  }
  std::optional<std::string> fpgaRefusal() const override { return info_.fpga_refusal; }
  DlaUsbDriver usbDriver() const { return usb_driver_; }
  bitoscope::plugin::UsbDevice& usb() { return usb_; }

  [[nodiscard]] std::expected<void, std::string> sendFramed(
      FramedCommand cmd, std::span<const uint8_t> payload) override;

  void streamSamples(bitoscope::plugin::Sink& sink, const bitoscope::plugin::UsbStream& stream) override;
  [[nodiscard]] std::expected<void, std::string> stopStream() override;

  EndpointReset endpointResetAfterStream() const override { return endpoint_reset_; }
  uint8_t lastStreamFault() const override { return last_stream_fault_; }
  void setOverflowCause(std::function<std::string()> cause) override { overflow_cause_ = std::move(cause); }
  std::optional<uint16_t> readFpgaRegister(uint16_t reg) override;

 private:
  void adoptUsb(bitoscope::plugin::UsbDevice opened);
  [[nodiscard]] std::optional<bitoscope::plugin::DeviceFailure> closedIfForeign();
  void clearCommandEndpoints();
  [[nodiscard]] std::expected<ConnectInfo, std::string> identify();
  [[nodiscard]] std::expected<void, bitoscope::plugin::DeviceFailure> connectOpened();
  void closeWith(std::span<const Farewell> farewell);
  void waitForFpgaSteps();

  [[nodiscard]] std::expected<std::vector<uint8_t>, std::string> sendDirect(
      DirectCommand cmd, std::span<const uint8_t> payload, bool read_reply);

  static void logLinkNote(std::string_view note);

  class UsbTransport final : public BulkTransport {
   public:
    explicit UsbTransport(bitoscope::plugin::UsbDevice& usb) : usb_(usb) {}
    std::expected<size_t, TransferFailure> bulkTransfer(uint8_t endpoint, std::span<uint8_t> data,
                                                        unsigned timeout_ms) override;

   private:
    bitoscope::plugin::UsbDevice& usb_;
  };

  bitoscope::plugin::UsbDevice usb_;
  ConnectInfo info_{};
  bool in_bootloader_ = false;
  DlaUsbDriver usb_driver_ = DlaUsbDriver::unnamed;
  EndpointReset endpoint_reset_;
  bool first_query_unanswered_ = false;
  bool ours_by_strings_ = false;
  uint8_t last_stream_fault_ = 0;
  std::function<std::string()> overflow_cause_;
  bool kept_after_identity_ = false;
  std::string kept_unit_id_;
  // WHY: transport_ refers to usb_, so it must be declared after it.
  UsbTransport transport_{usb_};
  CommandLink link_{transport_, &FnirsiDevice::logLinkNote};
};

}
