/*
 * SPDX-License-Identifier: MIT
 */

#include "fnirsi_protocol.h"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

namespace fnirsi {

std::string connectDescription(const McuVersion& version) {
  return std::format("MCU fw {}.{}", version.firmware_major, version.firmware_minor);
}

std::optional<uint16_t> parseFpgaRegisterReply(std::span<const uint8_t> reply) {
  constexpr size_t kReplyBytes = 8;
  constexpr uint8_t kAnswered = 0x01;
  if (reply.size() < kReplyBytes || reply[0] != 0x0A ||
      reply[1] != static_cast<uint8_t>(DirectCommand::kReadFpgaRegister) || reply[2] != kAnswered) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(reply[4] | reply[5] << 8);
}

std::array<uint8_t, 4> fpgaRegisterWritePayload(uint16_t reg, uint16_t value) {
  return {static_cast<uint8_t>(reg), static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(value),
          static_cast<uint8_t>(value >> 8)};
}

std::expected<void, std::string> parseFpgaRegisterWriteReply(std::span<const uint8_t> reply) {
  constexpr size_t kReplyBytes = 4;
  constexpr uint8_t kDone = 0x01;
  if (reply.size() < kReplyBytes || reply[0] != 0x0A ||
      reply[1] != static_cast<uint8_t>(DirectCommand::kWriteFpgaRegister)) {
    return std::unexpected("reply to register write not understood");
  }
  if (reply[2] != kDone) return std::unexpected(std::format("analyzer refused register write, error {}", reply[3]));
  return {};
}

std::array<uint8_t, 4> blockNumberPayload(uint64_t block) {
  const auto number = static_cast<uint32_t>(block);
  return {static_cast<uint8_t>(number), static_cast<uint8_t>(number >> 8), static_cast<uint8_t>(number >> 16),
          static_cast<uint8_t>(number >> 24)};
}

namespace {

uint32_t replyWordAt(std::span<const uint8_t> reply, size_t at) {
  return uint32_t{reply[at]} | uint32_t{reply[at + 1]} << 8 | uint32_t{reply[at + 2]} << 16 |
         uint32_t{reply[at + 3]} << 24;
}

}

std::expected<BlockReply, std::string> parseBlockReply(std::span<const uint8_t> reply) {
  constexpr size_t kBlockReplyBytes = 16;
  constexpr uint8_t kReplyMark = 0x0A;
  constexpr auto code = static_cast<uint8_t>(DirectCommand::kResume);
  if (reply.size() < kBlockReplyBytes) {
    return std::unexpected(std::format("0a {:02x} reply has {} bytes, needs {}", code, reply.size(), kBlockReplyBytes));
  }
  if (reply[0] != kReplyMark || reply[1] != code) {
    return std::unexpected(std::format("reply to {:02x} {:02x}, not to 0a {:02x}", reply[0], reply[1], code));
  }
  if (reply[2] > 1) return std::unexpected(std::format("analyzer answered 0a {:02x} with status {}", code, reply[2]));
  return BlockReply{reply[2] == 1, reply[3], replyWordAt(reply, 4), replyWordAt(reply, 8), replyWordAt(reply, 12)};
}

BlockRefusal blockRefusal(const BlockReply& reply) {
  constexpr bool kFinal = true;
  constexpr bool kWorthAgain = false;
  switch (reply.reason) {
    case 1:
      return {kFinal, std::format("block {} no longer held, oldest held is {}", reply.block, reply.oldestHeld)};
    case 2:
      return {kFinal, std::format("block {} not received yet, next is {}", reply.block, reply.sent)};
    case 3:
      return {kFinal, "no capture running"};
    case 4:
      return {kWorthAgain, "analyzer busy with earlier resume"};
    case 5:
      return {kWorthAgain, "blocks asked of FPGA did not arrive within 500 ms"};
    case 6:
      return {kWorthAgain, "FPGA register write failed"};
    case 7:
      return {kFinal, std::format("FPGA did not go back to block {}", reply.block)};
    case 0xFF:
      return {kFinal, "analyzer took command as shorter than 6 bytes"};
    default:
      return {kFinal, std::format("analyzer refused with reason {}", reply.reason)};
  }
}

namespace {

using FirmwareVersion = std::pair<int, int>;

struct FpgaDesign {
  DlaModel model;
  uint16_t number = 0;
  FirmwareVersion first_mcu;
};

constexpr std::array kFpgaDesignsOldestFirst{
    FpgaDesign{kDla16Plus, 8, {0, 89}},
    FpgaDesign{kDla16Plus, 16'009, {0, 91}},
    FpgaDesign{kDla32Plus, 32'009, {0, 91}},
    FpgaDesign{kDla16Plus, 16'010, {0, 95}},
    FpgaDesign{kDla32Plus, 32'010, {0, 95}},
    FpgaDesign{kDla16Plus, 16'012, {0, 96}},
    FpgaDesign{kDla32Plus, 32'012, {0, 96}},
};

const FpgaDesign* fpgaDesignNumbered(std::optional<uint16_t> number) {
  const auto found = std::ranges::find_if(kFpgaDesignsOldestFirst, [&](const FpgaDesign& d) { return d.number == number; });
  return found == kFpgaDesignsOldestFirst.end() ? nullptr : &*found;
}

const FpgaDesign* fpgaDesignDrivenBy(const DlaModel& model, FirmwareVersion mcu) {
  const FpgaDesign* driven = nullptr;
  for (const FpgaDesign& design : kFpgaDesignsOldestFirst) {
    if (design.model.device_name == model.device_name && design.first_mcu <= mcu) driven = &design;
  }
  return driven;
}

bool isNewerThanKnownDesigns(const DlaModel& model, uint16_t number) {
  constexpr uint32_t kDesignsPerModel = 1000;
  if (number / kDesignsPerModel != model.inputs) return false;
  return std::ranges::none_of(kFpgaDesignsOldestFirst, [&](const FpgaDesign& known) {
    return known.model.device_name == model.device_name && known.number >= number;
  });
}

std::string versionText(FirmwareVersion version) { return std::format("{}.{}", version.first, version.second); }

}

std::optional<std::string> fpgaRefusal(const DlaModel& model, const McuVersion& version,
                                       std::optional<uint16_t> design) {
  const FirmwareVersion mcu{version.firmware_major, version.firmware_minor};
  if (!version.own_firmware) {
    if (model.captures_with_vendor_firmware) return std::nullopt;
    return std::format("{} captures only with open firmware, analyzer runs FNIRSI firmware {}: update firmware",
                       model.display_name, versionText(mcu));
  }
  const FpgaDesign* const running = fpgaDesignNumbered(design);
  const FpgaDesign* const needed = fpgaDesignDrivenBy(model, mcu);
  if (needed != nullptr && running == needed) return std::nullopt;
  if (running != nullptr && running->model.device_name != model.device_name) {
    return std::format("FPGA design {} is for {}, analyzer is {}: update firmware", running->number,
                       running->model.display_name, model.display_name);
  }
  if (running != nullptr && mcu < running->first_mcu) {
    return std::format("FPGA design {} needs MCU firmware {} or newer, analyzer runs {}: update firmware",
                       running->number, versionText(running->first_mcu), versionText(mcu));
  }
  if (design && isNewerThanKnownDesigns(model, *design)) {
    return std::format("firmware is newer than this bitoscope knows (MCU {}, FPGA design {}): update bitoscope",
                       versionText(mcu), *design);
  }
  if (needed == nullptr) return std::format("MCU firmware {} is too old: update firmware", versionText(mcu));
  return std::format("FPGA design is {}, MCU firmware {} needs {}: {}; if that does not help, update firmware",
                     design ? std::to_string(*design) : "unknown", versionText(mcu), needed->number, kReplugAdvice);
}

namespace {

std::string_view modelOfBootloader(const McuVersion& version, std::span<const uint8_t> reply) {
  constexpr uint8_t kMarkOfProjectBootloader = 1;
  constexpr size_t kModelAt = 10;
  constexpr uint8_t kFactoryCode16Inputs = 0xFC;
  constexpr uint8_t kFactoryCode32Inputs = 0xFA;
  if (version.application_running || version.bootloader_mark != kMarkOfProjectBootloader || reply.size() <= kModelAt) {
    return {};
  }
  if (reply[kModelAt] == kFactoryCode16Inputs) return kDla16Plus.device_name;
  if (reply[kModelAt] == kFactoryCode32Inputs) return kDla32Plus.device_name;
  return {};
}

}

std::optional<McuVersion> parseMcuVersionReply(std::span<const uint8_t> reply) {
  constexpr uint8_t kNextStartApplication = 0x61;
  constexpr uint8_t kNextStartBootloader = 0x62;
  if (reply.size() < 9 || reply[0] != 0x0A || reply[1] != 0x81 || reply[2] != 0x01) {
    return std::nullopt;
  }
  if (reply[3] != kNextStartApplication && reply[3] != kNextStartBootloader) {
    return std::nullopt;
  }
  McuVersion v;
  v.next_start = reply[3] == kNextStartBootloader ? NextStart::kBootloader : NextStart::kApplication;
  v.firmware_major = reply[4];
  v.firmware_minor = reply[5];
  const bool bootloaderReportsNoVersion = v.firmware_major == 0 && v.firmware_minor == 0;
  v.application_running = !bootloaderReportsNoVersion;
  constexpr std::string_view kOwnMark = "megabyte";
  constexpr size_t kOwnMarkAt = 9;
  v.own_firmware = reply.size() >= kOwnMarkAt + kOwnMark.size() &&
                   std::equal(kOwnMark.begin(), kOwnMark.end(), reply.begin() + kOwnMarkAt);
  constexpr size_t kBusyAt = kOwnMarkAt + kOwnMark.size();
  v.busy = v.own_firmware && reply.size() > kBusyAt && reply[kBusyAt] != 0;
  constexpr size_t kThresholdAt = kBusyAt + 1;
  constexpr int32_t kMillivoltsPerCentivolt = 10;
  if (v.own_firmware && reply.size() > kThresholdAt + 2 && reply[kThresholdAt] == 1) {
    const auto centivolts = static_cast<int16_t>(reply[kThresholdAt + 1] | (reply[kThresholdAt + 2] << 8));
    v.applied_threshold_millivolts = int32_t{centivolts} * kMillivoltsPerCentivolt;
  }
  constexpr size_t kBootloaderMarkAt = kOwnMarkAt;
  v.bootloader_mark = reply.size() > kBootloaderMarkAt ? reply[kBootloaderMarkAt] : uint8_t{0};
  v.bootloader_model = modelOfBootloader(v, reply);
  return v;
}

std::expected<ReadyWait, std::string> waitWhileBusy(
    const std::function<std::expected<McuVersion, std::string>()>& ask, const std::function<bool()>& pause) {
  ReadyWait ready;
  for (;;) {
    const auto version = ask();
    if (!version) return std::unexpected(version.error());
    ready.version = *version;
    if (!version->busy) return ready;
    if (!pause()) {
      ready.stillBusy = true;
      return ready;
    }
    ++ready.waits;
  }
}

std::optional<DeviceData> parseDeviceDataReply(std::span<const uint8_t> reply) {
  if (reply.size() < 17 || reply[0] != 0x0A || reply[1] != 0x02 || reply[2] != 0x0D) {
    return std::nullopt;
  }
  DeviceData d;
  d.device_name.assign(reinterpret_cast<const char*>(&reply[13]), 4);
  const auto nul = d.device_name.find('\0');
  if (nul != std::string::npos) {
    d.device_name.resize(nul);
  }
  return d;
}

static_assert(rateIndexForHz(1'000'000).value() == 0x00);
static_assert(rateIndexForHz(1'000'000'000).value() == 0x0E);
static_assert(rateIndexForHz(125'000'000).value() == 0x0A);
static_assert(!rateIndexForHz(600'000'000).has_value());
static_assert(!rateIndexForHz(3).has_value());

static_assert(buildSimpleTrigger(0x0F, 0)[1] == 0x0F);
static_assert(buildSimpleTrigger(0x0F, 0)[2] == 0x00);
static_assert(buildSimpleTrigger(0x0100, 0)[1] == 0x00);
static_assert(buildSimpleTrigger(0x0100, 0)[2] == 0x01);
static_assert(buildSimpleTrigger(0xFFFF, 0)[8] == 0x00);
static_assert(buildSimpleTrigger(0x8001'0000, 0)[6] == 0x01);
static_assert(buildSimpleTrigger(0x8001'0000, 0)[7] == 0x80);

inline constexpr auto kExampleParamSetting =
    buildParameterSetting(1'000'000, 1600, 1'000'000);
static_assert(kExampleParamSetting.has_value());
static_assert((*kExampleParamSetting)[5] == 0x40 && (*kExampleParamSetting)[6] == 0x42 &&
              (*kExampleParamSetting)[7] == 0x0F && (*kExampleParamSetting)[8] == 0x00);
static_assert((*kExampleParamSetting)[9] == 0x00);
static_assert((*kExampleParamSetting)[10] == 0xA0 && (*kExampleParamSetting)[11] == 0x00);
static_assert((*kExampleParamSetting)[20] == 0x40 && (*kExampleParamSetting)[21] == 0x42 &&
              (*kExampleParamSetting)[22] == 0x0F && (*kExampleParamSetting)[23] == 0x00);

static_assert(buildParameterSetting(1'000'000, -1000, 0).value()[10] == 0x9C);
static_assert(buildParameterSetting(1'000'000, -1000, 0).value()[11] == 0xFF);

static_assert(buildParameterSetting(1'000'000, 1600, 0).value()[13] == 0x00);
static_assert(buildParameterSetting(1'000'000, 1600, 0).value()[20] == 0x00);

static_assert(!buildParameterSetting(600'000'000, 1600, 0).has_value());

static_assert(!buildParameterSetting(1'000'000, 1601, 0).has_value());
static_assert(!buildParameterSetting(1'000'000, 6000, 0).has_value());
static_assert(!centivoltsFromMillivolts(1601).has_value());
static_assert(centivoltsFromMillivolts(1600).value() == 160);

static_assert(buildFramedCommand(FramedCommand::kStop, buildStopPayload()).size() %
                  kFramedCommandAlignment ==
              0);
static_assert(buildFramedCommand(FramedCommand::kParameterSetting,
                                  *buildParameterSetting(1'000'000, 1600, 0))
                      .size() %
                  kFramedCommandAlignment ==
              0);

static_assert(buildPwmStart(PwmPort::kP0, 1'000, 50)[0] == 0x10);
static_assert(buildPwmStart(PwmPort::kP0, 1'000, 50)[1] == 0xE8);
static_assert(buildPwmStart(PwmPort::kP0, 1'000, 50)[2] == 0x03);
static_assert(buildPwmStart(PwmPort::kP0, 1'000, 150)[5] == 100);
static_assert(buildPwmStop(PwmPort::kP3)[0] == 0x13);

static_assert(buildDirectCommand(DirectCommand::kFlush).size() == kDirectCommandSize);
static_assert(buildDirectCommand(DirectCommand::kFlush)[0] == 0x0A);
static_assert(buildDirectCommand(DirectCommand::kFlush)[1] == 0x0B);
static_assert(buildDirectCommand(DirectCommand::kSetResetState,
                                  std::array<uint8_t, 1>{0x01})[2] == 0x01);

}
