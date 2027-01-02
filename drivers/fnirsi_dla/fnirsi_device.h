/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "analyzer_list.h"
#include "bitoscope_driver_usb_cpp.h"
#include "command_link.h"
#include "connect_sequence.h"
#include "deadline.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"
#include "sample_stream_device.h"
#include "stream_state.h"
#include "usb_fingerprint.h"

namespace fnirsi {

#if defined(_WIN32)
inline constexpr bool kOnWindows = true;
#else
inline constexpr bool kOnWindows = false;
#endif

DlaUsbDriver dlaUsbDriverOf(bool on_wch, bool on_windows);

std::optional<bitoscope::plugin::DeviceFailure> foreignUsbDevice(const std::expected<UsbFingerprint, std::string>& seen);

[[nodiscard]] bool isForeignUsbDevice(bitoscope::plugin::UsbDevice& usb);

struct ConnectInfo {
  McuVersion mcu_version;
  DeviceData device_data;
  std::optional<std::string> fpga_refusal{};
  bool numbered_blocks = false;
};

struct SameAnalyzer {
  bool on_same_port = false;
  std::function<bool(const UsbFingerprint&)> recognizes;
};

class FnirsiDevice final : public SampleStreamDevice {
 public:
  FnirsiDevice() = default;
  ~FnirsiDevice();

  FnirsiDevice(const FnirsiDevice&) = delete;
  FnirsiDevice& operator=(const FnirsiDevice&) = delete;

  [[nodiscard]] std::expected<void, bitoscope::plugin::DeviceFailure> openAt(
      const bitoscope::plugin::FoundDevice& unit, const std::function<void()>& tell_usb_restart);

  [[nodiscard]] std::expected<DlaIdentity, bitoscope::plugin::DeviceFailure> readIdentityAt(
      const bitoscope::plugin::FoundDevice& unit, bool keep_open = false,
      const std::function<bool()>& may_restart_usb = {});

  void close();
  [[nodiscard]] bitoscope::plugin::UsbDevice handOverUsb();

  bool isOpen() const { return usb_.isOpen(); }
  bool inBootloader() const { return in_bootloader_; }
  bool firstQueryUnansweredByUnknownUnit() const { return first_query_unanswered_ && !ours_by_strings_; }
  const ConnectInfo& connectInfo() const { return info_; }
  bool numberedBlocks() const override { return info_.numbered_blocks; }
  bool generatorTakesNearestPeriod() const override;
  uint16_t keptBlocks() const override { return kept_blocks_; }
  std::optional<int32_t> appliedThresholdMillivolts() const override {
    return info_.mcu_version.applied_threshold_millivolts;
  }
  [[nodiscard]] std::expected<std::optional<int32_t>, std::string> appliedThresholdWhenReady(
      const Deadline& deadline) override;
  std::optional<std::string> fpgaRefusal() const override { return info_.fpga_refusal; }
  DlaUsbDriver usbDriver() const { return usb_driver_; }
  void findAnalyzersWith(AnalyzerList list) { find_analyzers_ = std::move(list); }
  void waitForReturnAtMost(std::chrono::milliseconds limit) { return_limit_ = limit; }
  bitoscope::plugin::UsbDevice& usb() { return usb_; }

  [[nodiscard]] std::expected<void, std::string> sendFramed(
      FramedCommand cmd, std::span<const uint8_t> payload, const Deadline& deadline) override;

  void streamSamples(bitoscope::plugin::Sink& sink, const bitoscope::plugin::UsbStream& stream) override;
  [[nodiscard]] std::expected<void, std::string> stopStream() override;

  uint8_t lastStreamFault() const override { return last_stream_fault_; }
  DlaUsbLink usbLink() const override { return usb_link_; }
  bool lastStreamLeftUsb() const override { return left_usb_in_last_stream_; }
  OverflowFacts lastOverflowFacts() const override { return overflowFacts(last_fault_at_); }
  void setOverflowCause(std::function<std::string(const OverflowFacts&)> cause) override {
    overflow_cause_ = std::move(cause);
  }
  std::optional<uint16_t> readFpgaRegister(uint16_t reg, const Deadline& deadline) override;
  [[nodiscard]] std::expected<void, std::string> writeFpgaRegister(uint16_t reg, uint16_t value,
                                                                   const Deadline& deadline) override;
  [[nodiscard]] std::expected<bool, std::string> cameBackToUsb(const Deadline& deadline) override;

 private:
  enum class HeldDevice { keptUntilFoundAgain, closedToOpenAgain };
  enum class Found { nowhere, atItsPort, openedAgain };
  struct Search {
    Found found = Found::nowhere;
    std::string why_not_opened;
  };

  void adoptUsb(bitoscope::plugin::UsbDevice opened, std::string unit_id);
  [[nodiscard]] std::optional<bitoscope::plugin::DeviceFailure> closedIfForeign();
  [[nodiscard]] bitoscope::plugin::UsbResend resendForStream(
      const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state);
  [[nodiscard]] std::expected<void, bitoscope::plugin::UsbResumeFailure> resumeFrom(
      uint64_t block, const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state);
  [[nodiscard]] std::optional<std::string> whyNoCaptureRuns(
      const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state);
  [[nodiscard]] std::expected<McuVersion, std::string> askVersion(const Deadline& deadline);
  [[nodiscard]] std::expected<McuVersion, std::string> askUntilReady(const Deadline& wait, const Deadline& deadline);
  [[nodiscard]] bool forgotItsThreshold();
  void noteUsbLoss();
  [[nodiscard]] std::optional<UsbLoss> usbLoss() const;
  [[nodiscard]] std::expected<uint64_t, std::string> keepSent(uint64_t postedBytes);
  [[nodiscard]] OverflowFacts overflowFacts(uint64_t faultAt) const;
  [[nodiscard]] ControlIn controlIn();
  [[nodiscard]] ControlOut controlOut();
  void noteOtherAnalyzers();
  [[nodiscard]] std::vector<const bitoscope::plugin::FoundDevice*> mayBeLostAnalyzer(
      const std::vector<bitoscope::plugin::FoundDevice>& listed, bool on_same_port) const;
  [[nodiscard]] bool isAnotherAnalyzer(const UsbFingerprint& seen) const;
  [[nodiscard]] Search reopenAnalyzer(const SameAnalyzer& same, HeldDevice held, const Deadline& deadline);
  [[nodiscard]] SameAnalyzer sameSerialNumber() const;
  [[nodiscard]] bool canFindAnalyzerAgain() const { return find_analyzers_ && serial_number_; }
  bool askForUsbRestart(std::span<const uint8_t> wrong_reply);
  [[nodiscard]] bool answersRightAfterRestart(const SameAnalyzer& same);
  [[nodiscard]] bool restartUsbAndReopen(std::span<const uint8_t> wrong_reply, const SameAnalyzer& same);
  [[nodiscard]] bool answersRight(const Deadline& deadline);
  [[nodiscard]] bool isOnUsb(const Deadline& deadline);
  [[nodiscard]] std::expected<std::chrono::milliseconds, Found> answersAgainAfter(
      const SameAnalyzer& same, HeldDevice held, const Deadline& wait, const Deadline& deadline);
  void noteFingerprint(const std::expected<UsbFingerprint, std::string>& seen);
  void recoverUnansweredCommands(bool recover);
  void clearCommandEndpoints();
  void stopCaptureOfDeadProgram();
  struct IdentifyFailure {
    std::string text;
    std::vector<uint8_t> wrong_answer;
  };
  [[nodiscard]] std::expected<ConnectInfo, IdentifyFailure> identify();
  [[nodiscard]] std::expected<ConnectInfo, std::string> identifyOrRestartUsb(
      const std::function<bool()>& may_restart_usb);
  [[nodiscard]] std::expected<void, bitoscope::plugin::DeviceFailure> connectOpened(
      const std::function<void()>& tell_usb_restart);
  void closeWith(std::span<const Farewell> farewell);
  [[nodiscard]] std::string withAdvice(std::string error, std::string_view advice) const;

  [[nodiscard]] std::expected<std::vector<uint8_t>, std::string> sendDirect(
      DirectCommand cmd, std::span<const uint8_t> payload, bool read_reply,
      const Deadline& deadline);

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
  bool usb_restart_asked_ = false;
  struct UsbLossBegin {
    std::chrono::steady_clock::time_point at;
    bool asked_by_driver = false;
  };
  std::optional<UsbLossBegin> usb_loss_;
  bool left_usb_in_last_stream_ = false;
  std::chrono::milliseconds return_limit_{3000};
  bool in_bootloader_ = false;
  DlaUsbDriver usb_driver_ = DlaUsbDriver::unnamed;
  DlaUsbLink usb_link_ = DlaUsbLink::usb3;
  bool first_query_unanswered_ = false;
  bool ours_by_strings_ = false;
  uint8_t last_stream_fault_ = 0;
  uint64_t last_fault_at_ = 0;
  uint16_t kept_blocks_ = 0;
  RequestTally resumes_;
  RecentBreak recent_break_;
  std::optional<std::string> serial_number_;
  AnalyzerList find_analyzers_;
  std::function<std::string(const OverflowFacts&)> overflow_cause_;
  bool kept_after_identity_ = false;
  bool usb_restarted_for_identity_ = false;
  std::string unit_id_;
  std::vector<bitoscope::plugin::Location> other_analyzers_;
  UsbTransport transport_{usb_};
  CommandLink link_{transport_, &FnirsiDevice::logLinkNote};
};

}
