/*
 * SPDX-License-Identifier: MIT
 */

#include "usb_update_transport.h"

#include <algorithm>
#include <format>
#include <thread>
#include <utility>

#include "fnirsi_protocol.h"

namespace fnirsi {

namespace plugin = bitoscope::plugin;

namespace {

void sleepFor(std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); }

TransferResult resultOf(const std::expected<size_t, bitoscope::plugin::UsbError>& moved) {
  if (moved) return {TransferStatus::kOk, *moved, {}};
  const bitoscope::plugin::UsbError& error = moved.error();
  TransferStatus status = TransferStatus::kError;
  if (error.status == BITOSCOPE_USB_TIMEOUT) {
    status = TransferStatus::kTimeout;
  } else if (error.status == BITOSCOPE_DEVICE_GONE) {
    status = TransferStatus::kGone;
  } else if (error.status == BITOSCOPE_USB_HALTED) {
    status = TransferStatus::kStall;
  }
  return {status, error.transferred, error.text};
}

TransferResult notOpen() { return {TransferStatus::kGone, 0, std::string(kNoLongerOpen)}; }

bool samePlace(const plugin::UsbLocation& a, const plugin::UsbLocation& b) {
  if (a.bus != b.bus) return false;
  if (!a.ports.empty() || !b.ports.empty()) return a.ports == b.ports;
  return a.address == b.address;
}

std::vector<plugin::UsbLocation> placesBeside(const std::vector<plugin::FoundDevice>& listed,
                                              const plugin::FoundDevice& ours) {
  const std::optional<plugin::UsbLocation> ourPlace = plugin::usbLocationOf(ours.location);
  std::vector<plugin::UsbLocation> others;
  for (const plugin::FoundDevice& candidate : listed) {
    const std::optional<plugin::UsbLocation> place = plugin::usbLocationOf(candidate.location);
    if (place && !(ourPlace && samePlace(*place, *ourPlace))) others.push_back(*place);
  }
  return others;
}

}

UsbUpdateTransport::UsbUpdateTransport(plugin::UsbDevice device, plugin::FoundDevice unit, AnalyzerList candidates,
                                       UsbForeignCheck is_foreign, ReopenTiming timing, ReopenSleep sleep)
    : device_(std::move(device)),
      unit_(std::move(unit)),
      candidates_(std::move(candidates)),
      is_foreign_(std::move(is_foreign)),
      timing_(timing),
      sleep_(sleep ? std::move(sleep) : ReopenSleep(&sleepFor)) {
  if (const auto listed = candidates_(); listed) others_ = placesBeside(*listed, unit_);
}

TransferResult UsbUpdateTransport::writeCommand(std::span<const uint8_t> packet, uint32_t timeout_ms) {
  if (!device_.isOpen()) return notOpen();
  return resultOf(device_.bulkOut(kEndpointCommandOut, packet, timeout_ms));
}

TransferResult UsbUpdateTransport::readReply(std::span<uint8_t> reply, uint32_t timeout_ms) {
  if (!device_.isOpen()) return notOpen();
  return resultOf(device_.bulkIn(kEndpointCommandIn, reply, timeout_ms));
}

void UsbUpdateTransport::clearHalts() {
  (void)device_.clearHalt(kEndpointCommandIn);
  (void)device_.clearHalt(kEndpointCommandOut);
}

void UsbUpdateTransport::close() { device_.close(); }

std::expected<void, std::string> UsbUpdateTransport::reopen() {
  std::chrono::milliseconds waited{0};
  for (;;) {
    std::string why = "analyzer not found on USB";
    if (const auto listed = candidates_(); !listed) {
      why = listed.error();
    } else {
      auto analyzer = openAnalyzerAmong(*listed, why);
      if (!analyzer) return std::unexpected(std::move(analyzer.error()));
      if (*analyzer) {
        device_ = std::move((*analyzer)->device);
        unit_ = std::move((*analyzer)->unit);
        others_ = placesBeside(*listed, unit_);
        return {};
      }
    }
    if (waited >= timing_.give_up) {
      return std::unexpected(std::format("{} not back within {} s: {}", unit_.id,
                                         std::chrono::duration_cast<std::chrono::seconds>(timing_.give_up).count(),
                                         why));
    }
    sleep_(timing_.retry);
    waited += timing_.retry;
  }
}

std::string UsbUpdateTransport::deviceId() const { return unit_.id; }

bool UsbUpdateTransport::isAtOldPlace(const plugin::UsbLocation& place) const {
  const std::optional<plugin::UsbLocation> oldPlace = plugin::usbLocationOf(unit_.location);
  return oldPlace && samePlace(place, *oldPlace);
}

bool UsbUpdateTransport::isNew(const plugin::UsbLocation& place) const {
  return others_ && !isAtOldPlace(place) &&
         std::ranges::none_of(*others_, [&place](const plugin::UsbLocation& other) { return samePlace(place, other); });
}

std::expected<std::optional<UsbUpdateTransport::OpenedUnit>, std::string> UsbUpdateTransport::openAnalyzerAmong(
    const std::vector<plugin::FoundDevice>& listed, std::string& why) {
  for (const plugin::FoundDevice& candidate : listed) {
    const std::optional<plugin::UsbLocation> place = plugin::usbLocationOf(candidate.location);
    if (!place || !isAtOldPlace(*place)) continue;
    auto opened = plugin::UsbDevice::open(candidate);
    if (opened && is_foreign_(*opened)) continue;
    if (opened) return OpenedUnit{std::move(*opened), candidate};
    why = std::move(opened.error().detail);
    return std::nullopt;
  }

  std::optional<OpenedUnit> analyzer;
  std::vector<std::string> ids;
  for (const plugin::FoundDevice& candidate : listed) {
    const std::optional<plugin::UsbLocation> place = plugin::usbLocationOf(candidate.location);
    if (!place || !isNew(*place)) continue;
    auto opened = plugin::UsbDevice::open(candidate);
    if (opened && is_foreign_(*opened)) {
      others_->push_back(*place);
      continue;
    }
    ids.push_back(candidate.id);
    if (opened) {
      analyzer = OpenedUnit{std::move(*opened), candidate};
    } else {
      why = std::move(opened.error().detail);
    }
  }
  if (ids.size() <= 1) return analyzer;
  std::string names;
  for (const std::string& id : ids) names += std::format("{}{}", names.empty() ? "" : ", ", id);
  return std::unexpected(std::format("{} not back and several analyzers appeared elsewhere ({}); update does not guess "
                                     "which one it is, disconnect other analyzers",
                                     unit_.id, names));
}

}
