/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "facet_client.h"
#include "ipc_properties.h"
#include "opened_device.h"

namespace bitoscope::host {

std::string notOpenedText(std::string_view driverDeviceId);

class DeviceLink : public FacetTransport {
 public:
  using PropertiesAnswer = std::expected<void, PropertiesRefusal>;
  using Answered = std::function<void(PropertiesAnswer answer)>;

  virtual const OpenedDevice& opened() const = 0;
  virtual std::optional<std::string> closedReason() const = 0;
  virtual std::optional<std::string> deviceLostReason() const = 0;

  virtual uint64_t postProperties(std::string_view facet, std::span<const ipc::props::PropertyValue> values,
                                  Answered answered) = 0;
  virtual std::optional<PropertiesRefusal> giveUp(uint64_t request) = 0;

  virtual void endUnanswering() = 0;
  virtual void endWaits() = 0;
  virtual void close() = 0;
};

}
