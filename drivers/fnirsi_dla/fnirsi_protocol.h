/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "crc32.h"
#include "dla_model.h"

namespace fnirsi {

inline constexpr uint16_t kVendorId = 0x1a86;
inline constexpr uint16_t kProductId = 0x5537;
inline constexpr std::string_view kUsbManufacturer = "WCH";
inline constexpr std::string_view kOpenFirmwareUsbManufacturer = "FNIRSI";
inline constexpr uint8_t kInterfaceNumber = 0;

inline constexpr uint8_t kEndpointCommandOut = 0x02;
inline constexpr uint8_t kEndpointCommandIn = 0x82;
inline constexpr uint8_t kEndpointSampleDataIn = 0x81;

inline constexpr size_t kDirectCommandSize = 512;
inline constexpr size_t kFramedCommandAlignment = 2048;
inline constexpr size_t kFramedLeadingPadding = 8;

enum class DirectCommand : uint8_t {
  kGetMcuVersion = 0x81,
  kGetDeviceData = 0x10,
  kFlush = 0x0B,
  kSetResetState = 0x87,
  kGetStreamState = 0xA3,
  kWriteFpgaRegister = 0xA0,
  kReadFpgaRegister = 0xA1,
  kRestartUsb = 0xA6,
  kResume = 0xA8,
};

inline constexpr uint16_t kFpgaDesignIdRegister = 0xE1;
inline constexpr uint16_t kGlitchWidthRegister = 0x00E2;
inline constexpr uint16_t kUnfilteredInputsRegister = 0x00E3;
inline constexpr uint16_t kUnfilteredInputs17To32Register = 0x00E4;

constexpr std::array<uint8_t, kDirectCommandSize> buildDirectCommand(
    DirectCommand cmd, std::span<const uint8_t> payload = {});

enum class NextStart { kApplication, kBootloader };

struct McuVersion {
  bool application_running = false;
  NextStart next_start = NextStart::kApplication;
  int firmware_major = 0;
  int firmware_minor = 0;
  bool own_firmware = false;
  bool busy = false;
  uint8_t bootloader_mark = 0;
  std::string_view bootloader_model;
  std::optional<int32_t> applied_threshold_millivolts;
};

std::optional<McuVersion> parseMcuVersionReply(std::span<const uint8_t> reply);

std::string connectDescription(const McuVersion& version);

std::optional<uint16_t> parseFpgaRegisterReply(std::span<const uint8_t> reply);

std::array<uint8_t, 4> fpgaRegisterWritePayload(uint16_t reg, uint16_t value);

std::expected<void, std::string> parseFpgaRegisterWriteReply(std::span<const uint8_t> reply);

std::array<uint8_t, 4> blockNumberPayload(uint64_t block);

struct BlockReply {
  bool done = false;
  uint8_t reason = 0;
  uint32_t block = 0;
  uint32_t oldestHeld = 0;
  uint32_t sent = 0;
};

std::expected<BlockReply, std::string> parseBlockReply(std::span<const uint8_t> reply);

struct BlockRefusal {
  bool final = false;
  std::string why;
};

BlockRefusal blockRefusal(const BlockReply& reply);

std::optional<std::string> fpgaRefusal(const DlaModel& model, const McuVersion& version,
                                       std::optional<uint16_t> design);

struct ReadyWait {
  int waits = 0;
  bool stillBusy = false;
  McuVersion version{};
};

std::expected<ReadyWait, std::string> waitWhileBusy(
    const std::function<std::expected<McuVersion, std::string>()>& ask, const std::function<bool()>& pause);

struct DeviceData {
  std::string device_name;
};

std::optional<DeviceData> parseDeviceDataReply(std::span<const uint8_t> reply);

enum class FramedCommand : uint8_t {
  kParameterSetting = 0x11,
  kSimpleTrigger = 0x12,
  kStop = 0x15,
  kPwmControl = 0x17,
  kExit = 0x18,
};

constexpr std::vector<uint8_t> buildFramedCommand(FramedCommand cmd,
                                                   std::span<const uint8_t> payload);

struct RateTableEntry {
  uint8_t index;
  uint64_t hz;
};

inline constexpr std::array<RateTableEntry, 15> kRateTable{{
    {0x00, 1'000'000},
    {0x01, 2'000'000},
    {0x02, 4'000'000},
    {0x03, 5'000'000},
    {0x04, 10'000'000},
    {0x05, 20'000'000},
    {0x06, 25'000'000},
    {0x07, 40'000'000},
    {0x08, 50'000'000},
    {0x09, 100'000'000},
    {0x0A, 125'000'000},
    {0x0B, 200'000'000},
    {0x0C, 250'000'000},
    {0x0D, 500'000'000},
    {0x0E, 1'000'000'000},
}};

constexpr std::optional<uint8_t> rateIndexForHz(uint64_t hz);

inline constexpr size_t kParameterSettingSize = 28;
inline constexpr size_t kSimpleTriggerSize = 37;

constexpr std::optional<int16_t> centivoltsFromMillivolts(int32_t millivolts);

constexpr std::expected<std::array<uint8_t, kParameterSettingSize>, std::string>
buildParameterSetting(uint64_t sample_rate_hz, int32_t threshold_millivolts,
                       uint32_t depth_samples);

constexpr std::array<uint8_t, kSimpleTriggerSize> buildSimpleTrigger(
    uint32_t channel_mask, uint16_t kept_blocks);

constexpr std::array<uint8_t, 0> buildStopPayload();

enum class PwmPort : uint8_t {
  kP0 = 0x10,
  kP1 = 0x11,
  kP2 = 0x12,
  kP3 = 0x13,
};

constexpr std::array<uint8_t, 9> buildPwmStart(PwmPort port, uint32_t freq_hz,
                                                uint32_t duty_percent);
constexpr std::array<uint8_t, 1> buildPwmStop(PwmPort port);

}

#include "fnirsi_protocol.inl"
