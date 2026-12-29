/*
 * SPDX-License-Identifier: MIT
 */

#include "cli_drivers.h"

#include "display_text.h"

#include <algorithm>
#include <format>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

#include "connection_link.h"
#include "device_properties.h"
#include "ipc_signal_generator.h"
#include "la_pipe_client.h"
#include "numbers_as_text.h"
#include "path_text.h"
#include "siggen_pipe_client.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace bitoscope::cli {

namespace {

std::string joined(const std::vector<std::string>& names) {
  std::string out;
  for (const std::string& name : names) {
    if (!out.empty()) out += ", ";
    out += name;
  }
  return out;
}

std::vector<std::string> idsOf(const ipc::DeviceList& list) {
  std::vector<std::string> ids;
  for (const ipc::DeviceInfo& device : list.devices) ids.push_back(device.id);
  return ids;
}

std::string versionText(const ipc::Version& version) {
  return std::format("{}.{}", version.major, version.minor);
}

const char* levelName(ipc::LogLevel level) {
  switch (level) {
    case ipc::LogLevel::debug:
      return "DEBUG";
    case ipc::LogLevel::info:
      return "INFO";
    case ipc::LogLevel::warning:
      return "WARN";
    case ipc::LogLevel::error:
      return "ERROR";
    case ipc::LogLevel::unspecified:
      break;
  }
  return "UNKNOWN";
}

namespace props = bitoscope::ipc::props;

std::string_view unitLabel(props::Unit unit) {
  switch (unit) {
    case props::Unit::none: return "";
    case props::Unit::volt: return "V";
    case props::Unit::second: return "s";
    case props::Unit::hertz: return "Hz";
    case props::Unit::percent: return "%";
    case props::Unit::samples: return "S";
  }
  return "";
}

std::optional<int64_t> boundValue(const props::Bound& bound) {
  if (const auto* v = std::get_if<int64_t>(&bound)) return *v;
  return std::nullopt;
}

std::string formattedOrUnknown(const props::Property& property, int64_t raw) {
  auto text = bitoscope::device_properties::formatValue(property, props::PropertyValue{property.id, raw});
  return text ? *text : "(value this build does not recognize)";
}

std::string defaultText(const props::Property& property) {
  auto def = bitoscope::device_properties::effectiveDefault(property);
  if (!def) return "(default this build does not recognize)";
  auto text = bitoscope::device_properties::formatValue(property, *def);
  return text ? *text : "(default this build does not recognize)";
}

std::string limitsAndDefaultText(const props::Property& property, const props::Bound& min, const props::Bound& max) {
  const auto mn = boundValue(min);
  const auto mx = boundValue(max);
  std::string limits;
  if (mn.has_value() && mx.has_value()) {
    limits = std::format("{} to {}", formattedOrUnknown(property, *mn), formattedOrUnknown(property, *mx));
  } else if (mn.has_value()) {
    limits = std::format("at least {}", formattedOrUnknown(property, *mn));
  } else if (mx.has_value()) {
    limits = std::format("at most {}", formattedOrUnknown(property, *mx));
  } else {
    limits = "no limit";
  }
  return std::format("{}, default {}", limits, defaultText(property));
}

std::string propertyTypeText(const props::Property& property) {
  const std::string_view unit = unitLabel(property.unit);
  const std::string unit_suffix = unit.empty() ? std::string() : std::format(", unit {}", unit);
  return std::visit(
      [&](const auto& spec) -> std::string {
        using T = std::decay_t<decltype(spec)>;
        if constexpr (std::is_same_v<T, props::IntegerSpec>) {
          return std::format("integer{}, {}", unit_suffix, limitsAndDefaultText(property, spec.min, spec.max));
        } else if constexpr (std::is_same_v<T, props::DecimalSpec>) {
          return std::format("decimal{}, {}{}{}", unit_suffix, spec.digits, spec.digits == 1 ? " digit, " : " digits, ",
                             limitsAndDefaultText(property, spec.min, spec.max));
        } else if constexpr (std::is_same_v<T, props::BooleanSpec>) {
          const std::string style = spec.style == props::BooleanStyle::enableDisable ? "enabled/disabled" : "on/off";
          return std::format("boolean ({}), default {}", style, defaultText(property));
        } else if constexpr (std::is_same_v<T, props::EnumerationSpec>) {
          std::string choices;
          for (size_t i = 0; i < spec.items.size(); ++i) {
            auto text = bitoscope::device_properties::formatValue(
                property, props::PropertyValue{property.id, props::EnumIndex{static_cast<uint32_t>(i)}});
            choices += std::format("{}{}", choices.empty() ? "" : ", ", text ? *text : std::string("(unrecognized)"));
          }
          return std::format("enumeration, choices: {}, default {}", choices.empty() ? std::string("none") : choices,
                             defaultText(property));
        } else {
          return std::string("property type this build does not recognize");
        }
      },
      property.type);
}

void appendPropertyNodes(const std::vector<props::PropertyNode>& nodes, const std::string& indent, std::string& out) {
  for (const props::PropertyNode& node : nodes) {
    if (const auto* group = std::get_if<props::PropertyGroup>(&node.node)) {
      out += std::format("{}{}:\n", indent, display_text::displayText(group->name));
      appendPropertyNodes(group->nodes, std::format("{}  ", indent), out);
      continue;
    }
    if (const auto* property = std::get_if<props::Property>(&node.node)) {
      out += std::format("{}{} [{}]: {}, {}\n", indent, display_text::displayText(property->name), property->id,
                         propertyTypeText(*property),
                         property->changeableDuringCapture ? "changeable during capture" : "fixed during capture");
      if (!property->help.empty()) out += std::format("{}  {}\n", indent, display_text::displayText(property->help));
      continue;
    }
    out += std::format("{}(property node this build does not recognize)\n", indent);
  }
}

std::string rateCeilingLines(const std::vector<uint64_t>& ceilings, const std::string& indent) {
  std::string out;
  size_t i = 0;
  while (i < ceilings.size()) {
    size_t j = i;
    while (j + 1 < ceilings.size() && ceilings[j + 1] == ceilings[i]) ++j;
    const std::string range = (i == j) ? std::to_string(i + 1) : std::format("{}-{}", i + 1, j + 1);
    out += std::format("{}{}{}{}\n", indent, range, i == j ? " channel: up to " : " channels: up to ",
                       display_text::formatFrequency(ceilings[i]));
    i = j + 1;
  }
  return out;
}

std::string rateGroupLines(const std::vector<ipc::la::RateGroup>& groups, const std::string& indent) {
  std::string out;
  for (const ipc::la::RateGroup& group : groups) {
    out += std::format("{}{}: up to {}\n", indent, display_text::channelsText(group.channelMask),
                       display_text::formatFrequency(group.rateCeilingMilliHz));
  }
  return out;
}

}

std::filesystem::path defaultDriverDirectory(const std::filesystem::path& executable) {
  return executable.parent_path() / "drivers";
}

std::filesystem::path currentExecutable(std::string_view argv0) {
#ifdef _WIN32
  (void)argv0;
  std::wstring buffer(512, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (n == 0) return {};
    if (n < buffer.size()) {
      buffer.resize(n);
      return std::filesystem::path(buffer);
    }
    buffer.resize(buffer.size() * 2);
  }
#else
  std::error_code error;
  const std::filesystem::path linuxExecutable = std::filesystem::read_symlink("/proc/self/exe", error);
  if (!error) return linuxExecutable;
  return std::filesystem::absolute(std::filesystem::path(std::string(argv0)), error);
#endif
}

std::filesystem::path driverDirectory(std::string_view driver_dir, const std::filesystem::path& executable) {
  if (!driver_dir.empty()) return display_text::pathOf(driver_dir);
  return defaultDriverDirectory(executable);
}

std::expected<std::string, std::string> selectDriver(const std::vector<std::string>& drivers,
                                                     std::string_view requested,
                                                     const std::filesystem::path& directory) {
  const std::string where = display_text::pathText(directory);
  if (drivers.empty()) {
    return std::unexpected(std::format("no drivers in {} (give driver directory with --driver-dir)", where));
  }
  if (!requested.empty()) {
    if (std::find(drivers.begin(), drivers.end(), requested) != drivers.end()) return std::string(requested);
    return std::unexpected(std::format("no driver \"{}\" in {}; there: {}", requested, where, joined(drivers)));
  }
  if (drivers.size() > 1) {
    return std::unexpected(std::format("several drivers in {} ({}); choose one with --driver", where, joined(drivers)));
  }
  return drivers.front();
}

std::expected<ipc::DeviceInfo, std::string> selectDevice(const ipc::DeviceList& list, std::string_view driver,
                                                         std::string_view requested) {
  const std::string who = std::format("driver \"{}\"", driver);
  if (list.devices.empty()) {
    return std::unexpected(std::format(
        "{} found no device{}", who,
        requested.empty() ? std::string() : std::format(" (asked for \"{}\")", requested)));
  }
  if (!requested.empty()) {
    for (const ipc::DeviceInfo& device : list.devices) {
      if (device.id == requested) return device;
    }
    return std::unexpected(std::format("{} has no device \"{}\"; it found: {}", who, requested, joined(idsOf(list))));
  }
  if (list.devices.size() > 1) {
    return std::unexpected(std::format("{} found several devices ({}); choose one with --device", who,
                                       joined(idsOf(list))));
  }
  return list.devices.front();
}

std::string describeFacet(const ipc::FacetInfo& facet) {
  const std::string head = std::format("{} {}", facet.name, versionText(facet.version));
  if (!facet.unusable.empty()) return std::format("{}: cannot be used by this host - {}", head, facet.unusable);
  if (facet.name == host::pipe::kLaAcquisitionFacetName) {
    auto caps = host::pipe::LaAcquisitionClient::parseCapabilities(facet.info);
    if (!caps) return std::format("{}: {}", head, caps.error());
    std::string text = std::format("{}: {} channels, ", head, caps->num_channels);
    const auto& rates = caps->supported_sample_rates_milli_hz;
    if (!rates.empty()) {
      const auto [lowest, highest] = std::minmax_element(rates.begin(), rates.end());
      text += std::format("{}{}{}{}, ", rates.size(), rates.size() == 1 ? " sample rate " : " sample rates from ",
                          display_text::formatFrequency(*lowest),
                          rates.size() == 1 ? "" : std::format(" to {}", display_text::formatFrequency(*highest)));
    }
    return std::format("{}{}", text,
                       caps->bulk_ring ? "writes bulk ring" : "NO bulk ring - it cannot deliver samples to this host");
  }
  if (facet.name == host::pipe::kSiggenFacetName) {
    auto caps = host::pipe::SiggenClient::parseCapabilities(facet.info);
    if (!caps) return std::format("{}: {}", head, caps.error());
    return std::format("{}: {} outputs ({})", head, caps->num_ports, joined(caps->supported_waveforms));
  }
  return std::format("{} (not known to this host, listed only)", head);
}

namespace {

std::string unavailableWords(const ipc::DeviceInfo& device) {
  switch (device.unavailable) {
    case ipc::UnavailableReason::none:
      return {};
    case ipc::UnavailableReason::busy:
      return "in use by another program";
    case ipc::UnavailableReason::noPermission:
      return "no permission";
    case ipc::UnavailableReason::firmwareLoading:
      return "firmware loading";
    case ipc::UnavailableReason::other:
      return device.unavailableDetail.empty() ? std::string("driver gave no reason") : device.unavailableDetail;
    case ipc::UnavailableReason::noAnswerYet:
      return "no answer yet";
  }
  return std::format("unknown reason (code {})", static_cast<unsigned>(device.unavailable));
}

std::string listedEntry(const ipc::DeviceInfo& device) {
  std::string text = device.name;
  if (!device.identified) text += " (generic name)";
  if (!device.serialNumber.empty()) text += std::format(" (serial {})", device.serialNumber);
  if (device.unavailable != ipc::UnavailableReason::none) {
    text += std::format(", unavailable: {}", unavailableWords(device));
  }
  return text;
}

}

std::string describeDevices(std::string_view driver, const ipc::DeviceList& list) {
  const std::string name =
      list.pluginVersion.empty() ? std::string(driver) : std::format("{} {}", driver, list.pluginVersion);
  if (list.devices.empty()) return std::format("{}: no device found\n", name);
  std::string text = std::format("{}: {}{}", name, list.devices.size(),
                                 list.devices.size() == 1 ? " device\n" : " devices\n");
  for (const ipc::DeviceInfo& device : list.devices) {
    text += std::format("  {}  {}\n", device.id, listedEntry(device));
    for (const ipc::FacetInfo& facet : device.facets) text += std::format("    {}\n", describeFacet(facet));
  }
  return text;
}

std::string describeListedDevice(std::string_view driver, const ipc::DeviceInfo& device) {
  return std::format("{}/{} now listed as {}", driver, device.id, listedEntry(device));
}

std::string describeOpenProgress(std::string_view driverDeviceId, const ipc::OpenProgress& progress) {
  std::string words;
  switch (progress.code) {
    case ipc::OpenProgressCode::firmwareLoading:
      words = "firmware loading";
      break;
    case ipc::OpenProgressCode::waitingForDevice:
      words = "waiting for device to come back";
      break;
    case ipc::OpenProgressCode::other:
      break;
  }
  if (words.empty()) {
    words = progress.detail.empty() ? std::string("in progress") : progress.detail;
  } else if (!progress.detail.empty()) {
    words += std::format(" ({})", progress.detail);
  }
  return std::format("{} opening: {}", driverDeviceId, words);
}

std::string describeDeviceProperties(std::string_view driver, const ipc::DeviceInfo& device) {
  std::string text = std::format("{}/{}  {}", driver, device.id, device.name);
  if (!device.serialNumber.empty()) text += std::format(" (serial {})", device.serialNumber);
  text += "\n";
  for (const ipc::FacetInfo& facet : device.facets) {
    text += std::format("  {}\n", describeFacet(facet));
    if (facet.unusable.empty() && facet.name == host::pipe::kLaAcquisitionFacetName) {
      auto caps = host::pipe::LaAcquisitionClient::parseCapabilities(facet.info);
      if (caps) {
        if (!caps->supported_sample_rates_milli_hz.empty()) {
          text += std::format("    sample rates: {}\n", host::pipe::ratesText(caps->supported_sample_rates_milli_hz));
        }
        if (!caps->rate_ceilings_milli_hz.empty() || !caps->rate_groups.empty()) {
          text += std::format("    rate ceilings:\n{}{}", rateCeilingLines(caps->rate_ceilings_milli_hz, "      "),
                              rateGroupLines(caps->rate_groups, "      "));
        }
        if (!caps->channel_presets.empty()) {
          text += "    channel presets:\n";
          for (const auto& preset : caps->channel_presets) {
            text += std::format("      {}: {}{}\n", preset.channel, display_text::displayText(preset.name),
                                preset.colorId.empty() ? "" : std::format(" ({})", preset.colorId));
          }
        }
      }
    }
    if (facet.properties.empty()) {
      text += "    properties: none\n";
    } else {
      text += "    properties:\n";
      appendPropertyNodes(facet.properties, "      ", text);
    }
  }
  return text;
}

std::string formatLogLine(std::string_view driver_device_id, const ipc::LogEvent& event) {
  std::string line = std::format("[{}]", driver_device_id);
  if (!event.source.empty()) line += std::format("[{}]", event.source);
  return std::format("{}[{}] {}", line, levelName(event.level), event.message);
}

bool isErrorLog(const ipc::LogEvent& event) { return event.level == ipc::LogLevel::error; }

void CaptureEvents::onFacetEvent(const ipc::FacetEvent& event) {
  if (event.facet != ipc::la::kFacetName) return;
  auto decoded = ipc::la::decodeEvent(event.payload);
  if (!decoded) return;
  const auto* ended = std::get_if<ipc::la::CaptureEnded>(&*decoded);
  if (ended == nullptr) return;
  std::lock_guard lock(mutex_);
  latest_ = *ended;
}

std::optional<ipc::la::CaptureEnded> CaptureEvents::ended(uint64_t capture_id) const {
  std::lock_guard lock(mutex_);
  return latest_ && latest_->captureId == capture_id ? latest_ : std::nullopt;
}

std::optional<ipc::la::CaptureEnded> CaptureEvents::latest() const {
  std::lock_guard lock(mutex_);
  return latest_;
}

std::expected<OpenedDriver, std::string> openDevice(const host::PipeDriverHost& host, std::string_view driver_name,
                                                    std::string_view device, const std::filesystem::path& directory,
                                                    const std::stop_token& stop) {
  auto driver = selectDriver(host.drivers(), driver_name, directory);
  if (!driver) return std::unexpected(driver.error());
  std::string picked_id(device);
  if (picked_id.empty()) {
    auto list = host.listDevices(*driver, {}, stop);
    if (!list) return std::unexpected(std::format("could not list devices of driver \"{}\": {}", *driver,
                                                  list.error()));
    auto picked = selectDevice(*list, *driver, device);
    if (!picked) return std::unexpected(picked.error());
    picked_id = picked->id;
  }
  auto connection = host.connect(*driver, picked_id, {}, stop);
  if (!connection) {
    return std::unexpected(std::format("could not start driver \"{}\" for device \"{}\": {}", *driver, picked_id,
                                       connection.error().message));
  }
  const std::string id = std::format("{}/{}", *driver, picked_id);
  auto handshake = (*connection)->device();
  if (!handshake) return std::unexpected(std::format("driver \"{}\" made no handshake", id));
  OpenedDriver opened{{id, *handshake}, nullptr};
  opened.link = std::make_shared<host::ConnectionLink>(
      std::move(*connection), host::OpenedDevice{std::move(*handshake), {}}, host.requestTimeout());
  return opened;
}

}
