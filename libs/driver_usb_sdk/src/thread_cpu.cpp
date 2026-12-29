/*
 * SPDX-License-Identifier: MIT
 */

#include "thread_cpu.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace bitoscope::plugin_c_sdk {

#if defined(_WIN32)

namespace {

constexpr uint64_t kFileTimeTicksPerUs = 10;

uint64_t microsecondsOf(const FILETIME& time) {
  return ((uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime) / kFileTimeTicksPerUs;
}

}

std::optional<ThreadCpu> currentThreadCpu() {
  FILETIME created{};
  FILETIME exited{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user) == 0) return std::nullopt;
  return ThreadCpu{microsecondsOf(kernel) + microsecondsOf(user), microsecondsOf(kernel)};
}

#elif defined(__linux__)

namespace {

uint64_t microsecondsOf(const timeval& time) {
  return static_cast<uint64_t>(time.tv_sec) * 1'000'000 + static_cast<uint64_t>(time.tv_usec);
}

}

std::optional<ThreadCpu> currentThreadCpu() {
  rusage use{};
  if (getrusage(RUSAGE_THREAD, &use) != 0) return std::nullopt;
  return ThreadCpu{microsecondsOf(use.ru_utime) + microsecondsOf(use.ru_stime), microsecondsOf(use.ru_stime)};
}

#else

std::optional<ThreadCpu> currentThreadCpu() { return std::nullopt; }

#endif

}
