/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "bitoscope_driver_usb.h"
#include "bitoscope_driver_usb_cpp.h"
#include "usb_stream_transport.h"

namespace bitoscope::plugin_c_sdk {

inline constexpr uint32_t kDefaultUsbTransfers = 8;
inline constexpr uint32_t kMinUsbTransfers = 2;
inline constexpr uint32_t kMaxUsbTransfers = 64;
inline constexpr uint32_t kUsbTransferGranuleBytes = 1024;
inline constexpr uint32_t kMaxDefaultTransferBytes = 2 * 1024 * 1024;
inline constexpr uint32_t kMaxUsbTransferBytes = 16 * 1024 * 1024;
inline constexpr uint64_t kDefaultTransferFillMs = 100;
inline constexpr uint64_t kDefaultInFlightMs = 500;
inline constexpr uint64_t kResendInFlightMs = 130;
inline constexpr uint64_t kSilenceFloorMs = 1000;
inline constexpr uint64_t kSilenceTransferPeriods = 3;
inline constexpr uint64_t kDrainLimitMs = 1000;
inline constexpr uint32_t kDrainReadBytes = 1024;
inline constexpr uint32_t kFullDrainReadsBeforeLarger = 64;
inline constexpr uint32_t kLargestDrainReadBytes = 1024 * 1024;
inline constexpr uint32_t kDrainReadTimeoutMs = 20;
inline constexpr uint32_t kStreamPollMs = 10;
inline constexpr uint32_t kResubmitWhileStoppingMs = 3000;
inline constexpr uint64_t kLoopPausedMs = 100;
inline constexpr uint32_t kComeBackPollMs = 100;
inline constexpr uint64_t kLongestComeBackMs = 4000;
inline constexpr uint64_t kQuickMends = 2;
inline constexpr uint32_t kFruitlessMendPauseMs = 20;

std::string_view transferStatusName(TransferStatus status);

uint64_t streamBytesPerSecond(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);

uint32_t defaultTransferBytes(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);
uint32_t defaultTransferCount(uint64_t bytesPerSecond, uint32_t transferBytes, uint64_t inFlightMs);
uint32_t transferCountWithin(uint32_t transfers, uint32_t transferBytes, uint64_t memoryLimitBytes);

uint64_t defaultSilenceLimitMs(uint64_t transferBytes, uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);

uint64_t comeBackLimitMs(uint64_t memoryBytes, uint64_t bytesPerSecond, uint64_t keptBytes);

int runUsbStream(bitoscope_sink* sink, const bitoscope_usb_stream& stream, UsbStreamTransports& transports);

class CppStream {
 public:
  CppStream(plugin::Sink& sink, const plugin::UsbStream& stream);
  CppStream(const CppStream&) = delete;
  CppStream& operator=(const CppStream&) = delete;

  const bitoscope_usb_stream& c() const { return c_; }

 private:
  int failed(std::string_view reason);
  std::string deviceName() const;
  template <typename Call>
  int guarded(Call&& call, std::string_view what);
  static int stop(void* user);
  static int stalled(void* user, char* why, size_t whySize);
  static int started(void* user);
  static int deliver(void* user, const uint8_t* bytes, uint64_t count);
  static int check(void* user, const uint8_t* block, uint64_t number);
  static int resume(void* user, uint64_t block, char* why, size_t whySize);
  static int keepSent(void* user, uint64_t postedBytes, uint64_t* keptBytes);
  static int reopen(void* user, bitoscope_usb_device** device);
  static void mended(void* user, const char* cause, uint64_t downMs);

  plugin::Sink& sink_;
  const plugin::UsbStream& stream_;
  bitoscope_usb_stream c_{};
  bitoscope_usb_resend resend_{};
};

void streamUsbThrough(plugin::Sink& sink, const plugin::UsbStream& stream, UsbStreamTransports& transports);

}
