/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace fnirsi {

class RequestTally {
 public:
  void accepted();
  void failed(bool timedOut);
  uint32_t failedInRow() const { return failed_in_row_; }
  bool allTimedOut() const { return failed_in_row_ > 0 && timed_out_in_row_ == failed_in_row_; }

 private:
  uint32_t failed_in_row_ = 0;
  uint32_t timed_out_in_row_ = 0;
};

struct StreamBreak {
  std::string cause;
  uint64_t recoveryMs = 0;
};

class RecentBreak {
 public:
  void resumedFrom(uint64_t block);
  void mended(std::string_view cause, uint64_t recoveryMs);
  void arrived(uint64_t block);
  const std::optional<StreamBreak>& value() const { return break_; }

 private:
  uint64_t resumed_from_ = 0;
  std::optional<StreamBreak> break_;
};

struct UsbLoss {
  uint64_t lastedMs = 0;
  bool askedByDriver = false;
};

std::string_view reasonOf(const UsbLoss& loss);

struct OverflowFacts {
  std::optional<uint64_t> overflowBlock;
  RequestTally resumes;
  std::optional<StreamBreak> lastBreak;
  std::optional<UsbLoss> usbLoss{};
};

std::string overflowAdvice(const OverflowFacts& facts);

}
