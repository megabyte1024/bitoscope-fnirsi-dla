/*
 * SPDX-License-Identifier: MIT
 */

#include <system_error>
#include <thread>

#include "bitoscope_driver_cpp.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace bitoscope::plugin {

namespace {

constexpr int kPausesBetweenLooks = 4096;

#if defined(_WIN32)

void giveLowestPriority(std::jthread& thread) { SetThreadPriority(thread.native_handle(), THREAD_PRIORITY_IDLE); }

void pauseProcessor() { YieldProcessor(); }

#else

void giveLowestPriority([[maybe_unused]] std::jthread& thread) {
#if defined(SCHED_IDLE)
  const sched_param parameter{};
  pthread_setschedparam(thread.native_handle(), SCHED_IDLE, &parameter);
#endif
}

void pauseProcessor() {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield");
#endif
}

#endif

void waitAwake(const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    for (int i = 0; i < kPausesBetweenLooks; ++i) pauseProcessor();
  }
}

}

CoreKeeper::CoreKeeper() {
  try {
    thread_ = std::jthread(waitAwake);
    giveLowestPriority(thread_);
  } catch (const std::system_error& error) {
    log(LogLevel::warning, "no processor core is kept awake: {}", error.what());
  }
}

CoreKeeper::~CoreKeeper() {
  thread_.request_stop();
#if defined(_WIN32)
  if (thread_.joinable()) SetThreadPriority(thread_.native_handle(), THREAD_PRIORITY_NORMAL);
#endif
}

}
