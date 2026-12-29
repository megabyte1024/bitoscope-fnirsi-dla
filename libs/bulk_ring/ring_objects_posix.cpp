/*
 * SPDX-License-Identifier: MIT
 */

#include "ring_objects.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <optional>
#include <system_error>
#include <thread>

#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/statvfs.h>
#endif

#include "bulk_ring.h"
#include "numbers_as_text.h"

namespace bitoscope::bulk_ring {

using display_text::withThousands;

namespace {

std::string errnoMessage(int error) {
  return std::format("{} (errno {})", std::generic_category().message(error), error);
}

struct ObjectPath {
  char text[kMaxNameLength + 2] = {};
};

ObjectPath objectPath(std::string_view name) {
  ObjectPath path;
  path.text[0] = '/';
  const size_t n = (std::min)(name.size(), kMaxNameLength);
  std::memcpy(path.text + 1, name.data(), n);
  return path;
}

#if defined(__APPLE__)
constexpr auto kSemaphorePollInterval = std::chrono::microseconds(50);
#endif

#if defined(__linux__)

std::string sizeText(uint64_t bytes) {
  constexpr uint64_t kMiB = 1024 * 1024;
  constexpr uint64_t kGiB = 1024 * kMiB;
  const uint64_t unit = bytes < kGiB ? kMiB : kGiB;
  return std::format("{}.{} {}", bytes / unit, bytes % unit * 10 / unit, unit == kGiB ? "GiB" : "MiB");
}

std::optional<uint64_t> freeSharedMemory(int fd) {
  struct statvfs space {};
  if (::fstatvfs(fd, &space) != 0) return std::nullopt;
  const bool has_no_size_limit = space.f_blocks == 0;
  if (has_no_size_limit) return std::nullopt;
  return uint64_t{space.f_bavail} * space.f_frsize;
}

std::expected<void, std::string> reserve(int fd, uint64_t bytes) {
  const auto lacksRoom = [&] {
    const auto free = freeSharedMemory(fd);
    return free && *free < bytes ? free : std::nullopt;
  };
  const auto refusal = [bytes](uint64_t free) {
    return std::unexpected(std::format("shared memory (/dev/shm) has {} free, and ring needs {}: free some of it, make it "
                                       "larger (container: option --shm-size) or choose smaller ring",
                                       sizeText(free), sizeText(bytes)));
  };
  if (const auto left_to_others = lacksRoom()) return refusal(*left_to_others);
  int error = 0;
  do {
    error = ::posix_fallocate(fd, 0, static_cast<off_t>(bytes));
  } while (error == EINTR);
  if (error == 0) return {};
  if (error == ENOSPC) {
    if (const auto free = lacksRoom()) return refusal(*free);
  }
  return std::unexpected(std::format("cannot reserve {} of shared memory: {}", sizeText(bytes), errnoMessage(error)));
}

#endif

}

std::expected<SharedMapping, std::string> SharedMapping::create(std::string_view name, uint64_t bytes) {
  std::string kept(name);
  const ObjectPath object = objectPath(name);
  const int fd = ::shm_open(object.text, O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) {
    const int error = errno;
    if (error == EEXIST) {
      return std::unexpected(std::format("cannot create ring \"{}\": mapping of that name already exists", name));
    }
    return std::unexpected(std::format("cannot create ring \"{}\": shm_open: {}", name, errnoMessage(error)));
  }
  if (::ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
    const int error = errno;
    ::close(fd);
    ::shm_unlink(object.text);
    return std::unexpected(std::format("cannot size ring \"{}\" to {} bytes: {}", name, withThousands(bytes),
                                       errnoMessage(error)));
  }
#if defined(__linux__)
  if (auto reserved = reserve(fd, bytes); !reserved) {
    ::close(fd);
    ::shm_unlink(object.text);
    return std::unexpected(std::format("cannot create ring \"{}\": {}", name, reserved.error()));
  }
#endif
  void* view = ::mmap(nullptr, static_cast<size_t>(bytes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  const int error = errno;
  ::close(fd);
  if (view == MAP_FAILED) {
    ::shm_unlink(object.text);
    return std::unexpected(std::format("cannot map ring \"{}\": {}", name, errnoMessage(error)));
  }
  constexpr bool created = true;
  return SharedMapping(std::move(kept), created, view, Unmap{static_cast<size_t>(bytes), nullptr});
}

std::expected<SharedMapping, std::string> SharedMapping::open(std::string_view name) {
  std::string kept(name);
  const int fd = ::shm_open(objectPath(name).text, O_RDWR, 0);
  if (fd < 0) {
    const int error = errno;
    if (error == ENOENT) {
      return std::unexpected(std::format("there is no ring named \"{}\"", name));
    }
    return std::unexpected(std::format("cannot open ring \"{}\": shm_open: {}", name, errnoMessage(error)));
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    const int error = errno;
    ::close(fd);
    return std::unexpected(std::format("cannot size ring \"{}\": {}", name, errnoMessage(error)));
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
    return std::unexpected(std::format("cannot map ring \"{}\": {}", name, errnoMessage(error)));
  }
  constexpr bool created = false;
  return SharedMapping(std::move(kept), created, view, Unmap{bytes, nullptr});
}

void SharedMapping::Unmap::operator()(uint8_t* base) const noexcept { ::munmap(base, bytes); }

void SharedMapping::unlink(std::string_view name) noexcept { ::shm_unlink(objectPath(name).text); }

std::expected<WakeObject, std::string> WakeObject::create(std::string_view ring_name, std::string_view name) {
  std::string kept(name);
  const ObjectPath path = objectPath(name);
  sem_t* sem = ::sem_open(path.text, O_CREAT | O_EXCL, 0600, 0u);
  if (sem == SEM_FAILED) {
    const int error = errno;
    if (error == EEXIST) {
      return std::unexpected(std::format("cannot create ring \"{}\": its wake-up semaphore \"{}\" already exists",
                                         ring_name, name));
    }
    return std::unexpected(std::format("cannot create wake-up semaphore \"{}\" of ring \"{}\": sem_open: {}", name,
                                       ring_name, errnoMessage(error)));
  }
  constexpr bool created = true;
  return WakeObject(std::move(kept), created, sem);
}

std::expected<WakeObject, std::string> WakeObject::open(std::string_view ring_name, std::string_view name) {
  std::string kept(name);
  const ObjectPath path = objectPath(name);
  sem_t* sem = ::sem_open(path.text, 0);
  if (sem == SEM_FAILED) {
    const int error = errno;
    return std::unexpected(std::format("ring \"{}\": cannot open its wake-up semaphore \"{}\": sem_open: {}", ring_name,
                                       name, errnoMessage(error)));
  }
  constexpr bool created = false;
  return WakeObject(std::move(kept), created, sem);
}

void WakeObject::Close::operator()(void* handle) const noexcept { ::sem_close(static_cast<sem_t*>(handle)); }

void WakeObject::unlink(std::string_view name) noexcept { ::sem_unlink(objectPath(name).text); }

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
