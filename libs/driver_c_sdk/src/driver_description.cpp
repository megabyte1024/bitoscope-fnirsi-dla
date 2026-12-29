/*
 * SPDX-License-Identifier: MIT
 */

#include "driver_description.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "device_finder.h"
#include "driver_source.h"
#include "identity_cache.h"
#include "numbers_as_text.h"
#include "plugin_model.h"
#include "plugin_version.h"
#include "plugin_session.h"

namespace bitoscope::plugin_c_sdk {

using display_text::withThousands;

namespace {

std::string inMs(std::chrono::milliseconds time) { return withThousands(static_cast<uint64_t>(time.count())); }

bool empty(const char* text) { return text == nullptr || text[0] == '\0'; }

std::optional<InterfaceKind> sessionKind(bitoscope_transport transport) {
  switch (transport) {
    case BITOSCOPE_TRANSPORT_NONE:
      return InterfaceKind::none;
    case BITOSCOPE_TRANSPORT_USB:
      return InterfaceKind::usb;
    case BITOSCOPE_TRANSPORT_SERIAL:
      return InterfaceKind::serial;
    case BITOSCOPE_TRANSPORT_NETWORK:
      return InterfaceKind::network;
  }
  return std::nullopt;
}

std::string failureMessage(DriverCall call, const std::string& id, const Attempt& failed,
                           std::chrono::milliseconds retryDelay) {
  const std::string device = std::format("device \"{}\"", id);
  std::string what;
  switch (failed.status) {
    case BITOSCOPE_BUSY:
      what = std::format("{} is in use by another program (asked twice, {} ms apart)", device, inMs(retryDelay));
      break;
    case BITOSCOPE_NO_PERMISSION:
      what = std::format("no permission to use {}", device);
      break;
    case BITOSCOPE_FIRMWARE_LOADING:
      what = std::format("{} is loading its firmware", device);
      break;
    case BITOSCOPE_NOT_SUPPORTED:
      what = std::format("{} is not supported by this driver", device);
      break;
    default:
      what = std::format("{} could not be {}", device, call == DriverCall::open ? "opened" : "identified");
      if (failed.text.empty()) {
        what += std::format(" (driver's {} function returned {})", functionName(call), failed.status);
      }
      break;
  }
  return failed.text.empty() ? what : std::format("{}: {}", what, failed.text);
}

std::string checkRefusal(const std::string& id, const AvailabilityCheck& checked,
                         std::chrono::milliseconds retryDelay) {
  const std::string device = std::format("device \"{}\"", id);
  std::string what;
  switch (checked.availability) {
    case Availability::busy:
      what = std::format("{} is in use by another program (asked twice, {} ms apart)", device, inMs(retryDelay));
      break;
    case Availability::noPermission:
      what = std::format("no permission to use {}", device);
      break;
    case Availability::free:
    case Availability::other:
      what = std::format("{} cannot be used", device);
      break;
  }
  return checked.detail.empty() ? what : std::format("{}: {}", what, checked.detail);
}

void sleepFor(const DriverRunOptions& options, std::chrono::milliseconds delay) {
  if (options.sleep) {
    options.sleep(delay);
  } else {
    std::this_thread::sleep_for(delay);
  }
}

AvailabilityCheck checkBeforeDriver(DeviceSource& source, const SourceDevice& device,
                                    const DriverRunOptions& options) {
  AvailabilityCheck checked = source.check(device);
  if (checked.availability != Availability::busy) return checked;
  sleepFor(options, options.busyRetryDelay);
  return source.check(device);
}

class CloseAtExit {
 public:
  CloseAtExit(const bitoscope_driver& driver, void* session) : driver_(driver), session_(session) {}
  ~CloseAtExit() {
    if (driver_.close == nullptr) return;
    try {
      driver_.close(driver_.user, session_);
    } catch (...) {
      logLine(ipc::LogLevel::error, "driver's close function threw");
    }
  }
  CloseAtExit(const CloseAtExit&) = delete;
  CloseAtExit& operator=(const CloseAtExit&) = delete;

 private:
  const bitoscope_driver& driver_;
  void* session_;
};

struct Identified {
  Attempt result;
  std::unique_ptr<DeviceDescription> description;
};

Identified identifyAsked(const bitoscope_driver& driver, const bitoscope_found_device& found,
                         const DriverRunOptions& options) {
  Identified identified;
  for (int asked = 1;; ++asked) {
    identified.description = std::make_unique<DeviceDescription>(found.id);
    identified.result = callIdentify(driver, found, identified.description->device());
    if (identified.result.status != BITOSCOPE_BUSY || asked == 2) return identified;
    sleepFor(options, options.busyRetryDelay);
  }
}

Attempt openAsked(const bitoscope_driver& driver, const bitoscope_found_device& found, bitoscope_device& device,
                  FrameOutput& output, void*& session, const DriverRunOptions& options) {
  for (int asked = 1;; ++asked) {
    session = driver.user;
    Attempt result = callOpen(driver, found, device, output, session);
    if (result.status != BITOSCOPE_BUSY || asked == 2) return result;
    sleepFor(options, options.busyRetryDelay);
  }
}

std::optional<SourceDevice> deviceWithId(const std::vector<SourceDevice>& found, const std::string& id) {
  const auto device = std::find_if(found.begin(), found.end(), [&](const SourceDevice& d) { return d.id == id; });
  if (device == found.end()) return std::nullopt;
  return *device;
}

std::optional<SourceDevice> presentAs(DeviceSource& source, const std::string& id) {
  const auto found = source.find();
  return found ? deviceWithId(*found, id) : std::nullopt;
}

bool sameAppearance(const SourceDevice& now, const SourceDevice& before) {
  return before.appearanceKey.empty() || now.appearanceKey == before.appearanceKey;
}

bool leftBus(DeviceSource& source, const SourceDevice& before, const DriverRunOptions& options) {
  const auto stillThere = [&] {
    const std::optional<SourceDevice> now = presentAs(source, before.id);
    return now && sameAppearance(*now, before);
  };
  if (!stillThere()) return true;
  sleepFor(options, kReenumerationPoll);
  return !stillThere();
}

std::optional<SourceDevice> settledDevice(DeviceSource& source, const std::string& id, const DriverRunOptions& options,
                                          const std::function<bool(const std::optional<SourceDevice>&)>& isBack) {
  for (auto waited = std::chrono::milliseconds{0}; waited < kReenumerationLimit; waited += kReenumerationPoll) {
    sleepFor(options, kReenumerationPoll);
    if (!isBack(presentAs(source, id))) continue;
    sleepFor(options, options.watchTiming.settleAfterLastNotice);
    const std::optional<SourceDevice> settled = presentAs(source, id);
    if (settled) return settled;
    (void)isBack(settled);
  }
  return std::nullopt;
}

std::optional<SourceDevice> presentAgain(DeviceSource& source, const std::string& id, const DriverRunOptions& options) {
  return settledDevice(source, id, options, [](const std::optional<SourceDevice>& now) { return now.has_value(); });
}

std::optional<SourceDevice> enumeratedAgain(DeviceSource& source, const SourceDevice& before,
                                            const DriverRunOptions& options) {
  bool wasAbsent = false;
  return settledDevice(source, before.id, options, [&](const std::optional<SourceDevice>& now) {
    if (!now) wasAbsent = true;
    return now && (wasAbsent || !sameAppearance(*now, before));
  });
}

bitoscope_connection connectionOf(const RunMode& mode, bitoscope_transport transport) {
  bitoscope_connection connection{};
  if (transport == BITOSCOPE_TRANSPORT_NETWORK) {
    connection.network_address = mode.networkAddress ? mode.networkAddress->c_str() : nullptr;
    connection.network_port = mode.networkPort.value_or(0);
  }
  if (transport == BITOSCOPE_TRANSPORT_SERIAL) {
    connection.serial_port = mode.serialPort ? mode.serialPort->c_str() : nullptr;
  }
  return connection;
}

std::string idsOf(const std::vector<SourceDevice>& found) {
  std::string ids;
  for (const SourceDevice& d : found) ids += std::format("{}{}", ids.empty() ? "" : ", ", d.id);
  return ids.empty() ? std::string("none") : ids;
}

void reportWaiting(FrameOutput& output, const std::string& id) {
  bitoscope_progress progress{&output};
  (void)reportProgress(progress, BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE,
                       std::format("device \"{}\" is not on USB; at most {} s", id,
                                   std::chrono::duration_cast<std::chrono::seconds>(kReenumerationLimit).count()));
}

bool driverMayHaveLostDevice(int status) {
  return status != BITOSCOPE_BUSY && status != BITOSCOPE_NO_PERMISSION && status != BITOSCOPE_FIRMWARE_LOADING &&
         status != BITOSCOPE_NOT_SUPPORTED;
}

class StartedDevice {
 public:
  StartedDevice(const bitoscope_driver& driver, SourceDevice device, const bitoscope_connection& connection,
                DeviceSource& source, FrameOutput& output, const DriverRunOptions& options)
      : driver_(&driver), device_(std::move(device)) {
    if (!checked(source, options)) return;
    if (!identified(connection, source, output, options)) return;
    (void)opened(output, options);
  }

  [[nodiscard]] const SourceDevice& device() const { return device_; }
  [[nodiscard]] bool mayHaveLeft() const { return mayHaveLeft_; }
  [[nodiscard]] const ServedDevice& refusal() const { return refusal_; }

  ServedDevice served() {
    bitoscope_device& described = identified_.description->device();
    if (described.name.empty()) described.name = genericNameOf(*driver_, device_);
    described.session = session_;
    ServedDevice served;
    served.device = &described;
    served.identified = true;
    return served;
  }

 private:
  bool refuse(std::string why, ipc::UnavailableReason reason, bool mayHaveLeft) {
    refusal_.refusal = std::move(why);
    refusal_.unavailable = reason;
    mayHaveLeft_ = mayHaveLeft;
    return false;
  }

  bool checked(DeviceSource& source, const DriverRunOptions& options) {
    const AvailabilityCheck checked = checkBeforeDriver(source, device_, options);
    if (checked.availability == Availability::free) return true;
    return refuse(checkRefusal(device_.id, checked, options.busyRetryDelay), reasonOfCheck(checked.availability),
                  checked.availability == Availability::other);
  }

  void identify(const bitoscope_connection& connection, const DriverRunOptions& options) {
    given_ = std::make_unique<GivenDevice>(device_, connection);
    identified_ = identifyAsked(*driver_, given_->get(), options);
  }

  bool identified(const bitoscope_connection& connection, DeviceSource& source, FrameOutput& output,
                  const DriverRunOptions& options) {
    identify(connection, options);
    if (identified_.result.status == BITOSCOPE_FIRMWARE_LOADING) {
      bitoscope_progress progress{&output};
      const std::string about = std::format("device \"{}\"", device_.id);
      (void)reportProgress(progress, BITOSCOPE_PROGRESS_FIRMWARE_LOADING,
                           identified_.result.text.empty() ? std::format("{} loads its firmware", about)
                                                           : identified_.result.text);
      (void)reportProgress(progress, BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE, std::format("{} enumerates again", about));
      std::optional<SourceDevice> back = enumeratedAgain(source, device_, options);
      if (!back) {
        return refuse(std::format(
            "{}; it did not enumerate again within {} ms",
            failureMessage(DriverCall::identify, device_.id, identified_.result, options.busyRetryDelay),
            inMs(kReenumerationLimit)),
                      ipc::UnavailableReason::firmwareLoading, false);
      }
      device_ = std::move(*back);
      if (!checked(source, options)) return false;
      identify(connection, options);
    }
    const int status = identified_.result.status;
    if (status == BITOSCOPE_OK) return true;
    return refuse(failureMessage(DriverCall::identify, device_.id, identified_.result, options.busyRetryDelay),
                  reasonOf(status), driverMayHaveLostDevice(status));
  }

  bool opened(FrameOutput& output, const DriverRunOptions& options) {
    bitoscope_device& described = identified_.description->device();
    described.facetsFixed = true;
    session_ = driver_->user;
    if (driver_->open == nullptr) return true;
    const Attempt opened = openAsked(*driver_, given_->get(), described, output, session_, options);
    if (opened.status != BITOSCOPE_OK) {
      return refuse(failureMessage(DriverCall::open, device_.id, opened, options.busyRetryDelay),
                    reasonOf(opened.status), driverMayHaveLostDevice(opened.status));
    }
    closer_ = std::make_unique<CloseAtExit>(*driver_, session_);
    return true;
  }

  const bitoscope_driver* driver_;
  SourceDevice device_;
  std::unique_ptr<GivenDevice> given_;
  Identified identified_;
  void* session_ = nullptr;
  std::unique_ptr<CloseAtExit> closer_;
  ServedDevice refusal_;
  bool mayHaveLeft_ = false;
};

int runDevice(ipc::ByteSource& in, FrameOutput& output, const bitoscope_driver& driver, const RunMode& mode,
              const DriverRunOptions& options) {
  SessionOptions session;
  session.minProtocolMajor = options.minProtocolMajor;
  session.maxProtocolMajor = options.maxProtocolMajor;
  session.interfaceKind = *sessionKind(driver.transport);
  session.pluginVersion = driver.version;

  const bitoscope_connection connection = connectionOf(mode, driver.transport);
  const std::unique_ptr<DeviceSource> source = deviceSourceFor(driver, connection, options);
  const auto found = source->find();
  if (!found) {
    ServedDevice served;
    served.refusal = found.error();
    return serveDevice(in, output, served, session);
  }
  const bool mayLeaveBus = driver.transport == BITOSCOPE_TRANSPORT_USB;
  std::optional<SourceDevice> selected = deviceWithId(*found, mode.deviceId);
  if (!selected && mayLeaveBus) {
    reportWaiting(output, mode.deviceId);
    selected = presentAgain(*source, mode.deviceId, options);
  }
  if (!selected) {
    ServedDevice served;
    served.refusal = std::format("no device with id \"{}\": this driver found {}", mode.deviceId, idsOf(*found));
    return serveDevice(in, output, served, session);
  }

  StartedDevice started(driver, *selected, connection, *source, output, options);
  if (started.mayHaveLeft() && mayLeaveBus && leftBus(*source, started.device(), options)) {
    reportWaiting(output, mode.deviceId);
    if (const std::optional<SourceDevice> back = enumeratedAgain(*source, started.device(), options)) {
      started = StartedDevice(driver, *back, connection, *source, output, options);
    }
  }
  if (!started.refusal().refusal.empty()) return serveDevice(in, output, started.refusal(), session);
  return serveDevice(in, output, started.served(), session);
}

int runListing(ipc::ByteSource& in, FrameOutput& output, const bitoscope_driver& driver, const RunMode& mode,
               const DriverRunOptions& options) {
  const bitoscope_connection connection = connectionOf(mode, driver.transport);
  WatchClock& clock = options.clock != nullptr ? *options.clock : steadyWatchClock();
  const std::unique_ptr<DeviceSource> source = deviceSourceFor(driver, connection, options);
  IdentityCache cache(driver, connection, *source, [&options] { sleepFor(options, options.busyRetryDelay); });
  const auto look = [&]() -> std::expected<void, std::string> {
    const auto found = source->find();
    if (!found) return std::unexpected(found.error());
    cache.look(*found, clock.now());
    return {};
  };
  const WatchedDevices devices{
      .look = [&]() -> std::expected<std::vector<ipc::DeviceInfo>, std::string> {
        if (auto looked = look(); !looked) return std::unexpected(looked.error());
        cache.waitNewAnswers(clock, options.firstAnswerLimit);
        return cache.entries(clock.now());
      },
      .known = [&] { return cache.entries(clock.now()); },
      .whenAnswered = [&](std::function<void()> told) { cache.whenAnswered(std::move(told)); }};
  const auto leaveWith = [&](int exit) {
    if (cache.stillAsks() && options.endProcess) options.endProcess(exit);
    return exit;
  };
  std::unique_ptr<ChangeNotices> changes = source->changeNotices();
  if (mode.kind == RunMode::Kind::list) {
    if (auto looked = look(); !looked) {
      logLine(ipc::LogLevel::error, looked.error());
      return kExitFailed;
    }
    cache.waitNewAnswers(clock, options.listAnswerLimit);
    ipc::DeviceList listed{devices.known(), changes != nullptr, driver.display_name, driver.version};
    int exit = kExitOk;
    if (auto sent = output.send(ipc::Envelope{0, std::move(listed)}); !sent) {
      logLine(ipc::LogLevel::error, std::format("device list could not be written: {}", sent.error().message));
      exit = kExitFailed;
    }
    return leaveWith(exit);
  }
  if (!changes) {
    logLine(ipc::LogLevel::error,
            "this driver cannot watch for devices on this system: driver SDK has no device watcher here yet "
            "(only on Windows and Linux)");
    return kExitFailed;
  }
  return leaveWith(runWatch(in, output, devices, *changes, options.watchTiming,
                            WatchReport{driver.display_name, driver.version}, clock));
}

}

std::unique_ptr<DeviceSource> deviceSourceFor(const bitoscope_driver& driver, const bitoscope_connection& connection,
                                              const DriverRunOptions& options) {
  std::unique_ptr<DeviceSource> source;
  if (options.deviceSource) {
    source = options.deviceSource(driver, connection);
  } else if (driver.finder != nullptr) {
    source = finderOf(*driver.finder).source(driver, connection);
  } else {
    source = makeEnumerateSource(driver, connection);
  }
  return withHeldCheck(std::move(source), driver, connection);
}

std::expected<void, std::string> checkDriverDescription(const bitoscope_driver& driver) {
  if (empty(driver.display_name)) return std::unexpected(std::string("driver description has no display_name"));
  if (empty(driver.version)) return std::unexpected(std::string("driver description has no version"));
  if (auto parsed = ipc::parsePluginVersion(driver.version); !parsed) {
    return std::unexpected(std::format("driver description's {}", parsed.error()));
  }
  if (!sessionKind(driver.transport)) {
    return std::unexpected(std::format("driver description's transport {} is none of BITOSCOPE_TRANSPORT_NONE, _USB, "
                                       "_SERIAL, _NETWORK", static_cast<int>(driver.transport)));
  }
  const bool byFinder = driver.finder != nullptr;
  if (!byFinder && driver.enumerate == nullptr) {
    return std::unexpected(std::string("driver description has no way to find devices: give finder or enumerate"));
  }
  if (byFinder && driver.enumerate != nullptr) {
    return std::unexpected(
        std::string("driver description gives both finder and enumerate: give finder or enumerate, not both"));
  }
  if (byFinder) {
    if (auto checked = finderOf(*driver.finder).checkDriver(driver); !checked) return checked;
  }
  if (driver.identify == nullptr) return std::unexpected(std::string("driver description has no identify function"));
  return {};
}

std::expected<void, std::string> reportProgress(bitoscope_progress& progress, int code, std::string_view detail) {
  ipc::OpenProgressCode sent = ipc::OpenProgressCode::other;
  switch (code) {
    case BITOSCOPE_PROGRESS_OTHER:
      sent = ipc::OpenProgressCode::other;
      break;
    case BITOSCOPE_PROGRESS_FIRMWARE_LOADING:
      sent = ipc::OpenProgressCode::firmwareLoading;
      break;
    case BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE:
      sent = ipc::OpenProgressCode::waitingForDevice;
      break;
    default:
      return std::unexpected(std::format("progress code {} is none of BITOSCOPE_PROGRESS_OTHER, _FIRMWARE_LOADING, "
                                         "_WAITING_FOR_DEVICE", code));
  }
  auto written = progress.output->send(ipc::Envelope{0, ipc::OpenProgress{sent, std::string(detail)}});
  if (!written) return std::unexpected(std::format("progress could not be sent: {}", written.error().message));
  return {};
}

int runDriver(std::span<const std::string> args, ipc::ByteSource& in, ipc::ByteSink& out,
              const bitoscope_driver& driver, const DriverRunOptions& options) {
  if (auto checked = checkDriverDescription(driver); !checked) {
    logLine(ipc::LogLevel::error, std::format("bitoscope_run_driver(): {}", checked.error()));
    return kExitFailed;
  }
  const auto mode = parseRunMode(args);
  if (!mode) {
    printUsage();
    return kExitUsage;
  }
  if (mode->kind == RunMode::Kind::interface) return answerInterface(out, *sessionKind(driver.transport));
  FrameOutput output(out);
  ActiveOutput active(output);
  if (!active.held()) {
    logLine(ipc::LogLevel::error,
            "another plugin SDK session is already active in this process (one SDK loop per process)");
    return kExitFailed;
  }
  if (mode->kind == RunMode::Kind::device) return runDevice(in, output, driver, *mode, options);
  return runListing(in, output, driver, *mode, options);
}

}
