/*
 * SPDX-License-Identifier: MIT
 */

#include "libusb_context.h"

#include <libusb.h>

namespace bitoscope::plugin_c_sdk {

LibusbContextShare::LibusbContextShare(LibusbContextCalls calls) : calls_(calls) {}

std::expected<std::shared_ptr<libusb_context>, int> LibusbContextShare::acquire() {
  const std::lock_guard lock(mutex_);
  if (context_) return context_;
  libusb_context* context = nullptr;
  if (const int result = calls_.init(&context); result != LIBUSB_SUCCESS) return std::unexpected(result);
  context_ = std::shared_ptr<libusb_context>(context, calls_.exit);
  return context_;
}

long LibusbContextShare::users() const {
  const std::lock_guard lock(mutex_);
  return context_ ? context_.use_count() - 1 : 0;
}

std::ptrdiff_t LibusbContextShare::listDevices(libusb_context* context, libusb_device*** devices) {
  const std::lock_guard one(deviceRecords_);
  return calls_.list(context, devices);
}

int LibusbContextShare::openDevice(libusb_device* device, libusb_device_handle** handle) {
  const std::lock_guard one(deviceRecords_);
  return calls_.open(device, handle);
}

LibusbContextShare& processLibusbContexts() {
  constexpr auto list = [](libusb_context* context, libusb_device*** devices) -> std::ptrdiff_t {
    return libusb_get_device_list(context, devices);
  };
  constexpr auto open = [](libusb_device* device, libusb_device_handle** handle) { return libusb_open(device, handle); };
  static LibusbContextShare share({libusb_init, libusb_exit, list, open});
  return share;
}

}
