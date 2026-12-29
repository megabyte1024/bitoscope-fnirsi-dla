/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_objects.h"

#include <format>
#include <system_error>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "numbers_as_text.h"

namespace bitoscope::bulk_ring {

using display_text::withThousands;

namespace {

std::string systemMessage(DWORD code) {
  std::string text = std::system_category().message(static_cast<int>(code));
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
    text.pop_back();
  }
  return std::format("{} (error {})", text, code);
}

std::wstring objectName(std::string_view name) {
  return std::format(L"Local\\{}", std::wstring(name.begin(), name.end()));
}

}

std::expected<SharedMapping, std::string> SharedMapping::create(std::string_view name, uint64_t bytes) {
  std::string kept(name);
  const std::wstring object = objectName(name);
  HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                      static_cast<DWORD>(bytes >> 32), static_cast<DWORD>(bytes & 0xFFFFFFFFu),
                                      object.c_str());
  if (section == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(std::format("cannot create ring \"{}\" of {} bytes: {}", name, withThousands(bytes),
                                       systemMessage(error)));
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(section);
    return std::unexpected(std::format("cannot create ring \"{}\": mapping of that name already exists", name));
  }
  void* view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(bytes));
  if (view == nullptr) {
    const DWORD error = GetLastError();
    CloseHandle(section);
    return std::unexpected(std::format("cannot map ring \"{}\" of {} bytes: {}", name, withThousands(bytes),
                                       systemMessage(error)));
  }
  constexpr bool created = true;
  return SharedMapping(std::move(kept), created, view, Unmap{static_cast<size_t>(bytes), section});
}

std::expected<SharedMapping, std::string> SharedMapping::open(std::string_view name) {
  std::string kept(name);
  const std::wstring object = objectName(name);
  HANDLE section = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, object.c_str());
  if (section == nullptr) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND) {
      return std::unexpected(std::format("there is no ring named \"{}\"", name));
    }
    return std::unexpected(std::format("cannot open ring \"{}\": {}", name, systemMessage(error)));
  }
  void* view = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0);
  if (view == nullptr) {
    const DWORD error = GetLastError();
    CloseHandle(section);
    return std::unexpected(std::format("cannot map ring \"{}\": {}", name, systemMessage(error)));
  }
  MEMORY_BASIC_INFORMATION info{};
  if (VirtualQuery(view, &info, sizeof(info)) == 0) {
    const DWORD error = GetLastError();
    UnmapViewOfFile(view);
    CloseHandle(section);
    return std::unexpected(std::format("cannot size ring \"{}\": {}", name, systemMessage(error)));
  }
  constexpr bool created = false;
  return SharedMapping(std::move(kept), created, view, Unmap{static_cast<size_t>(info.RegionSize), section});
}

void SharedMapping::Unmap::operator()(uint8_t* base) const noexcept {
  UnmapViewOfFile(base);
  CloseHandle(section);
}

void SharedMapping::unlink([[maybe_unused]] std::string_view name) noexcept {}

void WakeObject::unlink([[maybe_unused]] std::string_view name) noexcept {}

std::expected<WakeObject, std::string> WakeObject::create(std::string_view ring_name, std::string_view name) {
  std::string kept(name);
  const std::wstring object = objectName(name);
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, object.c_str());
  if (event == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(std::format("cannot create wake-up event \"{}\" of ring \"{}\": {}", name, ring_name,
                                       systemMessage(error)));
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(event);
    return std::unexpected(std::format("cannot create ring \"{}\": its wake-up event \"{}\" already exists", ring_name,
                                       name));
  }
  constexpr bool created = true;
  return WakeObject(std::move(kept), created, event);
}

std::expected<WakeObject, std::string> WakeObject::open(std::string_view ring_name, std::string_view name) {
  std::string kept(name);
  const std::wstring object = objectName(name);
  HANDLE event = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, object.c_str());
  if (event == nullptr) {
    const DWORD error = GetLastError();
    return std::unexpected(std::format("ring \"{}\": cannot open its wake-up event \"{}\": {}", ring_name, name,
                                       systemMessage(error)));
  }
  constexpr bool created = false;
  return WakeObject(std::move(kept), created, event);
}

void WakeObject::Close::operator()(void* handle) const noexcept { CloseHandle(handle); }

void WakeObject::signal() const noexcept { SetEvent(handle_.get()); }

WakeObject::Wait WakeObject::wait(uint64_t timeout_ms) const noexcept {
  switch (WaitForSingleObject(handle_.get(), static_cast<DWORD>(timeout_ms))) {
    case WAIT_OBJECT_0:
      return Wait::Woken;
    case WAIT_TIMEOUT:
      return Wait::TimedOut;
    default:
      return Wait::Failed;
  }
}

}
