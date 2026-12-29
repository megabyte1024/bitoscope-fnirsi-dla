/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace fnirsi::wch {

class RequestsEndWithin {
 public:
  explicit RequestsEndWithin(std::chrono::milliseconds limit);
  ~RequestsEndWithin();
  RequestsEndWithin(const RequestsEndWithin&) = delete;
  RequestsEndWithin& operator=(const RequestsEndWithin&) = delete;

 private:
  std::optional<std::chrono::steady_clock::time_point> end_before_;
};

[[nodiscard]] uint32_t requestWaitMs(uint32_t usual_ms);
[[nodiscard]] uint32_t cancelWaitMs(uint32_t usual_ms);

}
