/*
 * SPDX-License-Identifier: MIT
 */

#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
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

std::expected<std::vector<bitoscope::plugin::FoundDevice>, std::string> dlaOnUsb() {
  return listDlaOnUsb(wch::makeDlaDeviceSystem);
}

namespace {

using UnitAppearance = std::pair<std::string, std::string>;

bitoscope::plugin::DeviceFailure silentUnitFailure(std::string_view cause) {
  return bitoscope::plugin::DeviceFailure{
      bitoscope::plugin::DeviceProblem::other,
      std::format("no answer to model query{}: unknown USB device; replug it to ask again",
                  cause.empty() ? std::string() : std::format(" ({})", cause))};
}

class SdkDlaUsb final : public DlaUsb {
 public:
  SdkDlaUsb(AnalyzerList analyzers, bool keep_identified_unit_open)
      : analyzers_(std::move(analyzers)), keep_identified_unit_open_(keep_identified_unit_open) {}

  std::expected<DlaIdentity, bitoscope::plugin::DeviceFailure> readIdentity(
      const bitoscope::plugin::FoundDevice& unit) override {
    const UnitAppearance appearance{unit.id, unit.appearanceKey};
    if (isSilent(appearance)) return std::unexpected(silentUnitFailure({}));
    keep(nullptr);
    auto device = std::make_shared<FnirsiDevice>();
    device->findAnalyzersWith(analyzers_);
    bool restart_wanted = false;
    auto identity = device->readIdentityAt(unit, keep_identified_unit_open_, [this, &unit, &restart_wanted] {
      restart_wanted = true;
      return mayRestartOnceMore(unit.id);
    });
    if (identity && !restart_wanted) forgetRestartsOf(unit.id);
    if (identity && keep_identified_unit_open_) keep(std::move(device));
    if (!identity && device->firstQueryUnansweredByUnknownUnit()) {
      rememberSilent(appearance);
      return std::unexpected(silentUnitFailure(identity.error().detail));
    }
    return identity;
  }

  std::expected<OpenedDla, bitoscope::plugin::DeviceFailure> open(
      const bitoscope::plugin::FoundDevice& unit, const std::function<void()>& tell_usb_restart) override {
    if (isSilent(UnitAppearance{unit.id, unit.appearanceKey})) return std::unexpected(silentUnitFailure({}));
    auto device = takeKept();
    if (!device) device = std::make_shared<FnirsiDevice>();
    device->findAnalyzersWith(analyzers_);
    if (auto opened = device->openAt(unit, tell_usb_restart); !opened) return std::unexpected(opened.error());
    const ConnectInfo& info = device->connectInfo();
    UpdateTransportFactory handOver = [device, unit, analyzers = analyzers_]() -> std::unique_ptr<UpdateTransport> {
      return std::make_unique<UsbUpdateTransport>(device->handOverUsb(), unit, analyzers, &isForeignUsbDevice);
    };
    if (device->inBootloader()) {
      const bool bootloaderNext = info.mcu_version.next_start == NextStart::kBootloader;
      std::string description =
          std::format("bootloader running, next start: {}", bootloaderNext ? "bootloader" : "application");
      return OpenedDla{std::move(device), info.device_data.device_name, std::move(description), true, std::move(handOver)};
    }
    std::string description = connectDescription(info.mcu_version);
    std::string device_name = info.device_data.device_name;
    const DlaUsbDriver usb_driver = device->usbDriver();
    return OpenedDla{std::move(device), std::move(device_name), std::move(description), false, std::move(handOver),
                     usb_driver};
  }

 private:
  bool isSilent(const UnitAppearance& appearance) const {
    std::lock_guard lock(mutex_);
    return silent_.contains(appearance);
  }

  void rememberSilent(const UnitAppearance& appearance) {
    std::lock_guard lock(mutex_);
    silent_.insert(appearance);
  }

  bool mayRestartOnceMore(const std::string& unit_id) {
    constexpr int kMostRestartsInSuccession = 3;
    {
      std::lock_guard lock(mutex_);
      int& restarts = restarts_for_identity_[unit_id];
      if (restarts < kMostRestartsInSuccession) {
        ++restarts;
        return true;
      }
    }
    bitoscope::plugin::log(bitoscope::plugin::LogLevel::warning,
                           "DLA {} still answers with wrong bytes after it was told {} times in succession to restart its "
                           "USB; it is not told again before it answers right",
                           unit_id, kMostRestartsInSuccession);
    return false;
  }

  void forgetRestartsOf(const std::string& unit_id) {
    std::lock_guard lock(mutex_);
    restarts_for_identity_.erase(unit_id);
  }

  std::shared_ptr<FnirsiDevice> takeKept() {
    std::lock_guard lock(mutex_);
    return std::exchange(kept_, nullptr);
  }

  void keep(std::shared_ptr<FnirsiDevice> device) {
    std::shared_ptr<FnirsiDevice> closesAfterUnlock;
    std::lock_guard lock(mutex_);
    closesAfterUnlock = std::exchange(kept_, std::move(device));
  }

  const AnalyzerList analyzers_;
  const bool keep_identified_unit_open_;
  mutable std::mutex mutex_;
  std::shared_ptr<FnirsiDevice> kept_;
  std::set<UnitAppearance> silent_;
  std::map<std::string, int> restarts_for_identity_;
};

}

std::unique_ptr<DlaUsb> makeDlaUsb(AnalyzerList analyzers, bool keep_identified_unit_open) {
  return std::make_unique<SdkDlaUsb>(std::move(analyzers), keep_identified_unit_open);
}

bool drivesOneDevice(std::span<const char* const> args) {
  return args.size() >= 2 && args[1] != nullptr && std::string_view(args[1]) == "--device";
}

}
