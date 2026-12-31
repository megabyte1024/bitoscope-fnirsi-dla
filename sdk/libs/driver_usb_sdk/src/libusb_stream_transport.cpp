/*
 * SPDX-License-Identifier: MIT
 */

#include "libusb_stream_transport.h"

#include <libusb.h>

#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "thread_cpu.h"

namespace bitoscope::plugin_c_sdk {

namespace {

constexpr unsigned kNoTimeout = 0;
constexpr long kTeardownPumpUs = 100'000;
constexpr uint8_t kGetStatusRequestType = 0x80;
constexpr uint8_t kGetStatusRequest = 0x00;
constexpr unsigned kPresenceCheckTimeoutMs = 200;
#if defined(__linux__)
constexpr const char* kUsbMemoryLimitFile = "/sys/module/usbcore/parameters/usbfs_memory_mb";
#endif

timeval timevalOf(uint32_t ms) {
  timeval tv{};
  tv.tv_sec = static_cast<decltype(tv.tv_sec)>(ms / 1000);
  tv.tv_usec = static_cast<decltype(tv.tv_usec)>((ms % 1000) * 1000);
  return tv;
}

class LibusbStreamTransport final : public UsbStreamTransport {
 public:
  LibusbStreamTransport(libusb_context* context, libusb_device_handle* handle, uint8_t endpoint)
      : context_(context), handle_(handle), endpoint_(endpoint) {}

  LibusbStreamTransport(const LibusbStreamTransport&) = delete;
  LibusbStreamTransport& operator=(const LibusbStreamTransport&) = delete;

  ~LibusbStreamTransport() override {
    resubmitCompletedFor(0);
    for (auto& t : transfers_) {
      if (inFlight(*t)) libusb_cancel_transfer(t->transfer);
    }
    while (anyInFlight()) {
      timeval tv{0, kTeardownPumpUs};
      libusb_handle_events_timeout_completed(context_, &tv, nullptr);
    }
    for (auto& t : transfers_) release(*t);
    if (rawIoOn_) (void)switchRawIo(false, 0);
  }

  uint64_t nowMs() override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
  }

  std::optional<ThreadCpu> threadCpu() override { return currentThreadCpu(); }

#if defined(__linux__)
  std::optional<uint64_t> memoryLimitBytes() override { return usbMemoryLimitIn(kUsbMemoryLimitFile); }
#endif

  std::expected<uint64_t, UsbError> readNow(std::span<uint8_t> into, uint32_t timeoutMs) override {
    int transferred = 0;
    const int rc = libusb_bulk_transfer(handle_, endpoint_, into.data(), static_cast<int>(into.size()), &transferred,
                                        timeoutMs);
    return bulkReadAnswer(rc, transferred);
  }

  std::expected<void, std::string> allocate(uint32_t transfers, uint32_t transferBytes, bool rawIo) override {
    if (rawIo) {
      if (auto on = switchRawIo(true, transferBytes); !on) return on;
    }
    done_.reserve(transfers);
    transfers_.reserve(transfers);
    for (uint32_t i = 0; i < transfers; ++i) {
      auto t = std::make_unique<Transfer>();
      t->owner = this;
      t->index = i;
      t->size = transferBytes;
      t->buffer = libusb_dev_mem_alloc(handle_, transferBytes);
      t->deviceMemory = t->buffer != nullptr;
      if (t->buffer == nullptr) t->buffer = static_cast<unsigned char*>(std::malloc(transferBytes));
      if (t->buffer == nullptr) {
        return std::unexpected(std::format("no memory for {} transfers of {} bytes", transfers, transferBytes));
      }
      t->transfer = libusb_alloc_transfer(0);
      if (t->transfer == nullptr) {
        release(*t);
        return std::unexpected(std::string("libusb_alloc_transfer failed"));
      }
      libusb_fill_bulk_transfer(t->transfer, handle_, endpoint_, t->buffer, static_cast<int>(transferBytes),
                                &LibusbStreamTransport::completed, t.get(), kNoTimeout);
      transfers_.push_back(std::move(t));
    }
    return {};
  }

  std::span<const uint8_t> received(uint32_t transfer) const override {
    const Transfer& t = *transfers_.at(transfer);
    return {t.buffer, t.size};
  }

  std::expected<void, UsbError> submit(uint32_t transfer) override {
    Transfer& t = *transfers_.at(transfer);
    setInFlight(t, true);
    if (const int rc = libusb_submit_transfer(t.transfer); rc != LIBUSB_SUCCESS) {
      setInFlight(t, false);
      return std::unexpected(usbErrorOf(rc));
    }
    return {};
  }

  void cancel(uint32_t transfer) override { libusb_cancel_transfer(transfers_.at(transfer)->transfer); }

  void resubmitCompletedFor(uint32_t ms) override {
    const std::lock_guard lock(mutex_);
    resubmitUntilMs_ = nowMs() + ms;
  }

  bool deviceIsGone() override {
    uint8_t status[2] = {};
    const int rc = libusb_control_transfer(handle_, kGetStatusRequestType, kGetStatusRequest, 0, 0, status,
                                           sizeof(status), kPresenceCheckTimeoutMs);
    return usbErrorOf(rc).noDevice;
  }

  std::expected<void, UsbError> clearHalt(uint8_t endpoint) override {
    if (const int rc = libusb_clear_halt(handle_, endpoint); rc != LIBUSB_SUCCESS) return std::unexpected(usbErrorOf(rc));
    return {};
  }

  std::expected<void, UsbError> resetDevice() override {
    const int rc = libusb_reset_device(handle_);
    if (rc == LIBUSB_SUCCESS) return {};
    UsbError error = usbErrorOf(rc);
    if (rc == LIBUSB_ERROR_NOT_FOUND) error.noDevice = true;
    return std::unexpected(std::move(error));
  }

  void waitForCompletions(uint32_t timeoutMs, std::vector<TransferDone>& done) override {
    if (takeDone(done)) return;
    timeval tv = timevalOf(timeoutMs);
    libusb_handle_events_timeout_completed(context_, &tv, nullptr);
    (void)takeDone(done);
  }

 private:
  std::expected<void, std::string> switchRawIo([[maybe_unused]] bool on, [[maybe_unused]] uint32_t transferBytes) {
#if defined(_WIN32) && defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x0100010C
    if (libusb_endpoint_supports_raw_io(handle_, endpoint_) != 1) return {};
    if (on) {
      const int limit = libusb_get_max_raw_io_transfer_size(handle_, endpoint_);
      if (limit > 0 && transferBytes > static_cast<uint32_t>(limit)) {
        return std::unexpected(std::format("transfers of {} bytes exceed RAW_IO limit of {} bytes", transferBytes,
                                           limit));
      }
    }
    if (const int code = libusb_endpoint_set_raw_io(handle_, endpoint_, on ? 1 : 0); code != LIBUSB_SUCCESS) {
      return std::unexpected(std::format("RAW_IO could not be switched {}{}", on ? "on: " : "off: ",
                                         libusb_error_name(code)));
    }
    rawIoOn_ = on;
#endif
    return {};
  }

  struct Transfer {
    LibusbStreamTransport* owner = nullptr;
    uint32_t index = 0;
    libusb_transfer* transfer = nullptr;
    unsigned char* buffer = nullptr;
    size_t size = 0;
    bool deviceMemory = false;
    bool inFlight = false;
  };

  static void LIBUSB_CALL completed(libusb_transfer* transfer) {
    auto* t = static_cast<Transfer*>(transfer->user_data);
    LibusbStreamTransport& owner = *t->owner;
    const std::lock_guard lock(owner.mutex_);
    const uint64_t now = owner.nowMs();
    const bool again = transfer->status == LIBUSB_TRANSFER_COMPLETED && now < owner.resubmitUntilMs_;
    if (again && libusb_submit_transfer(transfer) == LIBUSB_SUCCESS) return;
    t->inFlight = false;
    owner.done_.push_back(transferDoneOf(t->index, transfer->status, transfer->actual_length, now));
  }

  bool takeDone(std::vector<TransferDone>& done) {
    const std::lock_guard lock(mutex_);
    if (done_.empty()) return false;
    done.insert(done.end(), done_.begin(), done_.end());
    done_.clear();
    return true;
  }

  bool inFlight(const Transfer& t) {
    const std::lock_guard lock(mutex_);
    return t.inFlight;
  }

  void setInFlight(Transfer& t, bool value) {
    const std::lock_guard lock(mutex_);
    t.inFlight = value;
  }

  bool anyInFlight() {
    const std::lock_guard lock(mutex_);
    for (const auto& t : transfers_) {
      if (t->inFlight) return true;
    }
    return false;
  }

  void release(Transfer& t) {
    if (t.transfer != nullptr) {
      libusb_free_transfer(t.transfer);
      t.transfer = nullptr;
    }
    if (t.buffer != nullptr) {
      if (t.deviceMemory) {
        libusb_dev_mem_free(handle_, t.buffer, t.size);
      } else {
        std::free(t.buffer);
      }
      t.buffer = nullptr;
    }
  }

  libusb_context* context_;
  libusb_device_handle* handle_;
  uint8_t endpoint_;
  bool rawIoOn_ = false;
  std::vector<std::unique_ptr<Transfer>> transfers_;
  std::mutex mutex_;
  std::vector<TransferDone> done_;
  uint64_t resubmitUntilMs_ = 0;
};

}

TransferStatus transferStatusOf(int libusbTransferStatus) {
  switch (libusbTransferStatus) {
    case LIBUSB_TRANSFER_COMPLETED:
      return TransferStatus::completed;
    case LIBUSB_TRANSFER_ERROR:
      return TransferStatus::error;
    case LIBUSB_TRANSFER_TIMED_OUT:
      return TransferStatus::timedOut;
    case LIBUSB_TRANSFER_CANCELLED:
      return TransferStatus::cancelled;
    case LIBUSB_TRANSFER_STALL:
      return TransferStatus::stall;
    case LIBUSB_TRANSFER_NO_DEVICE:
      return TransferStatus::noDevice;
    case LIBUSB_TRANSFER_OVERFLOW:
      return TransferStatus::overflow;
    default:
      return TransferStatus::unknown;
  }
}

std::optional<uint64_t> usbMemoryLimitIn(const std::filesystem::path& file) {
  std::ifstream in(file);
  int64_t mebibytes = 0;
  if (!(in >> mebibytes) || mebibytes <= 0 || mebibytes > UINT32_MAX) return std::nullopt;
  return static_cast<uint64_t>(mebibytes) * 1024 * 1024;
}

UsbError usbErrorOf(int libusbError) {
  UsbError error{libusbError == LIBUSB_ERROR_NO_DEVICE, libusb_error_name(libusbError)};
#if defined(__linux__)
  if (libusbError == LIBUSB_ERROR_NO_MEM) {
    error.name +=
        ": Linux USB memory limit reached. Close other programs that use USB, or raise limit until restart: "
        "echo 64 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb";
  }
#endif
  return error;
}

std::expected<uint64_t, UsbError> bulkReadAnswer(int libusbResult, int transferred) {
  if (libusbResult != LIBUSB_SUCCESS && libusbResult != LIBUSB_ERROR_TIMEOUT) {
    return std::unexpected(usbErrorOf(libusbResult));
  }
  return transferred > 0 ? static_cast<uint64_t>(transferred) : 0;
}

TransferDone transferDoneOf(uint32_t transfer, int libusbTransferStatus, int actualLength, uint64_t completedAtMs) {
  return TransferDone{transfer, transferStatusOf(libusbTransferStatus),
                      actualLength > 0 ? static_cast<uint64_t>(actualLength) : 0, completedAtMs};
}

std::unique_ptr<UsbStreamTransport> makeLibusbStreamTransport(void* context, void* handle, uint8_t endpoint) {
  return std::make_unique<LibusbStreamTransport>(static_cast<libusb_context*>(context),
                                                 static_cast<libusb_device_handle*>(handle), endpoint);
}

}
