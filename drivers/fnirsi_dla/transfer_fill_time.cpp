/*
 * SPDX-License-Identifier: MIT
 */

#include "transfer_fill_time.h"

#include <format>

namespace fnirsi {

namespace {

uint64_t bitsPerSecond(uint64_t rate_hz, uint32_t num_channels) { return rate_hz * num_channels; }

constexpr uint64_t kBitsPerByte = 8;
constexpr uint64_t kMsPerSecond = 1000;
constexpr uint64_t kUsPerSecond = 1'000'000;
constexpr uint64_t kKib = 1024;

}

uint64_t minTransferBytes(uint64_t rate_hz, uint32_t num_channels) {
  const uint64_t bits = bitsPerSecond(rate_hz, num_channels) * kMinTransferFillMs;
  constexpr uint64_t kDivisor = kBitsPerByte * kMsPerSecond;
  return (bits + kDivisor - 1) / kDivisor;
}

std::expected<void, std::string> checkTransferFillTime(uint32_t transfer_kib, uint64_t rate_hz, uint32_t num_channels) {
  if (transfer_kib == 0) {
    return {};
  }
  const uint64_t minimum = minTransferBytes(rate_hz, num_channels);
  const uint64_t bytes = uint64_t{transfer_kib} * kKib;
  if (bytes >= minimum) {
    return {};
  }
  const uint64_t bytes_per_second = bitsPerSecond(rate_hz, num_channels) / kBitsPerByte;
  const uint64_t transfers_per_second = bytes_per_second / bytes;
  const uint64_t fill_us = bytes * kBitsPerByte * kUsPerSecond / bitsPerSecond(rate_hz, num_channels);
  const uint64_t minimum_kib = (minimum + kKib - 1) / kKib;
  return std::unexpected(
      std::format("usb_transfer_kib={} ({} bytes) at {} Hz x {} channels ({} bytes/s) is about {} transfers/s, each "
                  "filling in {} us; minimum is {} bytes ({} ms of data), usb_transfer_kib={} or more: smaller "
                  "transfers at this rate have produced silently wrong data on this device", transfer_kib, bytes,
                  rate_hz, num_channels, bytes_per_second, transfers_per_second, fill_us, minimum, kMinTransferFillMs,
                  minimum_kib));
}

}
