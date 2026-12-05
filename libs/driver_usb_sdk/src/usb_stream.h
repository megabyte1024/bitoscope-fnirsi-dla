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
inline constexpr uint32_t kMaxDefaultTransferBytes = 1024 * 1024;
inline constexpr uint32_t kMaxUsbTransferBytes = 16 * 1024 * 1024;
inline constexpr uint64_t kDefaultTransferFillMs = 100;
inline constexpr uint64_t kLinkTransferFillMs = 1;
inline constexpr uint64_t kSilenceFloorMs = 1000;
inline constexpr uint64_t kSilenceTransferPeriods = 3;
inline constexpr uint64_t kDrainLimitMs = 1000;
inline constexpr uint32_t kDrainReadBytes = 1024;
inline constexpr uint32_t kDrainReadTimeoutMs = 20;
inline constexpr uint32_t kStreamPollMs = 10;
inline constexpr uint64_t kLoopPausedMs = 100;

std::string_view transferStatusName(TransferStatus status);

uint64_t streamBytesPerSecond(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);

uint32_t defaultTransferBytes(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);
uint32_t linkTransferBytes(uint64_t linkBytesPerSecond);

uint64_t defaultSilenceLimitMs(uint64_t transferBytes, uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples);

int runUsbStream(bitoscope_sink* sink, const bitoscope_usb_stream& stream, UsbStreamTransport& transport);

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
  static int halted(void* user, uint64_t received, uint64_t* valid);
  static int stalled(void* user, char* why, size_t whySize);
  static int started(void* user);
  static int convert(void* user, const uint8_t* device, uint64_t units, uint8_t* samples);
  static int deliver(void* user, const uint8_t* bytes, uint64_t count);

  plugin::Sink& sink_;
  const plugin::UsbStream& stream_;
  uint64_t outUnitBytes_;
  bitoscope_usb_stream c_{};
};

void streamUsbThrough(plugin::Sink& sink, const plugin::UsbStream& stream, UsbStreamTransport& transport);

}
