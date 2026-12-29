/*
 * SPDX-License-Identifier: MIT
 */

#include "dla_driver.h"

#include <format>
#include <thread>
#include <utility>

#include "dla_model.h"
#include "fnirsi_protocol.h"

namespace fnirsi {

namespace plugin = bitoscope::plugin;

namespace {

plugin::DeviceFailure notServed(std::string_view device_name) {
  return {plugin::DeviceProblem::notSupported,
          std::format("{} is not supported yet; driver serves {} and {} only", dlaDisplayName(device_name),
                      kDla16Plus.display_name, kDla32Plus.display_name)};
}

void sleepFor(std::chrono::milliseconds delay) { std::this_thread::sleep_for(delay); }

}

DlaSession::DlaSession(const DlaModel& model, std::shared_ptr<SampleStreamDevice> device, std::string name,
                       FirmwareUpdateSetup update, DlaUsbDriver usb_driver)
    : device_(std::move(device)),
      name_(std::move(name)),
      gate_(std::make_shared<UpdateGate>()),
      gated_(std::make_shared<GatedDevice>(device_, gate_)),
      capture_lock_(std::make_shared<CaptureLock>()),
      analyzer_(model, gated_, usb_driver, capture_lock_),
      generator_(gated_, capture_lock_),
      update_(std::move(update), gate_) {}

DlaSession::~DlaSession() { plugin::log(plugin::LogLevel::info, "closing {}", name_); }

plugin::LogicAnalyzer* DlaSession::logicAnalyzer() { return &analyzer_; }

plugin::SignalGenerator* DlaSession::signalGenerator() { return &generator_; }

std::expected<plugin::CommandAnswer, std::string> DlaSession::command(std::string_view facet,
                                                                      std::span<const uint8_t> payload) {
  if (facet != bitoscope::ipc::firmware::kFacetName) return Session::command(facet, payload);
  return update_.command(payload);
}

DlaBootloaderSession::DlaBootloaderSession(std::shared_ptr<SampleStreamDevice> device, std::string name,
                                           FirmwareUpdateSetup update)
    : device_(std::move(device)),
      name_(std::move(name)),
      gate_(std::make_shared<UpdateGate>()),
      update_(std::move(update), gate_) {}

std::expected<plugin::CommandAnswer, std::string> DlaBootloaderSession::command(std::string_view facet,
                                                                                std::span<const uint8_t> payload) {
  if (facet != bitoscope::ipc::firmware::kFacetName) return Session::command(facet, payload);
  return update_.command(payload);
}

DlaBootloaderSession::~DlaBootloaderSession() { plugin::log(plugin::LogLevel::info, "closing {}", name_); }

DlaDriver::DlaDriver(DlaUsb& usb, std::chrono::milliseconds open_retry_delay, OpenRetrySleep sleep,
                     FirmwareUpdateTuning update_tuning)
    : usb_(usb),
      open_retry_delay_(open_retry_delay),
      sleep_(sleep ? std::move(sleep) : OpenRetrySleep(&sleepFor)),
      update_tuning_(std::move(update_tuning)) {}

namespace {

std::vector<plugin::UsbId> dlaUsbIds() {
  const auto idOf = [](std::string_view manufacturer, std::string_view product) {
    return plugin::UsbId{kVendorId, kProductId, kInterfaceNumber, std::string(kDlaFamilyName),
                         std::string(manufacturer), std::string(product)};
  };
  std::vector<plugin::UsbId> ids{idOf(kUsbManufacturer, {})};
  for (const DlaModel& model : kDlaModels) {
    ids.push_back(idOf(kOpenFirmwareUsbManufacturer, model.open_firmware_usb_product));
  }
  return ids;
}

}

plugin::DriverDescription DlaDriver::description() {
  plugin::DriverDescription description;
  description.displayName = std::string(kDlaFamilyName);
  description.version = std::string(kDlaDriverVersion);
  description.transport = plugin::Transport::usb;
  description.finder = plugin::usbFinder(dlaUsbIds());
  description.identify = [this](const plugin::FoundDevice& unit, plugin::Device& device) {
    return identify(unit, device);
  };
  description.open = [this](const plugin::FoundDevice& unit, plugin::Device&, plugin::Progress& progress) {
    return open(unit, progress);
  };
  return description;
}

std::expected<void, plugin::DeviceFailure> DlaDriver::identify(const plugin::FoundDevice& unit,
                                                               plugin::Device& device) {
  auto identity = usb_.readIdentity(unit);
  if (!identity) return std::unexpected(std::move(identity.error()));
  if (identity->in_bootloader) {
    (void)device.setName(kDlaBootloaderDisplayName);
    if (auto added = device.add(firmwareUpdateFacetInfo(true, {})); !added) {
      return std::unexpected(plugin::DeviceFailure{plugin::DeviceProblem::other, std::move(added.error())});
    }
    return {};
  }
  const std::string& device_name = identity->device_name;
  const DlaModel* const model = dlaModelNamed(device_name);
  if (model == nullptr) return std::unexpected(notServed(device_name));
  const auto refused = [](std::string why) {
    return std::unexpected(plugin::DeviceFailure{plugin::DeviceProblem::other, std::move(why)});
  };
  (void)device.setName(dlaListedName(device_name, identity->usb_driver));
  if (auto added = device.add(dlaAnalyzerInfo(*model, identity->usb_link)); !added) return refused(std::move(added.error()));
  if (auto added = device.add(dlaGeneratorInfo()); !added) return refused(std::move(added.error()));
  if (auto added = device.add(firmwareUpdateFacetInfo(false, device_name)); !added) {
    return refused(std::move(added.error()));
  }
  return {};
}

std::expected<std::unique_ptr<plugin::Session>, plugin::DeviceFailure> DlaDriver::open(const plugin::FoundDevice& unit,
                                                                                       plugin::Progress& progress) {
  const std::function<void()> report_usb_restart = [&progress] {
    (void)progress.report(plugin::ProgressCode::waitingForDevice, "analyzer restarts its USB");
  };
  auto opened = usb_.open(unit, report_usb_restart);
  if (!opened && opened.error().problem == plugin::DeviceProblem::other) {
    plugin::log(plugin::LogLevel::warning, "failed to open DLA {}: {}; trying once more in {} ms", unit.id,
                opened.error().detail, open_retry_delay_.count());
    sleep_(open_retry_delay_);
    opened = usb_.open(unit, report_usb_restart);
  }
  if (!opened) return std::unexpected(std::move(opened.error()));
  if (opened->in_bootloader) {
    const std::string name = std::format("{} {}", kDlaBootloaderDisplayName, unit.id);
    plugin::log(plugin::LogLevel::info, "connected to {} ({})", name, opened->description);
    FirmwareUpdateSetup update{true, {}, std::move(opened->update_transport), update_tuning_};
    return std::make_unique<DlaBootloaderSession>(std::move(opened->device), name, std::move(update));
  }
  const DlaModel* const model = dlaModelNamed(opened->device_name);
  if (model == nullptr) return std::unexpected(notServed(opened->device_name));
  const std::string name = std::format("{} {}", dlaListedName(opened->device_name, opened->usb_driver), unit.id);
  plugin::log(plugin::LogLevel::info, "connected to {} ({})", name, opened->description);
  FirmwareUpdateSetup update{false, opened->device_name, std::move(opened->update_transport), update_tuning_};
  return std::make_unique<DlaSession>(*model, std::move(opened->device), name, std::move(update),
                                      opened->usb_driver);
}

}
