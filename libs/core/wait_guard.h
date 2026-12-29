/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <functional>
#include <string_view>

namespace bitoscope::wait_guard {

class NoWaitThread {
 public:
  using Report = std::function<void(std::string_view call)>;

  explicit NoWaitThread(Report report = {});
  ~NoWaitThread();
  NoWaitThread(const NoWaitThread&) = delete;
  NoWaitThread& operator=(const NoWaitThread&) = delete;

  void reportWait(std::string_view call) const;

 private:
  Report report_;
  const NoWaitThread* before_;
};

void mayWait(std::string_view call);

}
