/*
 * SPDX-License-Identifier: MIT
 */

#include "libusb_bus.h"

#include <libusb.h>

#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <span>
#include <utility>
#include <vector>

#include "libusb_context.h"
#include "libusb_stream_transport.h"
#include "usb_checks.h"

namespace bitoscope::plugin_c_sdk {

namespace {

constexpr int kMaxUsbPortPathDepth = 7;
constexpr int kUnreferenceDevices = 1;

std::optional<UsbDeviceRecord> recordOf(libusb_device* device) {
  libusb_device_descriptor descriptor{};
  if (libusb_get_device_descriptor(device, &descriptor) != LIBUSB_SUCCESS) return std::nullopt;
  UsbDeviceRecord record;
  record.vendorId = descriptor.idVendor;
  record.productId = descriptor.idProduct;
  record.bus = libusb_get_bus_number(device);
  record.address = libusb_get_device_address(device);
  std::array<uint8_t, kMaxUsbPortPathDepth> ports{};
  const int portCount = libusb_get_port_numbers(device, ports.data(), static_cast<int>(ports.size()));
  if (portCount > 0) record.ports.assign(ports.begin(), ports.begin() + portCount);
  return record;
}

std::expected<std::string, UsbCall> stringOf(libusb_device_handle* handle, uint8_t index) {
  if (index == 0) return std::string();
  constexpr size_t kMaxStringBytes = 256;
  std::array<unsigned char, kMaxStringBytes> text{};
  const int length = libusb_get_string_descriptor_ascii(handle, index, text.data(), static_cast<int>(text.size()));
  if (length < 0) return std::unexpected(usbCallOf(length));
  return std::string(reinterpret_cast<const char*>(text.data()), static_cast<size_t>(length));
}

#if !defined(__linux__)
std::expected<UsbStrings, UsbCall> namesOf(libusb_device_handle* handle, const libusb_device_descriptor& descriptor) {
  auto manufacturer = stringOf(handle, descriptor.iManufacturer);
  if (!manufacturer) return std::unexpected(std::move(manufacturer.error()));
  auto product = stringOf(handle, descriptor.iProduct);
  if (!product) return std::unexpected(std::move(product.error()));
  return UsbStrings{std::move(*manufacturer), std::move(*product)};
}

std::expected<std::vector<uint8_t>, UsbCall> deviceDescriptorOf(libusb_device_handle* handle) {
  std::vector<uint8_t> answer(LIBUSB_DT_DEVICE_SIZE);
  const int length = libusb_get_descriptor(handle, LIBUSB_DT_DEVICE, 0, answer.data(), static_cast<int>(answer.size()));
  if (length < 0) return std::unexpected(usbCallOf(length));
  answer.resize(static_cast<size_t>(length));
  return answer;
}

std::expected<UsbStrings, UsbCall> stringsAskedOf(libusb_device* device, const UsbDeviceRecord& record) {
  libusb_device_descriptor descriptor{};
  if (const int read = libusb_get_device_descriptor(device, &descriptor); read != LIBUSB_SUCCESS) {
    return std::unexpected(usbCallOf(read));
  }
  libusb_device_handle* handle = nullptr;
  if (const int opened = processLibusbContexts().openDevice(device, &handle); opened != LIBUSB_SUCCESS) {
    return std::unexpected(usbCallOf(opened));
  }
  auto kind = UsbCallKind::other;
  const auto textOf = [&kind](UsbCall call) {
    kind = call.kind;
    return std::move(call.name);
  };
  auto strings =
      stringsWhileAnsweringRight(record, [&] { return deviceDescriptorOf(handle).transform_error(textOf); },
                                 [&] { return namesOf(handle, descriptor).transform_error(textOf); });
  libusb_close(handle);
  if (!strings) return std::unexpected(UsbCall{kind, std::move(strings.error())});
  return std::move(*strings);
}
#endif

class LibusbBus : public UsbBus {
 public:
  explicit LibusbBus(std::shared_ptr<libusb_context> context) : shared_(std::move(context)), context_(shared_.get()) {}
  LibusbBus(const LibusbBus&) = delete;
  LibusbBus& operator=(const LibusbBus&) = delete;
  ~LibusbBus() override { releaseList(); }

  std::expected<std::vector<UsbDeviceRecord>, std::string> enumerate() override {
    releaseList();
    libusb_device** list = nullptr;
    const std::ptrdiff_t count = processLibusbContexts().listDevices(context_, &list);
    if (count < 0) {
      return std::unexpected(std::format("listing USB devices failed: {}", libusb_error_name(static_cast<int>(count))));
    }
    list_ = list;
    count_ = static_cast<size_t>(count);
    std::vector<UsbDeviceRecord> records;
    records.reserve(count_);
    for (libusb_device* device : devices()) {
      if (auto record = recordOf(device)) records.push_back(std::move(*record));
    }
    return records;
  }

  ExclusiveOpenResult tryExclusiveOpen(const FoundUsbDevice& found) override {
    for (libusb_device* device : devices()) {
      if (libusb_get_bus_number(device) != found.bus || libusb_get_device_address(device) != found.address) {
        continue;
      }
      libusb_device_handle* handle = nullptr;
      const int result = processLibusbContexts().openDevice(device, &handle);
      if (result == LIBUSB_SUCCESS) libusb_close(handle);
      return exclusiveOpenResultOf(result);
    }
    return {ExclusiveOpenOutcome::failed, "device no longer on bus"};
  }

  std::expected<UsbStrings, std::string> strings(const UsbDeviceRecord& record) override {
#if defined(__linux__)
    return usbStringsWithoutAskingDevice(systemLinuxUsbCheckSeams().sysfsDevices, record);
#else
    for (libusb_device* device : devices()) {
      if (libusb_get_bus_number(device) != record.bus || libusb_get_device_address(device) != record.address) {
        continue;
      }
      auto strings = stringsAskedOf(device, record);
      if (!strings) return std::unexpected(std::move(strings.error().name));
      return std::move(*strings);
    }
    return std::unexpected(std::string("device no longer on bus"));
#endif
  }

 private:
  std::span<libusb_device*> devices() const { return {list_, count_}; }

  void releaseList() {
    if (list_ == nullptr) return;
    libusb_free_device_list(list_, kUnreferenceDevices);
    list_ = nullptr;
    count_ = 0;
  }

  std::shared_ptr<libusb_context> shared_;
  libusb_context* context_ = nullptr;
  libusb_device** list_ = nullptr;
  size_t count_ = 0;
};


class LibusbDeviceSystem final : public UsbDeviceSystem {
 public:
  explicit LibusbDeviceSystem(std::shared_ptr<libusb_context> context)
      : shared_(std::move(context)), context_(shared_.get()) {}
  LibusbDeviceSystem(const LibusbDeviceSystem&) = delete;
  LibusbDeviceSystem& operator=(const LibusbDeviceSystem&) = delete;
  ~LibusbDeviceSystem() override {
    releaseList();
    close();
  }

  std::expected<std::vector<UsbDeviceRecord>, UsbCall> list() override {
    releaseList();
    libusb_device** list = nullptr;
    const std::ptrdiff_t count = processLibusbContexts().listDevices(context_, &list);
    if (count < 0) return std::unexpected(usbCallOf(static_cast<int>(count)));
    list_ = list;
    listed_.clear();
    std::vector<UsbDeviceRecord> records;
    for (libusb_device* device : std::span<libusb_device*>(list_, static_cast<size_t>(count))) {
      if (auto record = recordOf(device)) {
        records.push_back(std::move(*record));
        listed_.push_back(device);
      }
    }
    return records;
  }

  UsbCall open(size_t listed) override {
    const int result = processLibusbContexts().openDevice(listed_.at(listed), &handle_);
    releaseList();
    if (result != LIBUSB_SUCCESS) handle_ = nullptr;
    return usbCallOf(result);
  }

  UsbCall claim(uint8_t interfaceNumber) override {
    return usbCallOf(libusb_claim_interface(handle_, interfaceNumber));
  }

  void release(uint8_t interfaceNumber) override {
    if (handle_ != nullptr) (void)libusb_release_interface(handle_, interfaceNumber);
  }

  void close() override {
    if (handle_ == nullptr) return;
    libusb_close(handle_);
    handle_ = nullptr;
  }

  std::expected<UsbStrings, UsbCall> strings(size_t listed) override {
    libusb_device* const device = listed_.at(listed);
    const auto record = recordOf(device);
    if (!record) return std::unexpected(usbCallOf(LIBUSB_ERROR_NO_DEVICE));
#if defined(__linux__)
    auto known = usbStringsWithoutAskingDevice(systemLinuxUsbCheckSeams().sysfsDevices, *record);
    if (!known) return std::unexpected(UsbCall{UsbCallKind::noDevice, std::move(known.error())});
    return std::move(*known);
#else
    return stringsAskedOf(device, *record);
#endif
  }

  std::expected<std::string, UsbCall> string(UsbStringKind kind) override {
    libusb_device_descriptor descriptor{};
    if (const int read = libusb_get_device_descriptor(libusb_get_device(handle_), &descriptor); read != LIBUSB_SUCCESS) {
      return std::unexpected(usbCallOf(read));
    }
    switch (kind) {
      case UsbStringKind::manufacturer:
        return stringOf(handle_, descriptor.iManufacturer);
      case UsbStringKind::product:
        return stringOf(handle_, descriptor.iProduct);
      case UsbStringKind::serialNumber:
        break;
    }
    return stringOf(handle_, descriptor.iSerialNumber);
  }

  UsbLinkSpeed speed() override {
    if (handle_ == nullptr) return UsbLinkSpeed::unknown;
    return usbLinkSpeedOf(libusb_get_device_speed(libusb_get_device(handle_)));
  }

  UsbCall bulk(uint8_t endpoint, std::span<uint8_t> data, uint32_t timeoutMs) override {
    int transferred = 0;
    const int result = libusb_bulk_transfer(handle_, endpoint, data.data(), static_cast<int>(data.size()),
                                            &transferred, timeoutMs);
    UsbCall call = usbCallOf(result);
    call.transferred = transferred > 0 ? static_cast<size_t>(transferred) : 0;
    return call;
  }

  UsbCall control(const UsbSetup& setup, std::span<uint8_t> data, uint32_t timeoutMs) override {
    const int result = libusb_control_transfer(handle_, setup.requestType, setup.request, setup.value, setup.index,
                                               data.data(), static_cast<uint16_t>(data.size()), timeoutMs);
    if (result < 0) return usbCallOf(result);
    UsbCall call = usbCallOf(LIBUSB_SUCCESS);
    call.transferred = static_cast<size_t>(result);
    return call;
  }

  UsbCall clearHalt(uint8_t endpoint) override { return usbCallOf(libusb_clear_halt(handle_, endpoint)); }

  std::unique_ptr<UsbStreamTransport> streamTransport(uint8_t endpoint) override {
    return makeLibusbStreamTransport(context_, handle_, endpoint);
  }

  void* libusbContext() override { return context_; }
  void* libusbHandle() override { return handle_; }

 private:
  void releaseList() {
    if (list_ == nullptr) return;
    libusb_free_device_list(list_, kUnreferenceDevices);
    list_ = nullptr;
    listed_.clear();
  }

  std::shared_ptr<libusb_context> shared_;
  libusb_context* context_ = nullptr;
  libusb_device** list_ = nullptr;
  std::vector<libusb_device*> listed_;
  libusb_device_handle* handle_ = nullptr;
};

}

UsbCallKind usbCallKindOf(int libusbResult) {
  switch (libusbResult) {
    case LIBUSB_SUCCESS:
      return UsbCallKind::ok;
    case LIBUSB_ERROR_ACCESS:
      return UsbCallKind::access;
    case LIBUSB_ERROR_BUSY:
      return UsbCallKind::busy;
    case LIBUSB_ERROR_NO_DEVICE:
      return UsbCallKind::noDevice;
    case LIBUSB_ERROR_NOT_FOUND:
      return UsbCallKind::notFound;
    case LIBUSB_ERROR_TIMEOUT:
      return UsbCallKind::timeout;
    case LIBUSB_ERROR_PIPE:
      return UsbCallKind::halted;
    case LIBUSB_ERROR_NOT_SUPPORTED:
      return UsbCallKind::notSupported;
    default:
      return UsbCallKind::other;
  }
}

UsbCall usbCallOf(int libusbResult) {
  return UsbCall{usbCallKindOf(libusbResult), libusb_error_name(libusbResult), 0};
}

UsbLinkSpeed usbLinkSpeedOf(int libusbSpeed) {
  switch (libusbSpeed) {
    case LIBUSB_SPEED_LOW:
      return UsbLinkSpeed::low;
    case LIBUSB_SPEED_FULL:
      return UsbLinkSpeed::full;
    case LIBUSB_SPEED_HIGH:
      return UsbLinkSpeed::high;
    case LIBUSB_SPEED_SUPER:
      return UsbLinkSpeed::super;
    case LIBUSB_SPEED_UNKNOWN:
      return UsbLinkSpeed::unknown;
    default:
      break;
  }
  return libusbSpeed > LIBUSB_SPEED_SUPER ? UsbLinkSpeed::superPlus : UsbLinkSpeed::unknown;
}

ExclusiveOpenResult exclusiveOpenResultOf(int libusbOpenResult) {
  switch (usbCallKindOf(libusbOpenResult)) {
    case UsbCallKind::ok:
      return {ExclusiveOpenOutcome::opened, {}};
    case UsbCallKind::access:
    case UsbCallKind::busy:
      return {ExclusiveOpenOutcome::held, libusb_error_name(libusbOpenResult)};
    case UsbCallKind::notSupported:
      return {ExclusiveOpenOutcome::noWinUsbDriver, libusb_error_name(libusbOpenResult)};
    default:
      return {ExclusiveOpenOutcome::failed, libusb_error_name(libusbOpenResult)};
  }
}

std::expected<std::unique_ptr<UsbBus>, std::string> makeLibusbBus() {
  auto context = processLibusbContexts().acquire();
  if (!context) return std::unexpected(std::format("USB initialization failed: {}", libusb_error_name(context.error())));
  return std::make_unique<LibusbBus>(std::move(*context));
}

std::expected<std::vector<UsbDeviceRecord>, std::string> listUsbDevices() {
  return makeLibusbBus().and_then([](std::unique_ptr<UsbBus>&& bus) { return bus->enumerate(); });
}

std::expected<std::unique_ptr<UsbDeviceSystem>, UsbCall> makeLibusbDeviceSystem() {
  auto context = processLibusbContexts().acquire();
  if (!context) return std::unexpected(usbCallOf(context.error()));
  return std::make_unique<LibusbDeviceSystem>(std::move(*context));
}

}
