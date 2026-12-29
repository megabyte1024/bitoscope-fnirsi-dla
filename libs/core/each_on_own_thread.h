/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace bitoscope::host {

struct ThreadIsNotRefused {
  void operator()() const {}
};

template <typename Items, typename Job, typename BeforeThreadStart = ThreadIsNotRefused>
void eachOnOwnThread(Items& items, const Job& job, const BeforeThreadStart& before_thread_start_for_test = {}) {
  std::exception_ptr first_failure;
  std::mutex mutex;
  {
    std::vector<std::jthread> threads;
    for (auto& item : items) {
      const auto work = [&item, &job, &first_failure, &mutex]() noexcept {
        try {
          job(item);
        } catch (...) {
          const std::lock_guard lock(mutex);
          if (!first_failure) first_failure = std::current_exception();
        }
      };
      try {
        before_thread_start_for_test();
        threads.emplace_back(work);
      } catch (const std::exception&) {
        work();
      }
    }
  }
  if (first_failure) std::rethrow_exception(first_failure);
}

}
