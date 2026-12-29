/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <mutex>

struct libusb_context;
struct libusb_device;
struct libusb_device_handle;

namespace bitoscope::plugin_c_sdk {

struct LibusbContextCalls {
  int (*init)(libusb_context** context);
  void (*exit)(libusb_context* context);
  std::ptrdiff_t (*list)(libusb_context* context, libusb_device*** devices) = nullptr;
  int (*open)(libusb_device* device, libusb_device_handle** handle) = nullptr;
};

class LibusbContextShare {
 public:
  explicit LibusbContextShare(LibusbContextCalls calls);
  LibusbContextShare(const LibusbContextShare&) = delete;
  LibusbContextShare& operator=(const LibusbContextShare&) = delete;

  std::expected<std::shared_ptr<libusb_context>, int> acquire();
  long users() const;
  std::ptrdiff_t listDevices(libusb_context* context, libusb_device*** devices);
  int openDevice(libusb_device* device, libusb_device_handle** handle);

 private:
  LibusbContextCalls calls_;
  mutable std::mutex mutex_;
  std::mutex deviceRecords_;
  std::shared_ptr<libusb_context> context_;
};

LibusbContextShare& processLibusbContexts();

}
