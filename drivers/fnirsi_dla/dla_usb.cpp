/*
 * SPDX-License-Identifier: MIT
 */

#include <format>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dla_driver.h"
#include "dla_usb_list.h"
#include "fnirsi_device.h"
#include "usb_update_transport.h"
#include "wch/routed_device_system.h"

namespace fnirsi {

namespace {

std::expected<std::vector<bitoscope::plugin::FoundDevice>, std::string> dlaOnUsb() {
  return listDlaOnUsb(wch::makeDlaDeviceSystem);
}

using UnitAppearance = std::pair<std::string, std::string>;

bitoscope::plugin::DeviceFailure silentUnitFailure(std::string_view cause) {
  return bitoscope::plugin::DeviceFailure{
      bitoscope::plugin::DeviceProblem::other,
      std::format("no answer to model query{}: unknown USB device; replug it to ask again",
                  cause.empty() ? std::string() : std::format(" ({})", cause))};
}

class SdkDlaUsb final : public DlaUsb {
 public:
  explicit SdkDlaUsb(bool keep_identified_unit_open) : keep_identified_unit_open_(keep_identified_unit_open) {}

  std::expected<DlaIdentity, bitoscope::plugin::DeviceFailure> readIdentity(
      const bitoscope::plugin::FoundDevice& unit) override {
    const UnitAppearance appearance{unit.id, unit.appearanceKey};
    if (silent_.contains(appearance)) return std::unexpected(silentUnitFailure({}));
    kept_.reset();
    auto device = std::make_shared<FnirsiDevice>();
    auto identity = device->readIdentityAt(unit, keep_identified_unit_open_);
    if (identity && keep_identified_unit_open_) kept_ = std::move(device);
    if (!identity && device->firstQueryUnansweredByUnknownUnit()) {
      silent_.insert(appearance);
      return std::unexpected(silentUnitFailure(identity.error().detail));
    }
    return identity;
  }

  std::expected<OpenedDla, bitoscope::plugin::DeviceFailure> open(const bitoscope::plugin::FoundDevice& unit) override {
    if (silent_.contains(UnitAppearance{unit.id, unit.appearanceKey})) return std::unexpected(silentUnitFailure({}));
    auto device = kept_ ? std::exchange(kept_, nullptr) : std::make_shared<FnirsiDevice>();
    if (auto opened = device->openAt(unit); !opened) return std::unexpected(opened.error());
    const ConnectInfo& info = device->connectInfo();
    UpdateTransportFactory handOver = [device, unit]() -> std::unique_ptr<UpdateTransport> {
      return std::make_unique<UsbUpdateTransport>(device->handOverUsb(), unit, &dlaOnUsb);
    };
    if (device->inBootloader()) {
      const bool bootloaderNext = info.mcu_version.next_start == NextStart::kBootloader;
      std::string description =
          std::format("bootloader running, next start: {}", bootloaderNext ? "bootloader" : "application");
      return OpenedDla{std::move(device), {}, std::move(description), true, std::move(handOver)};
    }
    std::string description = connectDescription(info.mcu_version);
    std::string device_name = info.device_data.device_name;
    const DlaUsbDriver usb_driver = device->usbDriver();
    return OpenedDla{std::move(device), std::move(device_name), std::move(description), false, std::move(handOver),
                     usb_driver};
  }

 private:
  bool keep_identified_unit_open_;
  std::shared_ptr<FnirsiDevice> kept_;
  std::set<UnitAppearance> silent_;
};

}

std::unique_ptr<DlaUsb> makeDlaUsb(bool keep_identified_unit_open) {
  return std::make_unique<SdkDlaUsb>(keep_identified_unit_open);
}

bool drivesOneDevice(std::span<const char* const> args) {
  return args.size() >= 2 && args[1] != nullptr && std::string_view(args[1]) == "--device";
}

}
