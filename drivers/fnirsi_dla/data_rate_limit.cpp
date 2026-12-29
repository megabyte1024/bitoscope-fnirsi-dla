/*
 * SPDX-License-Identifier: MIT
 */

#include "data_rate_limit.h"

#include <format>
#include <optional>

#include "channel_padding.h"
#include "fnirsi_protocol.h"

namespace fnirsi {

namespace {

uint64_t bitsPerSecond(uint64_t rate_hz, uint32_t recorded) { return rate_hz * recorded; }

std::optional<uint64_t> highestRateThatFits(uint32_t recorded, DlaUsbLink link) {
  std::optional<uint64_t> best;
  for (const auto& entry : kRateTable) {
    if (bitsPerSecond(entry.hz, recorded) <= maxDataRateBitsPerSecond(link) && (!best || entry.hz > *best)) {
      best = entry.hz;
    }
  }
  return best;
}

}

std::string rateCeilingReason(uint32_t inputs, DlaUsbLink link) {
  std::string recorded_counts = "1";
  for (uint32_t count = 2; count < inputs; count *= 2) recorded_counts += std::format(", {}", count);
  if (link == DlaUsbLink::usb2) {
    return std::format("analyzer is on USB 2, which carries at most {} Mbit/s (rate x channels it records: {} or {}); "
                       "use USB 3 port and USB 3 cable for higher rates",
                       kMaxUsb2DataRateBitsPerSecond / 1'000'000, recorded_counts, inputs);
  }
  return std::format("DLA records at most 2 Gbit/s (rate x channels it records: {} or {}); above that it loses samples "
                     "with nothing in its stream to show it", recorded_counts, inputs);
}

std::optional<uint64_t> rateCeilingHz(uint32_t selected_channels, uint32_t inputs, DlaUsbLink link) {
  const uint32_t recorded = paddedChannelCount(selected_channels, inputs);
  if (recorded == 0) return std::nullopt;
  return highestRateThatFits(recorded, link);
}

}
