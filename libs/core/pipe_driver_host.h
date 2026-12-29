/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "device_watcher.h"
#include "ipc_messages.h"
#include "ipc_time_limits.h"
#include "opened_device.h"
#include "plugin_connection.h"
#include "plugin_process.h"

namespace bitoscope::host {

std::expected<ipc::DeviceList, std::string> listDevices(const std::filesystem::path& executable,
                                                        const StderrLineFn& onStderrLine = {},
                                                        std::chrono::milliseconds timeout = ipc::kStartLimit,
                                                        std::string name = {},
                                                        const DriverConnection& connection = {},
                                                        std::stop_token end = {});

HandshakeOffer driverOffer();

struct PipeDriverHostOptions {
  std::filesystem::path driverDirectory;
  StderrLineFn onStderrLine;
  std::function<void(std::string_view driverDeviceId, const ipc::LogEvent&)> onLog;
  std::function<void(std::string_view driverDeviceId, const ipc::FacetEvent&)> onFacetEvent;
  std::function<void(std::string_view driverDeviceId, uint64_t opening, std::string_view reason)> onClosed;
  std::function<void(std::string_view driverDeviceId, std::string_view notice)> onNotice;
  std::function<void(std::string_view driverDeviceId)> onEndedByHost;
  std::function<void(std::string_view driverDeviceId, uint64_t opening, std::string_view reason)> onDeviceLost;
  std::function<void(std::string_view driverDeviceId, const ipc::OpenProgress&)> onOpenProgress;
  std::chrono::milliseconds requestTimeout = kDefaultRequestTimeout;
  std::chrono::milliseconds startTimeout = ipc::kStartLimit;
};

class PipeDriverHost {
 public:
  explicit PipeDriverHost(PipeDriverHostOptions options);
  PipeDriverHost(const PipeDriverHost&) = delete;
  PipeDriverHost& operator=(const PipeDriverHost&) = delete;

  std::vector<std::string> drivers() const;

  std::expected<ipc::DeviceList, std::string> listDevices(std::string_view driver,
                                                          const DriverConnection& connection = {},
                                                          std::stop_token end = {}) const;

  std::expected<std::unique_ptr<DeviceWatcher>, std::string> watch(std::string_view driver, DeviceWatcherEvents events,
                                                                   const DriverConnection& connection = {},
                                                                   std::stop_token end = {}) const;

  std::expected<std::shared_ptr<PluginConnection>, OpenRefusal> connect(std::string_view driver,
                                                                       std::string_view deviceId,
                                                                       const DriverConnection& connection = {},
                                                                       std::stop_token endWait = {},
                                                                       uint64_t opening = 0) const;
  std::chrono::milliseconds requestTimeout() const { return options_.requestTimeout; }

 private:
  std::expected<std::filesystem::path, std::string> executableOf(std::string_view driver) const;

  PipeDriverHostOptions options_;
};

}
