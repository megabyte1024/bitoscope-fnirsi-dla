/*
 * SPDX-License-Identifier: MIT
 */

#include "usb_device.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <utility>

namespace bitoscope::plugin_c_sdk {

namespace {

std::string placeText(const UsbPlace& place) {
  if (!place.ports.empty()) return usbDeviceId(place.bus, place.ports);
  return std::format("bus {} address {}", place.bus, place.address);
}

std::string interfaceText(const UsbPlace& place) {
  return std::format("interface {} of {}", place.interfaceNumber, usbSubject(place));
}

UsbOpenFailure refused(UsbRefusal refusal, std::string what, const UsbCall& call) {
  return {refusal, std::format("{}: {}", std::move(what), call.name)};
}

bool leftBus(const UsbCall& call) { return call.kind == UsbCallKind::noDevice || call.kind == UsbCallKind::notFound; }

UsbCall stringsNotRead() { return {UsbCallKind::notSupported, "USB strings cannot be read this way"}; }

struct ListedUsbDevice {
  std::unique_ptr<UsbDeviceSystem> system;
  size_t index = 0;
};

std::expected<ListedUsbDevice, UsbOpenFailure> listedUsbDevice(const UsbPlace& place,
                                                               const UsbDeviceSystemFactory& factory) {
  auto made = factory();
  if (!made) return std::unexpected(refused(UsbRefusal::other, "USB initialization failed", made.error()));
  std::unique_ptr<UsbDeviceSystem> system = std::move(*made);
  const auto listed = system->list();
  if (!listed) return std::unexpected(refused(UsbRefusal::other, "listing USB devices failed", listed.error()));
  const std::optional<size_t> index = listedAt(*listed, place);
  if (!index) {
    return std::unexpected(UsbOpenFailure{UsbRefusal::other, std::format("{} is no longer at {} (unplugged or "
                                                                         "enumerated again?)", usbSubject(place),
                                                                         placeText(place))});
  }
  return ListedUsbDevice{std::move(system), *index};
}

}

std::string usbSubject(const UsbPlace& place) {
  std::array<char, 16> ids{};
  std::snprintf(ids.data(), ids.size(), "%04x:%04x", unsigned{place.vendorId}, unsigned{place.productId});
  return std::format("USB device {}", ids.data());
}

UsbOpenFailure usbOpenFailureOf(const UsbCall& call, const UsbPlace& place, const UsbPlatformRules& rules) {
  const std::string subject = usbSubject(place);
  if (call.kind == UsbCallKind::access) {
    if (rules.open == UsbOpenKind::exclusive) {
      return refused(UsbRefusal::busy, std::format("{} is open in another program", subject), call);
    }
    return refused(UsbRefusal::noPermission, std::format("no permission to open {}{}", subject, rules.permissionHint),
                   call);
  }
  if (call.kind == UsbCallKind::busy) return refused(UsbRefusal::busy, std::format("{} is busy", subject), call);
  if (leftBus(call)) return refused(UsbRefusal::other, std::format("{} left USB bus", subject), call);
  if (call.kind == UsbCallKind::notSupported && rules.open == UsbOpenKind::exclusive) {
    return refused(UsbRefusal::other, std::format("no WinUSB driver installed for {}", subject), call);
  }
  return refused(UsbRefusal::other, std::format("failed to open {}", subject), call);
}

UsbOpenFailure usbClaimFailureOf(const UsbCall& call, const UsbPlace& place) {
  if (call.kind == UsbCallKind::busy) {
    return refused(UsbRefusal::busy, std::format("{} is claimed by another program", interfaceText(place)), call);
  }
  if (call.kind == UsbCallKind::access) {
    return refused(UsbRefusal::noPermission, std::format("no permission to claim {}", interfaceText(place)), call);
  }
  if (leftBus(call)) return refused(UsbRefusal::other, std::format("{} left USB bus", usbSubject(place)), call);
  return refused(UsbRefusal::other, std::format("failed to claim {}", interfaceText(place)), call);
}

std::optional<size_t> listedAt(std::span<const UsbDeviceRecord> listed, const UsbPlace& place) {
  const auto at = [&](auto same) -> std::optional<size_t> {
    const auto found = std::ranges::find_if(listed, same);
    if (found == listed.end()) return std::nullopt;
    if (found->vendorId != place.vendorId || found->productId != place.productId) return std::nullopt;
    return static_cast<size_t>(found - listed.begin());
  };
  if (!place.ports.empty()) {
    const auto byPorts = at([&](const UsbDeviceRecord& r) { return r.bus == place.bus && r.ports == place.ports; });
    if (byPorts) return byPorts;
  }
  return at([&](const UsbDeviceRecord& r) { return r.bus == place.bus && r.address == place.address; });
}

std::expected<UsbStrings, UsbCall> UsbDeviceSystem::strings(size_t) { return std::unexpected(stringsNotRead()); }

std::expected<std::string, UsbCall> UsbDeviceSystem::string(UsbStringKind) { return std::unexpected(stringsNotRead()); }

OpenedUsbDevice::OpenedUsbDevice(std::unique_ptr<UsbDeviceSystem> system, uint8_t claimedInterface)
    : system_(std::move(system)), claimedInterface_(claimedInterface) {}

OpenedUsbDevice::~OpenedUsbDevice() {
  system_->release(claimedInterface_);
  system_->close();
}

std::expected<std::unique_ptr<OpenedUsbDevice>, UsbOpenFailure> openUsbDevice(const UsbPlace& place,
                                                                              const UsbDeviceSystemFactory& factory,
                                                                              const UsbPlatformRules& rules) {
  auto listed = listedUsbDevice(place, factory);
  if (!listed) return std::unexpected(std::move(listed.error()));
  auto& [system, index] = *listed;
  if (const UsbCall opened = system->open(index); opened.kind != UsbCallKind::ok) {
    return std::unexpected(usbOpenFailureOf(opened, place, rules));
  }
  if (const UsbCall claimed = system->claim(place.interfaceNumber); claimed.kind != UsbCallKind::ok) {
    system->close();
    return std::unexpected(usbClaimFailureOf(claimed, place));
  }
  return std::make_unique<OpenedUsbDevice>(std::move(system), place.interfaceNumber);
}

std::expected<UsbStrings, UsbOpenFailure> usbStringsAt(const UsbPlace& place, const UsbDeviceSystemFactory& factory,
                                                       const UsbPlatformRules& rules) {
  auto listed = listedUsbDevice(place, factory);
  if (!listed) return std::unexpected(std::move(listed.error()));
  auto strings = listed->system->strings(listed->index);
  if (strings) return std::move(*strings);
  switch (strings.error().kind) {
    case UsbCallKind::halted:
    case UsbCallKind::timeout:
    case UsbCallKind::other:
      return std::unexpected(refused(UsbRefusal::other, std::format("names of {} could not be read", usbSubject(place)),
                                     strings.error()));
    default:
      return std::unexpected(usbOpenFailureOf(strings.error(), place, rules));
  }
}

}
