/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <new>
#include <string>
#include <string_view>
#include <utility>

namespace bitoscope::host {

inline constexpr std::string_view kOutOfMemory = "out of memory";
inline constexpr std::size_t kLongestTextThatTakesNoMemory = 15;
static_assert(kOutOfMemory.size() <= kLongestTextThatTakesNoMemory);

template <typename Make>
std::string textOrOutOfMemory(Make&& make) {
  try {
    return std::forward<Make>(make)();
  } catch (const std::bad_alloc&) {
    return std::string(kOutOfMemory);
  }
}

template <typename Call>
void callThoughItMayThrow(Call&& call) noexcept {
  try {
    std::forward<Call>(call)();
  } catch (...) {
  }
}

}
