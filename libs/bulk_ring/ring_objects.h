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

class SharedMapping {
 public:
  static std::expected<SharedMapping, std::string> create(std::string_view name, uint64_t bytes);
  static std::expected<SharedMapping, std::string> open(std::string_view name);

  SharedMapping(SharedMapping&&) noexcept = default;
  ~SharedMapping() {
    if (created_) removeName();
  }

  uint8_t* base() const { return view_.get(); }
  size_t bytes() const { return view_.get_deleter().bytes; }
  void removeName() noexcept {
    if (view_ && std::exchange(named_, false)) unlink(name_);
  }

 private:
  struct Unmap {
    size_t bytes;
    void* section;
    void operator()(uint8_t* base) const noexcept;
  };

  SharedMapping(std::string name, bool created, void* view, Unmap unmap) noexcept
      : name_(std::move(name)), created_(created), view_(static_cast<uint8_t*>(view), unmap) {}
  static void unlink(std::string_view name) noexcept;

  std::string name_;
  bool created_;
  bool named_ = true;
  std::unique_ptr<uint8_t, Unmap> view_;
};

class WakeObject {
 public:
  enum class Wait { Woken, TimedOut, Failed };

  static std::expected<WakeObject, std::string> create(std::string_view ring_name, std::string_view name);
  static std::expected<WakeObject, std::string> open(std::string_view ring_name, std::string_view name);

  WakeObject(WakeObject&&) noexcept = default;
  ~WakeObject() {
    if (created_) removeName();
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

  WakeObject(std::string name, bool created, void* handle) noexcept
      : name_(std::move(name)), created_(created), handle_(handle) {}
  static void unlink(std::string_view name) noexcept;

  std::string name_;
  bool created_;
  bool named_ = true;
  std::unique_ptr<void, Close> handle_;
};

}
