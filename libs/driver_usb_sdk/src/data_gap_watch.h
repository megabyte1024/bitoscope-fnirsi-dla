/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "thread_cpu.h"

namespace bitoscope::plugin_c_sdk {

inline constexpr uint64_t kDataGapReportMs = 100;

struct DataGap {
  uint64_t fromMs = 0;
  uint64_t lengthMs = 0;
  uint64_t usbWaitMs = 0;
  uint64_t longestWaitMs = 0;
  uint64_t checkMs = 0;
  uint64_t handOverMs = 0;
  uint64_t resubmitMs = 0;
  uint64_t mendMs = 0;
  uint64_t elsewhereMs = 0;
  uint64_t quietMs = 0;
  uint64_t completedBeforeTakenMs = 0;
  uint64_t takenAtOnce = 0;
  std::optional<ThreadCpu> threadCpu;
};

struct DataGapPlace {
  uint64_t streamByte = 0;
  uint32_t transfers = 0;
  uint64_t ringHighestSlots = 0;
  uint64_t ringSlots = 0;
};

uint64_t dataGapReportOverMs(uint64_t transferBytes, uint64_t bytesPerSecond);

std::string dataGapLine(const DataGap& gap, const DataGapPlace& place);

class DataGapWatch {
 public:
  DataGapWatch(uint64_t startMs, uint64_t reportOverMs, std::optional<ThreadCpu> startCpu);

  void waited(uint64_t ms);
  void checkBegan(uint64_t atMs);
  void checkEnded(uint64_t atMs);
  void handedOver(uint64_t ms);
  void resubmitted(uint64_t ms);
  void mendBegan(uint64_t atMs);
  void mendEnded(uint64_t atMs);
  void completed(uint64_t atMs);
  std::optional<DataGap> dataTaken(uint64_t nowMs, uint64_t completedAtMs, uint64_t takenAtOnce,
                                   std::optional<ThreadCpu> cpu);

 private:
  uint64_t startMs_;
  uint64_t reportOverMs_;
  uint64_t fromMs_;
  uint64_t lastCompletionMs_;
  uint64_t waitMs_ = 0;
  uint64_t longestWaitMs_ = 0;
  uint64_t handOverMs_ = 0;
  uint64_t resubmitMs_ = 0;
  uint64_t mendMs_ = 0;
  uint64_t checkMs_ = 0;
  uint64_t longestQuietMs_ = 0;
  uint64_t mendBeganMs_ = 0;
  uint64_t handOverAtMendMs_ = 0;
  uint64_t checkAtMendMs_ = 0;
  uint64_t checkBeganMs_ = 0;
  uint64_t handOverAtCheckMs_ = 0;
  std::optional<ThreadCpu> lastCpu_;
};

}
