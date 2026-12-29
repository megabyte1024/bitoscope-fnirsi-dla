/*
 * SPDX-License-Identifier: MIT
 */

#include "wait_guard.h"

#include <cstdio>
#include <cstdlib>
#include <utility>

namespace bitoscope::wait_guard {

namespace {

thread_local const NoWaitThread* marked = nullptr;

}

NoWaitThread::NoWaitThread(Report report) : report_(std::move(report)), before_(std::exchange(marked, this)) {}

NoWaitThread::~NoWaitThread() { marked = before_; }

void NoWaitThread::reportWait(std::string_view call) const {
  if (report_) {
    report_(call);
    return;
  }
  std::fprintf(stderr, "wait on thread that must not wait: %.*s\n", static_cast<int>(call.size()), call.data());
#ifndef NDEBUG
  std::abort();
#endif
}

void mayWait(std::string_view call) {
  if (marked != nullptr) marked->reportWait(call);
}

}
