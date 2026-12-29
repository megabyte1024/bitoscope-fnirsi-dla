/*
 * SPDX-License-Identifier: MIT
 */

#include "wch/request_end.h"

#include <algorithm>

namespace fnirsi::wch {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

thread_local std::optional<Clock::time_point> end_of_requests;

uint32_t waitMs(uint32_t usual_ms, milliseconds shortest) {
  if (!end_of_requests) return usual_ms;
  const auto left = std::chrono::duration_cast<milliseconds>(*end_of_requests - Clock::now());
  return static_cast<uint32_t>((std::min)((std::max)(left, shortest), milliseconds(usual_ms)).count());
}

}

RequestsEndWithin::RequestsEndWithin(milliseconds limit) : end_before_(end_of_requests) {
  if (limit == milliseconds::max()) return;
  const Clock::time_point end = Clock::now() + limit;
  end_of_requests = end_before_ ? (std::min)(*end_before_, end) : end;
}

RequestsEndWithin::~RequestsEndWithin() { end_of_requests = end_before_; }

uint32_t requestWaitMs(uint32_t usual_ms) {
  constexpr milliseconds kShortestRequest{50};
  return waitMs(usual_ms, kShortestRequest);
}

uint32_t cancelWaitMs(uint32_t usual_ms) {
  constexpr milliseconds kShortestCancel{200};
  return waitMs(usual_ms, kShortestCancel);
}

}
