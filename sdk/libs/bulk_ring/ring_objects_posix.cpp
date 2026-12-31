/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_objects.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <system_error>
#include <thread>

#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ring_object_names.h"

namespace bitoscope::bulk_ring {

std::string systemErrorText(int error) {
  return std::format("{} (errno {})", std::generic_category().message(error), error);
}

ObjectPath systemObjectName(std::string_view name) noexcept {
  ObjectPath path;
  path.text[0] = '/';
  const size_t n = (std::min)(name.size(), kMaxNameLength);
  std::memcpy(path.text + 1, name.data(), n);
  return path;
}

#if defined(__APPLE__)
namespace {

constexpr auto kSemaphorePollInterval = std::chrono::microseconds(50);

}
#endif

std::expected<SharedMapping, std::string> SharedMapping::open(std::string_view name) {
  std::string kept(name);
  const int fd = ::shm_open(systemObjectName(name).text, O_RDWR, 0);
  if (fd < 0) {
    const int error = errno;
    if (error == ENOENT) {
      return std::unexpected(std::format("there is no ring named \"{}\"", name));
    }
    return std::unexpected(std::format("cannot open ring \"{}\": shm_open: {}", name, systemErrorText(error)));
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    const int error = errno;
    ::close(fd);
    return std::unexpected(std::format("cannot size ring \"{}\": {}", name, systemErrorText(error)));
  }
  if (st.st_size < static_cast<off_t>(sizeof(layout::ControlBlock))) {
    ::close(fd);
    return std::unexpected(std::format("ring \"{}\": mapping holds {} bytes, less than {}-byte control block", name,
                                       st.st_size, sizeof(layout::ControlBlock)));
  }
  const size_t bytes = static_cast<size_t>(st.st_size);
  void* view = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  const int error = errno;
  ::close(fd);
  if (view == MAP_FAILED) {
    return std::unexpected(std::format("cannot map ring \"{}\": {}", name, systemErrorText(error)));
  }
  return SharedMapping(std::move(kept), NameIs::opened, view, Unmap{bytes, nullptr});
}

void SharedMapping::Unmap::operator()(uint8_t* base) const noexcept { ::munmap(base, bytes); }

void SharedMapping::unlink(std::string_view name) noexcept { ::shm_unlink(systemObjectName(name).text); }

std::expected<WakeObject, std::string> WakeObject::open(std::string_view ring_name, std::string_view name) {
  std::string kept(name);
  const ObjectPath path = systemObjectName(name);
  sem_t* sem = ::sem_open(path.text, 0);
  if (sem == SEM_FAILED) {
    const int error = errno;
    return std::unexpected(std::format("ring \"{}\": cannot open its wake-up semaphore \"{}\": sem_open: {}", ring_name,
                                       name, systemErrorText(error)));
  }
  return WakeObject(std::move(kept), NameIs::opened, sem);
}

void WakeObject::Close::operator()(void* handle) const noexcept { ::sem_close(static_cast<sem_t*>(handle)); }

void WakeObject::unlink(std::string_view name) noexcept { ::sem_unlink(systemObjectName(name).text); }

void WakeObject::signal() const noexcept { ::sem_post(static_cast<sem_t*>(handle_.get())); }

WakeObject::Wait WakeObject::wait(uint64_t timeout_ms) const noexcept {
  sem_t* sem = static_cast<sem_t*>(handle_.get());
#if defined(__APPLE__)
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    if (::sem_trywait(sem) == 0) {
      return Wait::Woken;
    }
    if (errno != EAGAIN && errno != EINTR) {
      return Wait::Failed;
    }
    if (std::chrono::steady_clock::now() >= until) {
      return Wait::TimedOut;
    }
    std::this_thread::sleep_for(kSemaphorePollInterval);
  }
#else
  timespec until{};
  if (::clock_gettime(CLOCK_REALTIME, &until) != 0) {
    return Wait::Failed;
  }
  until.tv_sec += static_cast<time_t>(timeout_ms / 1000);
  until.tv_nsec += static_cast<long>((timeout_ms % 1000) * 1'000'000);
  if (until.tv_nsec >= 1'000'000'000) {
    until.tv_sec += 1;
    until.tv_nsec -= 1'000'000'000;
  }
  for (;;) {
    if (::sem_timedwait(sem, &until) == 0) {
      return Wait::Woken;
    }
    if (errno != EINTR) {
      return errno == ETIMEDOUT ? Wait::TimedOut : Wait::Failed;
    }
  }
#endif
}

}
