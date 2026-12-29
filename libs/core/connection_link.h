/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "device_link.h"
#include "plugin_connection.h"

namespace bitoscope::host {

class ConnectionLink final : public DeviceLink {
 public:
  ConnectionLink(std::shared_ptr<PluginConnection> connection, OpenedDevice opened,
                 std::chrono::milliseconds requestTimeout);

  const OpenedDevice& opened() const override { return opened_; }
  std::optional<std::string> closedReason() const override;
  std::optional<std::string> deviceLostReason() const override;

  std::expected<std::string, std::string> sendCommand(std::string_view driverDeviceId, std::string_view facet,
                                                      std::string_view payload) override;
  std::expected<void, PropertiesRefusal> setProperties(std::string_view driverDeviceId, std::string_view facet,
                                                       std::span<const ipc::props::PropertyValue> values) override;
  uint64_t postProperties(std::string_view facet, std::span<const ipc::props::PropertyValue> values,
                          Answered answered) override;
  std::optional<PropertiesRefusal> giveUp(uint64_t request) override;

  void endUnanswering() override;
  void endWaits() override;
  void close() override;

 private:
  RequestError failureOf(std::string_view facet, RequestError error);

  std::shared_ptr<PluginConnection> connection_;
  OpenedDevice opened_;
  std::chrono::milliseconds requestTimeout_;
};

}
