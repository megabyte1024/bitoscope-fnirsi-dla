/*
 * SPDX-License-Identifier: MIT
 */

#include "fnirsi_device.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "data_rate_limit.h"
#include "kept_blocks.h"
#include "late_answers.h"
#include "numbered_blocks.h"
#include "own_boot_update.h"
#include "request_limit.h"
#include "stream_state.h"
#include "wch/request_end.h"
#include "wch/wch_route.h"

namespace fnirsi {

namespace plugin = bitoscope::plugin;

namespace {


plugin::DeviceFailure otherFailure(std::string detail) { return {plugin::DeviceProblem::other, std::move(detail)}; }

bool isInEndpoint(uint8_t endpoint) {
  constexpr uint8_t kDirectionIn = 0x80;
  return (endpoint & kDirectionIn) != 0;
}

bool runsOwnBootloader(const McuVersion& version) {
  return !version.application_running && version.bootloader_mark == kOwnBootloaderMark;
}

bool worksOverUsb2(const McuVersion& version) { return version.own_firmware || runsOwnBootloader(version); }

}

DlaUsbDriver dlaUsbDriverOf(bool on_wch, bool on_windows) {
  if (on_wch) return DlaUsbDriver::wch;
  return on_windows ? DlaUsbDriver::winusb : DlaUsbDriver::unnamed;
}

std::optional<plugin::DeviceFailure> foreignUsbDevice(const std::expected<UsbFingerprint, std::string>& seen) {
  if (!seen || classifyUsbFingerprint(*seen) != UsbFingerprintKind::foreign) return std::nullopt;
  const auto quoted = [](const std::optional<std::string>& text) {
    return text ? std::format("\"{}\"", *text) : std::string("none");
  };
  return plugin::DeviceFailure{plugin::DeviceProblem::notSupported,
                               std::format("USB maker {}, product {}, {} bulk endpoints: no FNIRSI DLA",
                                           quoted(seen->manufacturer), quoted(seen->product),
                                           seen->bulkEndpoints.size())};
}

namespace {

UsbDescriptorRead descriptorsOverControl(plugin::UsbDevice& usb, const Deadline& deadline) {
  return [&usb, deadline](uint8_t type, uint8_t index,
                          uint16_t language) -> std::expected<std::vector<uint8_t>, std::string> {
    constexpr uint8_t kStandardDeviceIn = 0x80;
    constexpr uint8_t kGetDescriptor = 6;
    constexpr size_t kLongestDescriptor = 4096;
    constexpr uint32_t kDescriptorTimeoutMs = 1000;
    if (deadline.left() < Deadline::kShortestTransfer) {
      return std::unexpected("USB descriptor not read: no time left for it");
    }
    std::vector<uint8_t> data(kLongestDescriptor);
    const auto received = usb.control(
        plugin::UsbSetup{kStandardDeviceIn, kGetDescriptor, static_cast<uint16_t>((type << 8) | index), language}, data,
        deadline.transferTimeoutMs(kDescriptorTimeoutMs));
    if (!received) return std::unexpected(received.error().text);
    data.resize(*received);
    return data;
  };
}

}

FnirsiDevice::~FnirsiDevice() {
  if (kept_after_identity_) {
    closeWith({});
    return;
  }
  close();
}

void FnirsiDevice::logLinkNote(std::string_view note) {
  plugin::log(plugin::LogLevel::warning, "{}", note);
}

std::expected<size_t, TransferFailure> FnirsiDevice::UsbTransport::bulkTransfer(uint8_t endpoint,
                                                                                std::span<uint8_t> data,
                                                                                unsigned timeout_ms) {
  if (!usb_.isOpen()) return std::unexpected(TransferFailure{std::string(kNoLongerOpen)});
  auto moved = isInEndpoint(endpoint) ? usb_.bulkIn(endpoint, data, timeout_ms) : usb_.bulkOut(endpoint, data, timeout_ms);
  if (!moved) {
    plugin::UsbError& error = moved.error();
    const bool timedOut = error.status == BITOSCOPE_USB_TIMEOUT;
    const bool halted = error.status == BITOSCOPE_USB_HALTED;
    const bool broken = !timedOut && !halted && error.status != BITOSCOPE_DEVICE_GONE;
    return std::unexpected(TransferFailure{std::move(error.text), timedOut, error.transferred, halted, broken});
  }
  return *moved;
}

std::expected<void, plugin::DeviceFailure> FnirsiDevice::openAt(const plugin::FoundDevice& unit,
                                                                const std::function<void()>& tell_usb_restart) {
  if (std::exchange(kept_after_identity_, false)) {
    if (unit.id == unit_id_ && usb_.isOpen()) {
      if (usb_restarted_for_identity_ && tell_usb_restart) tell_usb_restart();
      return connectOpened(tell_usb_restart);
    }
    closeWith({});
  }
  auto opened = plugin::UsbDevice::open(unit);
  if (!opened) return std::unexpected(std::move(opened.error()));
  adoptUsb(std::move(*opened), unit.id);
  if (auto foreign = closedIfForeign()) return std::unexpected(std::move(*foreign));
  return connectOpened(tell_usb_restart);
}

namespace {

std::expected<UsbFingerprint, std::string> fingerprintOf(plugin::UsbDevice& usb, const Deadline& deadline) {
  return wch::openedOnWch(usb) ? wch::openedWchFingerprint(usb)
                               : readUsbFingerprint(descriptorsOverControl(usb, deadline));
}

}

bool isForeignUsbDevice(plugin::UsbDevice& usb) {
  return foreignUsbDevice(fingerprintOf(usb, Deadline::none())).has_value();
}

std::optional<plugin::DeviceFailure> FnirsiDevice::closedIfForeign() {
  const auto seen = fingerprintOf(usb_, Deadline::none());
  noteFingerprint(seen);
  auto foreign = foreignUsbDevice(seen);
  if (foreign) closeWith({});
  return foreign;
}

void FnirsiDevice::noteFingerprint(const std::expected<UsbFingerprint, std::string>& seen) {
  ours_by_strings_ = seen && classifyUsbFingerprint(*seen) == UsbFingerprintKind::openFirmware;
  serial_number_ = seen ? seen->serialNumber : std::nullopt;
  usb_link_ = usb_.speed() == plugin::UsbSpeed::high ? DlaUsbLink::usb2 : DlaUsbLink::usb3;
  const bool clearReleasesEndpoint = ours_by_strings_ && usb_driver_ != DlaUsbDriver::wch;
  recoverUnansweredCommands(clearReleasesEndpoint);
}

void FnirsiDevice::adoptUsb(plugin::UsbDevice opened, std::string unit_id) {
  usb_ = std::move(opened);
  unit_id_ = std::move(unit_id);
  other_analyzers_.clear();
  usb_restart_asked_ = false;
  usb_driver_ = dlaUsbDriverOf(wch::openedOnWch(usb_), kOnWindows);
  link_.answerWriteTimeouts(usb_driver_ == DlaUsbDriver::wch ? WriteTimeoutAnswer::askForReplug
                                                             : WriteTimeoutAnswer::resendUntakenQuery);
}

void FnirsiDevice::recoverUnansweredCommands(bool recover) {
  if (!recover) {
    link_.recoverCommandEndpoints({});
    return;
  }
  link_.recoverCommandEndpoints([this] { clearCommandEndpoints(); });
}

void FnirsiDevice::clearCommandEndpoints() {
  (void)usb_.clearHalt(kEndpointCommandOut);
  (void)usb_.clearHalt(kEndpointCommandIn);
}

std::expected<DlaIdentity, plugin::DeviceFailure> FnirsiDevice::readIdentityAt(
    const plugin::FoundDevice& unit, bool keep_open, const std::function<bool()>& may_restart_usb) {
  first_query_unanswered_ = false;
  auto opened = plugin::UsbDevice::open(unit);
  if (!opened) return std::unexpected(std::move(opened.error()));
  adoptUsb(std::move(*opened), unit.id);
  if (auto foreign = closedIfForeign()) return std::unexpected(std::move(*foreign));
  link_.reopen();
  usb_restarted_for_identity_ = false;
  const auto info = identifyOrRestartUsb([this, &may_restart_usb] {
    usb_restarted_for_identity_ = !may_restart_usb || may_restart_usb();
    return usb_restarted_for_identity_;
  });
  const std::string why = info ? std::string() : withAdvice(info.error(), kReplugAdvice);
  if (keep_open && info) {
    kept_after_identity_ = true;
  } else {
    closeWith({});
  }
  if (!info) return std::unexpected(otherFailure(why));
  return DlaIdentity{!info->mcu_version.application_running, info->device_data.device_name, usb_driver_, usb_link_};
}

std::expected<ConnectInfo, std::string> FnirsiDevice::identifyOrRestartUsb(
    const std::function<bool()>& may_restart_usb) {
  auto info = identify();
  if (info) return std::move(*info);
  const auto failed = [&info] { return std::unexpected(std::move(info.error().text)); };
  if (info.error().wrong_answer.empty() || !find_analyzers_) return failed();
  constexpr bool readReply = true;
  const auto version = lateVersion(
      [this] { return sendDirect(DirectCommand::kGetMcuVersion, {}, readReply, Deadline::none()); });
  if (!version || !version->own_firmware) return failed();
  constexpr bool kOnSamePort = true;
  const SameAnalyzer onSamePort{kOnSamePort, [](const UsbFingerprint& seen) {
                                  return classifyUsbFingerprint(seen) == UsbFingerprintKind::openFirmware;
                                }};
  const auto wrongAnswers = [](std::string_view after_restart) {
    return std::unexpected(std::format("analyzer answered with wrong bytes{}; {}", after_restart, kReplugAdvice));
  };
  if (!may_restart_usb() || !askForUsbRestart(info.error().wrong_answer)) return wrongAnswers("");
  if (!answersRightAfterRestart(onSamePort)) return wrongAnswers(" and restart of its USB did not help");
  info = identify();
  if (!info) return failed();
  return std::move(*info);
}

std::expected<ConnectInfo, FnirsiDevice::IdentifyFailure> FnirsiDevice::identify() {
  constexpr bool readReply = true;
  const auto failure = [](std::string text, std::vector<uint8_t> wrong_answer = {}) {
    return std::unexpected(IdentifyFailure{std::move(text), std::move(wrong_answer)});
  };
  if (auto r = sendDirect(DirectCommand::kFlush, {}, readReply, Deadline::none()); !r) {
    first_query_unanswered_ = true;
    return failure(r.error());
  }

  auto version_reply = sendDirect(DirectCommand::kGetMcuVersion, {}, readReply, Deadline::none());
  if (!version_reply) {
    return failure(version_reply.error());
  }
  auto mcu = parseMcuVersionReply(*version_reply);
  if (!mcu.has_value()) {
    const bool wrong = !isAnswerTo(*version_reply, static_cast<uint8_t>(DirectCommand::kGetMcuVersion));
    return failure("malformed GetMCUVersion reply", wrong ? std::move(*version_reply) : std::vector<uint8_t>{});
  }
  if (!mcu->application_running) {
    ConnectInfo waiting{*mcu, DeviceData{}};
    waiting.device_data.device_name = mcu->bootloader_model;
    return waiting;
  }

  auto device_data_reply = sendDirect(DirectCommand::kGetDeviceData, {}, readReply, Deadline::none());
  if (!device_data_reply) {
    return failure(device_data_reply.error());
  }
  auto data = parseDeviceDataReply(*device_data_reply);
  if (!data.has_value()) {
    return failure("malformed GetDeviceData reply", std::move(*device_data_reply));
  }
  ConnectInfo info{*mcu, *data};
  const DlaModel* const model = dlaModelNamed(data->device_name);
  if (model == nullptr) return info;
  std::optional<uint16_t> design;
  if (mcu->own_firmware) {
    const std::array<uint8_t, 2> reg{static_cast<uint8_t>(kFpgaDesignIdRegister),
                                     static_cast<uint8_t>(kFpgaDesignIdRegister >> 8)};
    const auto reply = sendDirect(DirectCommand::kReadFpgaRegister, reg, readReply, Deadline::none());
    if (!reply) {
      plugin::log(plugin::LogLevel::warning, "FPGA design id not read: {}", reply.error());
    } else {
      design = parseFpgaRegisterReply(*reply);
    }
  }
  info.fpga_refusal = fnirsi::fpgaRefusal(*model, *mcu, design);
  info.numbered_blocks = mcu->own_firmware && !info.fpga_refusal;
  return info;
}

std::expected<void, plugin::DeviceFailure> FnirsiDevice::connectOpened(
    const std::function<void()>& tell_usb_restart) {
  link_.reopen();
  in_bootloader_ = false;

  const auto refuseLinkSpeed = [this] {
    close();
    return std::unexpected(otherFailure("analyzer is on slow USB link: use USB 3 port and USB 3 cable"));
  };
  const auto superSpeed = [this] {
    const plugin::UsbSpeed speed = usb_.speed();
    return speed == plugin::UsbSpeed::super || speed == plugin::UsbSpeed::superPlus;
  };
  if (!superSpeed() && usb_.speed() != plugin::UsbSpeed::high) return refuseLinkSpeed();
  stopCaptureOfDeadProgram();

  const auto tellAndRestartUsb = [&tell_usb_restart] {
    if (tell_usb_restart) tell_usb_restart();
    return true;
  };
  auto info = identifyOrRestartUsb(tellAndRestartUsb);
  constexpr std::chrono::milliseconds kReadyWaitAtOpen{4000};
  if (info && info->mcu_version.busy && askUntilReady(Deadline(kReadyWaitAtOpen), Deadline::none())) {
    info = identifyOrRestartUsb(tellAndRestartUsb);
  }
  if (!superSpeed() && !(info && worksOverUsb2(info->mcu_version))) return refuseLinkSpeed();
  if (!info) {
    std::string why = withAdvice(info.error(), kReplugAdvice);
    close();
    return std::unexpected(otherFailure(std::move(why)));
  }
  info_ = *info;
  if (!info_.mcu_version.application_running) {
    in_bootloader_ = true;
    return {};
  }
  recoverUnansweredCommands(info_.mcu_version.own_firmware);

  for (const HousekeepingStep& step : connectHousekeeping()) {
    if (std::holds_alternative<FramedCommand>(step.cmd)) {
      if (auto r = sendFramed(std::get<FramedCommand>(step.cmd), step.payload, Deadline::none()); !r) {
        close();
        return std::unexpected(otherFailure(r.error()));
      }
    } else {
      if (auto r = sendDirect(std::get<DirectCommand>(step.cmd), step.payload, step.read_reply, Deadline::none()); !r) {
        close();
        return std::unexpected(otherFailure(r.error()));
      }
    }
  }
  if (usb_link_ == DlaUsbLink::usb2) {
    plugin::log(plugin::LogLevel::warning, "analyzer is on USB 2: at most {} Mbit/s; use USB 3 port and USB 3 cable for "
                "higher sample rates", kMaxUsb2DataRateBitsPerSecond / 1'000'000);
  }
  noteOtherAnalyzers();
  return {};
}

void FnirsiDevice::close() {
  if (in_bootloader_) {
    closeWith({});
    return;
  }
  closeWith(closeFarewell());
}

bitoscope::plugin::UsbDevice FnirsiDevice::handOverUsb() {
  bitoscope::plugin::UsbDevice handed;
  if (usb_.isOpen()) link_.shutdown({}, [this, &handed] { handed = std::move(usb_); });
  return handed;
}

void FnirsiDevice::closeWith(std::span<const Farewell> farewell) {
  if (usb_.isOpen()) link_.shutdown(farewell, [this] { usb_.close(); });
}

std::string FnirsiDevice::withAdvice(std::string error, std::string_view advice) const {
  const bool must_be_opened_again = !usb_.isOpen() || wch::keepsRequest(usb_);
  if (!must_be_opened_again || error.contains(kReplugAdvice)) return error;
  return std::format("{}; {}", error, advice);
}

std::optional<uint16_t> FnirsiDevice::readFpgaRegister(uint16_t reg, const Deadline& deadline) {
  if (!info_.mcu_version.own_firmware) return std::nullopt;
  constexpr bool readReply = true;
  const std::array<uint8_t, 2> payload{static_cast<uint8_t>(reg), static_cast<uint8_t>(reg >> 8)};
  const auto reply = sendDirect(DirectCommand::kReadFpgaRegister, payload, readReply, deadline);
  if (!reply) return std::nullopt;
  return parseFpgaRegisterReply(*reply);
}

std::expected<void, std::string> FnirsiDevice::writeFpgaRegister(uint16_t reg, uint16_t value,
                                                                 const Deadline& deadline) {
  if (!info_.mcu_version.own_firmware) return std::unexpected("not supported");
  constexpr bool readReply = true;
  const auto reply =
      sendDirect(DirectCommand::kWriteFpgaRegister, fpgaRegisterWritePayload(reg, value), readReply, deadline);
  if (!reply) return std::unexpected(reply.error());
  return parseFpgaRegisterWriteReply(*reply);
}

std::expected<std::vector<uint8_t>, std::string> FnirsiDevice::sendDirect(
    DirectCommand cmd, std::span<const uint8_t> payload, bool read_reply, const Deadline& deadline) {
  const wch::RequestsEndWithin bounded(deadline.left());
  auto reply = link_.sendDirect(cmd, payload, read_reply, deadline);
  if (reply || canFindAnalyzerAgain()) return reply;
  return std::unexpected(withAdvice(std::move(reply.error()), kReplugAdvice));
}

std::expected<void, std::string> FnirsiDevice::sendFramed(
    FramedCommand cmd, std::span<const uint8_t> payload, const Deadline& deadline) {
  const wch::RequestsEndWithin bounded(deadline.left());
  auto sent = link_.sendFramed(cmd, payload, deadline);
  if (sent) return sent;
  return std::unexpected(withAdvice(std::move(sent.error()), canFindAnalyzerAgain() ? kOpenAgainAdvice : kReplugAdvice));
}

std::expected<McuVersion, std::string> FnirsiDevice::askVersion(const Deadline& deadline) {
  constexpr bool readReply = true;
  const auto reply = sendDirect(DirectCommand::kGetMcuVersion, {}, readReply, deadline);
  if (!reply) return std::unexpected(reply.error());
  const auto version = parseMcuVersionReply(*reply);
  if (!version) return std::unexpected("version reply not understood");
  return *version;
}

std::expected<McuVersion, std::string> FnirsiDevice::askUntilReady(const Deadline& wait, const Deadline& deadline) {
  constexpr auto kReadyPause = std::chrono::milliseconds(100);
  const auto began = wait.now();
  const auto ready = waitWhileBusy([this, &deadline] { return askVersion(deadline); },
                                   [&wait, kReadyPause] { return wait.pause(kReadyPause); });
  if (!ready) return std::unexpected(std::format("version query before start failed: {}", ready.error()));
  const auto waited = static_cast<int>((wait.now() - began).count());
  if (ready->stillBusy) {
    plugin::log(plugin::LogLevel::warning, "analyzer still busy with FPGA set-up after {} ms; going on without waiting",
                waited);
  } else if (ready->waits > 0) {
    plugin::log(plugin::LogLevel::info, "waited {} ms for analyzer to finish FPGA set-up", waited);
  }
  return ready->version;
}

std::expected<std::optional<int32_t>, std::string> FnirsiDevice::appliedThresholdWhenReady(
    const Deadline& deadline) {
  if (!info_.mcu_version.own_firmware) return std::nullopt;
  return askUntilReady(deadline.earlierBy(kTimeAfterWaits), deadline).transform([](const McuVersion& version) {
    return version.applied_threshold_millivolts;
  });
}

void FnirsiDevice::stopCaptureOfDeadProgram() {
  if (ours_by_strings_) (void)stopOverControl(controlOut());
}

std::expected<void, std::string> FnirsiDevice::stopStream() {
  const auto viaControl = [this]() { return stopOverControl(controlOut()); };
  const auto viaFrame = [this]() { return sendFramed(FramedCommand::kStop, buildStopPayload(), Deadline::none()); };
  return stopStreamOverControlFirst(info_.mcu_version.own_firmware, viaControl, viaFrame);
}

std::expected<void, plugin::UsbResumeFailure> FnirsiDevice::resumeFrom(
    uint64_t block, const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state) {
  const auto reply = link_.askDirect(DirectCommand::kResume, blockNumberPayload(block));
  if (!reply) {
    resumes_.failed(reply.error().reply_timed_out);
    return std::unexpected(plugin::UsbResumeFailure{false, reply.error().text});
  }
  const auto answer = parseBlockReply(*reply);
  if (!answer) {
    const bool wrong = !isAnswerTo(*reply, static_cast<uint8_t>(DirectCommand::kResume));
    if (wrong && canFindAnalyzerAgain()) askForUsbRestart(*reply);
    return std::unexpected(plugin::UsbResumeFailure{false, answer.error()});
  }
  if (answer->done) {
    resumes_.accepted();
    recent_break_.resumedFrom(block);
    return {};
  }
  BlockRefusal refusal = blockRefusal(*answer);
  constexpr uint8_t kNoCaptureRunning = 3;
  if (answer->reason == kNoCaptureRunning) {
    if (std::optional<std::string> cause = whyNoCaptureRuns(ask_stream_state)) refusal.why = std::move(*cause);
  }
  return std::unexpected(plugin::UsbResumeFailure{refusal.final, std::move(refusal.why)});
}

bool FnirsiDevice::generatorTakesNearestPeriod() const {
  constexpr std::pair kFirstMcuWithNearestPeriod{0, 90};
  const McuVersion& version = info_.mcu_version;
  return version.own_firmware && std::pair{version.firmware_major, version.firmware_minor} >= kFirstMcuWithNearestPeriod;
}

bool FnirsiDevice::askForUsbRestart(std::span<const uint8_t> wrong_reply) {
  constexpr uint16_t kOffUsbMs = 200;
  constexpr std::array<uint8_t, 2> payload{static_cast<uint8_t>(kOffUsbMs), static_cast<uint8_t>(kOffUsbMs >> 8)};
  constexpr bool readReply = false;
  if (usb_restart_asked_ || wrong_reply.size() < 2) return false;
  const auto asked = link_.sendDirect(DirectCommand::kRestartUsb, payload, readReply, Deadline::none());
  usb_restart_asked_ = asked.has_value();
  plugin::log(plugin::LogLevel::warning, "analyzer answers with wrong bytes ({:02x} {:02x}); {}", wrong_reply[0],
              wrong_reply[1],
              asked ? std::string("asking it to restart its USB")
                    : std::format("restart of its USB not taken: {}", asked.error()));
  return usb_restart_asked_;
}

bool FnirsiDevice::answersRight(const Deadline& deadline) {
  constexpr bool readReply = true;
  const auto reply = sendDirect(DirectCommand::kGetMcuVersion, {}, readReply, deadline);
  return reply && isAnswerTo(*reply, static_cast<uint8_t>(DirectCommand::kGetMcuVersion));
}

bool FnirsiDevice::isOnUsb(const Deadline& deadline) {
  if (usb_driver_ == DlaUsbDriver::wch) {
    constexpr bool readReply = true;
    constexpr auto kAnswerLimit = std::chrono::milliseconds(500);
    return sendDirect(DirectCommand::kGetMcuVersion, {}, readReply, deadline.within(kAnswerLimit)).has_value();
  }
  const auto seen = fingerprintOf(usb_, deadline);
  return seen && seen->serialNumber == serial_number_;
}

std::expected<std::chrono::milliseconds, FnirsiDevice::Found> FnirsiDevice::answersAgainAfter(
    const SameAnalyzer& same, HeldDevice held, const Deadline& wait, const Deadline& deadline) {
  constexpr auto kPause = std::chrono::milliseconds(50);
  const auto began = wait.now();
  for (;;) {
    const Search search = reopenAnalyzer(same, held, deadline);
    if (search.found == Found::openedAgain) {
      if (answersRight(deadline)) return wait.now() - began;
      held = HeldDevice::closedToOpenAgain;
    }
    if (wait.pause(kPause)) continue;
    if (held == HeldDevice::closedToOpenAgain && !search.why_not_opened.empty()) {
      plugin::log(plugin::LogLevel::warning, "analyzer is on USB but could not be opened: {}", search.why_not_opened);
    }
    return std::unexpected(search.found);
  }
}

bool FnirsiDevice::answersRightAfterRestart(const SameAnalyzer& same) {
  const auto waited =
      answersAgainAfter(same, HeldDevice::keptUntilFoundAgain, Deadline(return_limit_), Deadline::none());
  if (!waited) {
    plugin::log(plugin::LogLevel::error, "analyzer does not answer right within {} ms after restart of its USB; {}",
                return_limit_.count(), kReplugAdvice);
    return false;
  }
  plugin::log(plugin::LogLevel::info, "analyzer answers right again {} ms after restart of its USB", waited->count());
  return true;
}

bool FnirsiDevice::restartUsbAndReopen(std::span<const uint8_t> wrong_reply, const SameAnalyzer& same) {
  return askForUsbRestart(wrong_reply) && answersRightAfterRestart(same);
}

std::expected<bool, std::string> FnirsiDevice::cameBackToUsb(const Deadline& deadline) {
  const wch::RequestsEndWithin bounded(deadline.left());
  if (!canFindAnalyzerAgain() || isOnUsb(deadline)) return false;
  const Deadline wait = deadline.earlierBy(kTimeAfterWaits);
  if (wait.left() == std::chrono::milliseconds::zero()) return false;
  plugin::log(plugin::LogLevel::info, "analyzer does not answer; looking for it on USB");
  const auto waited = answersAgainAfter(sameSerialNumber(), HeldDevice::closedToOpenAgain, wait, deadline);
  if (!waited && waited.error() != Found::nowhere) return false;
  if (!waited) return std::unexpected("analyzer left USB and did not come back");
  plugin::log(plugin::LogLevel::info, "analyzer back on USB after {} ms", waited->count());
  return true;
}

bool FnirsiDevice::forgotItsThreshold() {
  const auto version = askVersion(Deadline::none());
  return version && !version->applied_threshold_millivolts;
}

void FnirsiDevice::noteUsbLoss() {
  left_usb_in_last_stream_ = true;
  if (!usb_loss_) usb_loss_ = UsbLossBegin{std::chrono::steady_clock::now(), usb_restart_asked_};
}

std::optional<UsbLoss> FnirsiDevice::usbLoss() const {
  if (!usb_loss_) return std::nullopt;
  const auto lasted = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - usb_loss_->at);
  return UsbLoss{static_cast<uint64_t>(lasted.count()), usb_loss_->asked_by_driver};
}

std::optional<std::string> FnirsiDevice::whyNoCaptureRuns(
    const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state) {
  const auto state = ask_stream_state().and_then([](const std::vector<uint8_t>& reply) { return parseStreamState(reply); });
  if (state && state->fault == kFaultSampleBufferOverflow && overflow_cause_) {
    return overflow_cause_(overflowFacts(state->faultAt));
  }
  if (state && state->fault != 0) return faultCause(*state);
  const std::optional<UsbLoss> loss = usbLoss();
  if (!loss) return std::nullopt;
  const bool restarted = state && forgotItsThreshold();
  return std::format("{} ({})",
                     restarted ? "analyzer left USB and restarted, so its capture ended"
                               : "analyzer left USB, and its capture ended",
                     reasonOf(*loss));
}

ControlIn FnirsiDevice::controlIn() {
  return [this](uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                std::span<uint8_t> data) -> std::expected<size_t, std::string> {
    if (!usb_.isOpen()) return std::unexpected(std::string(kNoLongerOpen));
    constexpr uint32_t kControlTimeoutMs = 1000;
    const auto received = usb_.control(plugin::UsbSetup{requestType, request, value, index}, data, kControlTimeoutMs);
    if (!received) return std::unexpected(received.error().text);
    return *received;
  };
}

ControlOut FnirsiDevice::controlOut() {
  return [this](uint8_t requestType, uint8_t request, uint16_t value,
                uint16_t index) -> std::expected<void, std::string> {
    if (!usb_.isOpen()) return std::unexpected(std::string(kNoLongerOpen));
    constexpr uint32_t kControlTimeoutMs = 1000;
    const auto sent = usb_.control(plugin::UsbSetup{requestType, request, value, index}, {}, kControlTimeoutMs);
    if (!sent) return std::unexpected(sent.error().text);
    return {};
  };
}

std::expected<uint64_t, std::string> FnirsiDevice::keepSent(uint64_t postedBytes) {
  const auto kept = keptBlocksFor(postedBytes);
  if (!kept) return std::unexpected(kept.error());
  kept_blocks_ = *kept;
  return uint64_t{*kept} * kBlockBytes;
}

OverflowFacts FnirsiDevice::overflowFacts(uint64_t faultAt) const {
  return OverflowFacts{faultAt / kBlockBytes, resumes_, recent_break_.value(), usbLoss()};
}

SameAnalyzer FnirsiDevice::sameSerialNumber() const {
  constexpr bool kOnSamePort = false;
  return {kOnSamePort, [serial = serial_number_](const UsbFingerprint& seen) { return seen.serialNumber == serial; }};
}

void FnirsiDevice::noteOtherAnalyzers() {
  if (!find_analyzers_) return;
  const auto listed = find_analyzers_();
  if (!listed) return;
  for (const plugin::FoundDevice& unit : *listed) {
    if (unit.id != unit_id_) other_analyzers_.push_back(unit.location);
  }
}

std::vector<const plugin::FoundDevice*> FnirsiDevice::mayBeLostAnalyzer(const std::vector<plugin::FoundDevice>& listed,
                                                                        bool on_same_port) const {
  std::vector<const plugin::FoundDevice*> candidates;
  for (const plugin::FoundDevice& unit : listed) {
    if (std::ranges::contains(other_analyzers_, unit.location)) continue;
    if (unit.id == unit_id_) return {&unit};
    if (!on_same_port) candidates.push_back(&unit);
  }
  return candidates;
}

bool FnirsiDevice::isAnotherAnalyzer(const UsbFingerprint& seen) const {
  if (seen.serialNumber) return seen.serialNumber != serial_number_;
  return classifyUsbFingerprint(seen) != UsbFingerprintKind::openFirmware;
}

FnirsiDevice::Search FnirsiDevice::reopenAnalyzer(const SameAnalyzer& same, HeldDevice held, const Deadline& deadline) {
  Search search;
  const auto listed = find_analyzers_();
  if (!listed) return search;
  for (const plugin::FoundDevice* unit : mayBeLostAnalyzer(*listed, same.on_same_port)) {
    if (held == HeldDevice::closedToOpenAgain) link_.whileHeld([this] { usb_.close(); });
    const bool at_its_port = unit->id == unit_id_;
    auto opened = plugin::UsbDevice::open(*unit);
    if (!opened) {
      if (at_its_port) search = Search{Found::atItsPort, std::move(opened.error().detail)};
      continue;
    }
    const auto takeOver = [this, &opened] { link_.whileHeld([this, &opened] { usb_ = std::move(*opened); }); };
    const auto seen = fingerprintOf(*opened, deadline);
    if (!seen || !same.recognizes(*seen)) {
      const bool another = seen && isAnotherAnalyzer(*seen);
      if (another && !same.on_same_port) other_analyzers_.push_back(unit->location);
      if (!another && at_its_port) {
        search.found = Found::atItsPort;
        if (held == HeldDevice::closedToOpenAgain) takeOver();
      }
      continue;
    }
    takeOver();
    unit_id_ = unit->id;
    noteFingerprint(seen);
    usb_restart_asked_ = false;
    return Search{Found::openedAgain, {}};
  }
  return search;
}

plugin::UsbResend FnirsiDevice::resendForStream(
    const std::function<std::expected<std::vector<uint8_t>, std::string>()>& ask_stream_state) {
  plugin::UsbResend resend;
  resend.blockBytes = kBlockBytes;
  resend.memoryBytes = kAnalyzerMemoryBytes;
  resend.check = [this](std::span<const uint8_t> block, uint64_t number) {
    if (!dlaBlockIsWhole(block, number)) return false;
    recent_break_.arrived(number);
    return true;
  };
  resend.resume = [this, ask_stream_state](uint64_t block) { return resumeFrom(block, ask_stream_state); };
  resend.keepSent = [this](uint64_t postedBytes) { return keepSent(postedBytes); };
  if (canFindAnalyzerAgain()) {
    resend.reopen = [this] {
      noteUsbLoss();
      return reopenAnalyzer(sameSerialNumber(), HeldDevice::keptUntilFoundAgain, Deadline::none()).found ==
             Found::openedAgain;
    };
  }
  resend.mended = [this](std::string_view cause, uint64_t recoveryMs) {
    recent_break_.mended(usb_loss_ ? "analyzer left USB" : cause, recoveryMs);
    usb_loss_.reset();
  };
  resend.clearEndpoints = usb_driver_ == DlaUsbDriver::wch ? std::vector<uint8_t>{kEndpointCommandIn}
                                                           : std::vector<uint8_t>{kEndpointCommandOut, kEndpointCommandIn};
  return resend;
}

void FnirsiDevice::streamSamples(plugin::Sink& sink, const plugin::UsbStream& stream) {
  last_stream_fault_ = 0;
  last_fault_at_ = 0;
  resumes_ = {};
  recent_break_ = {};
  usb_restart_asked_ = false;
  usb_loss_.reset();
  left_usb_in_last_stream_ = false;
  plugin::UsbStream from_this_device = stream;
  from_this_device.device = &usb_;
  from_this_device.endpoint = kEndpointSampleDataIn;
  from_this_device.rawIo = true;
  const McuVersion& version = info_.mcu_version;
  const bool overControl = usb_driver_ != DlaUsbDriver::wch && version.own_firmware;
  const auto askStreamState = [this, overControl]() -> std::expected<std::vector<uint8_t>, std::string> {
    constexpr bool kReadReply = true;
    if (!overControl) {
      return link_.sendDirect(static_cast<DirectCommand>(kStreamStateCommand), {}, kReadReply, Deadline::none());
    }
    return askStreamStateOverControl(controlIn());
  };
  if (version.own_firmware) {
    from_this_device.resend = resendForStream(askStreamState);
    (void)usb_.clearHalt(kEndpointSampleDataIn);
  }
  plugin::streamUsb(sink, from_this_device);
  if (!version.own_firmware) return;
  auto reply = askStreamState();
  const bool wrong = reply && !isAnswerTo(*reply, kStreamStateCommand);
  if (wrong && canFindAnalyzerAgain() && restartUsbAndReopen(*reply, sameSerialNumber())) reply = askStreamState();
  if (!reply) return;
  const auto state = parseStreamState(*reply);
  if (!state) return;
  last_stream_fault_ = state->fault;
  last_fault_at_ = state->faultAt;
  const FaultReport fault = endOfStreamFault(*state, sink.failed());
  if (!fault.text.empty()) {
    plugin::log(fault.warning ? plugin::LogLevel::warning : plugin::LogLevel::info, "{}", fault.text);
  }
}

}
