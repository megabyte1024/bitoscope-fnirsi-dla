/*
 * SPDX-License-Identifier: MIT
 */

#include "overflow_advice.h"

#include <format>

#include "numbers_as_text.h"


namespace fnirsi {

void RequestTally::accepted() {
  failed_in_row_ = 0;
  timed_out_in_row_ = 0;
}

void RequestTally::failed(bool timedOut) {
  ++failed_in_row_;
  if (timedOut) ++timed_out_in_row_;
}

void RecentBreak::resumedFrom(uint64_t block) { resumed_from_ = block; }

void RecentBreak::mended(std::string_view cause, uint64_t recoveryMs) {
  break_ = StreamBreak{std::string(cause), recoveryMs};
}

void RecentBreak::arrived(uint64_t block) {
  constexpr uint64_t kBlocksUntilForgotten = 2'048;
  if (break_ && block >= resumed_from_ + kBlocksUntilForgotten - 1) break_.reset();
}

std::string_view reasonOf(const UsbLoss& loss) {
  return loss.askedByDriver ? "driver asked it to restart its USB" : "check USB cable";
}

namespace {

using bitoscope::display_text::withThousands;

std::string overflowedAt(const std::optional<uint64_t>& overflowBlock) {
  const std::string where = overflowBlock ? std::format(" at block {}", withThousands(*overflowBlock)) : std::string();
  return std::format("so analyzer's ring overflowed{}: start again", where);
}

std::string failedResumeAdvice(const RequestTally& resumes, const std::optional<uint64_t>& overflowBlock) {
  const uint32_t failed = resumes.failedInRow();
  const std::string_view how = resumes.allTimedOut() ? "timed out" : "failed";
  return std::format("RESUME over command endpoint {} {} {}, {}", how, failed, failed == 1 ? "time" : "times",
                     overflowedAt(overflowBlock));
}

}

std::string overflowAdvice(const OverflowFacts& facts) {
  if (facts.usbLoss) {
    return std::format("analyzer left USB for {} ms ({}), {}", withThousands(facts.usbLoss->lastedMs),
                       reasonOf(*facts.usbLoss), overflowedAt(facts.overflowBlock));
  }
  if (facts.resumes.failedInRow() > 0) return failedResumeAdvice(facts.resumes, facts.overflowBlock);
  if (facts.lastBreak) {
    return std::format("USB stream broke ({}) and took {} ms to recover, {}", facts.lastBreak->cause,
                       withThousands(facts.lastBreak->recoveryMs), overflowedAt(facts.overflowBlock));
  }
  return "computer did not take samples fast enough: start again, or choose lower sample rate or fewer inputs";
}

}
