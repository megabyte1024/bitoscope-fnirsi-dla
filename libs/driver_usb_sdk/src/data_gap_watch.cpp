/*
 * SPDX-License-Identifier: MIT
 */

#include "data_gap_watch.h"

#include <algorithm>
#include <format>

#include "numbers_as_text.h"

namespace bitoscope::plugin_c_sdk {

uint64_t dataGapReportOverMs(uint64_t transferBytes, uint64_t bytesPerSecond) {
  if (bytesPerSecond == 0) return kDataGapReportMs;
  return kDataGapReportMs + (transferBytes * 1000 + bytesPerSecond - 1) / bytesPerSecond;
}

std::string dataGapLine(const DataGap& gap, const DataGapPlace& place) {
  const auto n = [](uint64_t value) { return display_text::withThousands(value); };
  const std::string cpu =
      gap.threadCpu ? std::format("stream thread on CPU for {} ms ({} ms in kernel)", n(gap.threadCpu->totalUs / 1'000),
                                  n(gap.threadCpu->kernelUs / 1'000))
                    : std::string("stream thread CPU time not measured");
  return std::format(
      "USB data gap of {} ms from {} ms after stream start, at byte {} of USB stream: {} ms waiting for USB (longest "
      "wait {} ms), {} ms in block check, {} ms in hand-over, {} ms in resubmission, {} ms in mend, "
      "{} ms elsewhere; {}; libusb quiet for {} ms at most; transfer that ended it completed {} ms before it was "
      "taken, {} of {} taken at once; ring held at most {} of {} slots",
      n(gap.lengthMs), n(gap.fromMs), n(place.streamByte), n(gap.usbWaitMs), n(gap.longestWaitMs), n(gap.checkMs),
      n(gap.handOverMs), n(gap.resubmitMs), n(gap.mendMs), n(gap.elsewhereMs), cpu, n(gap.quietMs),
      n(gap.completedBeforeTakenMs), n(gap.takenAtOnce), n(place.transfers), n(place.ringHighestSlots),
      n(place.ringSlots));
}

DataGapWatch::DataGapWatch(uint64_t startMs, uint64_t reportOverMs, std::optional<ThreadCpu> startCpu)
    : startMs_(startMs),
      reportOverMs_(reportOverMs),
      fromMs_(startMs),
      lastCompletionMs_(startMs),
      lastCpu_(startCpu) {}

void DataGapWatch::waited(uint64_t ms) {
  waitMs_ += ms;
  longestWaitMs_ = (std::max)(longestWaitMs_, ms);
}

void DataGapWatch::checkBegan(uint64_t atMs) {
  checkBeganMs_ = atMs;
  handOverAtCheckMs_ = handOverMs_;
}

void DataGapWatch::checkEnded(uint64_t atMs) {
  checkMs_ += (atMs - checkBeganMs_) - (handOverMs_ - handOverAtCheckMs_);
}

void DataGapWatch::handedOver(uint64_t ms) { handOverMs_ += ms; }

void DataGapWatch::resubmitted(uint64_t ms) { resubmitMs_ += ms; }

void DataGapWatch::mendBegan(uint64_t atMs) {
  mendBeganMs_ = atMs;
  handOverAtMendMs_ = handOverMs_;
  checkAtMendMs_ = checkMs_;
}

void DataGapWatch::mendEnded(uint64_t atMs) {
  mendMs_ += (atMs - mendBeganMs_) - (handOverMs_ - handOverAtMendMs_) - (checkMs_ - checkAtMendMs_);
}

void DataGapWatch::completed(uint64_t atMs) {
  if (atMs <= lastCompletionMs_) return;
  longestQuietMs_ = (std::max)(longestQuietMs_, atMs - lastCompletionMs_);
  lastCompletionMs_ = atMs;
}

namespace {

std::optional<ThreadCpu> cpuBetween(const std::optional<ThreadCpu>& from, const std::optional<ThreadCpu>& to) {
  if (!from || !to || to->totalUs < from->totalUs || to->kernelUs < from->kernelUs) return std::nullopt;
  return ThreadCpu{to->totalUs - from->totalUs, to->kernelUs - from->kernelUs};
}

}

std::optional<DataGap> DataGapWatch::dataTaken(uint64_t nowMs, uint64_t completedAtMs, uint64_t takenAtOnce,
                                               std::optional<ThreadCpu> cpu) {
  std::optional<DataGap> gap;
  const uint64_t lengthMs = nowMs - fromMs_;
  if (lengthMs > reportOverMs_) {
    const uint64_t namedMs = waitMs_ + checkMs_ + handOverMs_ + resubmitMs_ + mendMs_;
    gap = DataGap{fromMs_ - startMs_,
                  lengthMs,
                  waitMs_,
                  longestWaitMs_,
                  checkMs_,
                  handOverMs_,
                  resubmitMs_,
                  mendMs_,
                  lengthMs > namedMs ? lengthMs - namedMs : 0,
                  longestQuietMs_,
                  nowMs - completedAtMs,
                  takenAtOnce,
                  cpuBetween(lastCpu_, cpu)};
  }
  fromMs_ = nowMs;
  lastCpu_ = cpu;
  waitMs_ = 0;
  longestWaitMs_ = 0;
  checkMs_ = 0;
  handOverMs_ = 0;
  resubmitMs_ = 0;
  mendMs_ = 0;
  longestQuietMs_ = 0;
  return gap;
}

}