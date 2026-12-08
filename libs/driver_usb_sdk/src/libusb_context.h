/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <expected>
#include <memory>
#include <mutex>

struct libusb_context;

namespace bitoscope::plugin_c_sdk {

struct LibusbContextCalls {
  int (*init)(libusb_context** context);
  void (*exit)(libusb_context* context);
};

class LibusbContextShare {
 public:
  explicit LibusbContextShare(LibusbContextCalls calls);
  LibusbContextShare(const LibusbContextShare&) = delete;
  LibusbContextShare& operator=(const LibusbContextShare&) = delete;

  std::expected<std::shared_ptr<libusb_context>, int> acquire();
  long users() const;

 private:
  LibusbContextCalls calls_;
  mutable std::mutex mutex_;
  std::shared_ptr<libusb_context> context_;
};

LibusbContextShare& processLibusbContexts();

}
