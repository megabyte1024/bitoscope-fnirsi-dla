/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace bitoscope::bulk_ring {

enum class NameIs { created, opened };

class SharedMapping {
 public:
  struct Unmap {
    size_t bytes;
    void* section;
    void operator()(uint8_t* base) const noexcept;
  };

  static std::expected<SharedMapping, std::string> open(std::string_view name);

  SharedMapping(std::string name, NameIs name_is, void* view, Unmap unmap) noexcept
      : name_(std::move(name)), name_is_(name_is), view_(static_cast<uint8_t*>(view), unmap) {}
  SharedMapping(SharedMapping&&) noexcept = default;
  ~SharedMapping() {
    if (name_is_ == NameIs::created) removeName();
  }

  uint8_t* base() const { return view_.get(); }
  size_t bytes() const { return view_.get_deleter().bytes; }
  void removeName() noexcept {
    if (view_ && std::exchange(named_, false)) unlink(name_);
  }

 private:
  static void unlink(std::string_view name) noexcept;

  std::string name_;
  NameIs name_is_;
  bool named_ = true;
  std::unique_ptr<uint8_t, Unmap> view_;
};

class WakeObject {
 public:
  enum class Wait { Woken, TimedOut, Failed };

  static std::expected<WakeObject, std::string> open(std::string_view ring_name, std::string_view name);

  WakeObject(std::string name, NameIs name_is, void* handle) noexcept
      : name_(std::move(name)), name_is_(name_is), handle_(handle) {}
  WakeObject(WakeObject&&) noexcept = default;
  ~WakeObject() {
    if (name_is_ == NameIs::created) removeName();
  }

  void signal() const noexcept;
  Wait wait(uint64_t timeout_ms) const noexcept;
  void removeName() noexcept {
    if (handle_ && std::exchange(named_, false)) unlink(name_);
  }

 private:
  struct Close {
    void operator()(void* handle) const noexcept;
  };

  static void unlink(std::string_view name) noexcept;

  std::string name_;
  NameIs name_is_;
  bool named_ = true;
  std::unique_ptr<void, Close> handle_;
};

}
