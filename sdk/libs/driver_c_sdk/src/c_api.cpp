/*
 * SPDX-License-Identifier: MIT
 */

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bitoscope_driver.h"
#include "device_bytes.h"
#include "device_location.h"
#include "driver_calls.h"
#include "driver_description.h"
#include "driver_model.h"
#include "generic_facet.h"
#include "facet_properties.h"
#include "frame_output.h"
#include "host_end.h"
#include "ipc_la_acquisition.h"
#include "ipc_signal_generator.h"
#include "la_runtime.h"
#include "numbers_as_text.h"
#include "plugin_model.h"
#include "private_stdio.h"
#include "signal_generator_facet.h"

namespace sdk = bitoscope::plugin_c_sdk;
namespace ipc = bitoscope::ipc;
namespace plugin = bitoscope::plugin;

namespace {

constexpr uint32_t kFacetMinor = 0;

constexpr uint32_t kChannelMaskBits = 32;
constexpr int kHostChannelColorCount = 32;
constexpr const char* kFacetsAreIdentifys = "facets and their properties are added in identify only";
constexpr const char* kGeneratorLocked = "signal generator cannot be changed while capture runs; nothing was sent to device";

int refused(bitoscope_reply* reply, const std::string& message) {
  sdk::logLine(ipc::LogLevel::error, message);
  if (reply != nullptr) reply->message = message;
  return BITOSCOPE_ERROR;
}

void keepTree(bitoscope_device& device, std::string facet, std::vector<ipc::props::PropertyNode> tree) {
  if (!tree.empty()) device.properties.push_back(sdk::FacetPropertyTree{std::move(facet), std::move(tree)});
}

const bitoscope_property_value* valueNamed(const bitoscope_capture* capture, const char* id) {
  if (capture == nullptr || id == nullptr) return nullptr;
  for (size_t i = 0; capture->properties != nullptr && i < capture->num_properties; ++i) {
    const bitoscope_property_value& value = capture->properties[i];
    if (value.id != nullptr && std::strcmp(value.id, id) == 0) return &value;
  }
  sdk::logMissingProperty(id);
  return nullptr;
}

bool empty(const char* text) { return text == nullptr || text[0] == '\0'; }

template <typename T>
T copiedFromPossiblyShorterStruct(const T* from, size_t size) {
  T out{};
  std::memcpy(&out, from, (std::min)(size, sizeof(T)));
  return out;
}

std::string aboutDevice(const char* id) { return std::format("device \"{}\"", id != nullptr ? id : ""); }

bool hasFacet(const bitoscope_device& device, std::string_view name, uint32_t major, uint32_t protocolMajor) {
  return std::any_of(device.facets.begin(), device.facets.end(), [&](const sdk::FacetRegistration& r) {
    return r.name == name && r.major == major && r.protocolMajor == protocolMajor;
  });
}

std::expected<std::vector<uint64_t>, std::string> rateCeilings(const bitoscope_logic_analyzer& la,
                                                               const std::vector<uint64_t>& rates) {
  if (la.num_rate_ceilings == 0) return std::vector<uint64_t>{};
  if (la.rate_ceilings_milli_hz == nullptr) return std::unexpected(std::string("rate ceilings missing"));
  if (la.num_rate_ceilings != la.num_channels) {
    return std::unexpected(std::format("{} rate ceilings for {} channels; give exactly one per number of channels (1 "
                                       "to {}), or none", la.num_rate_ceilings, la.num_channels, la.num_channels));
  }
  const uint64_t lowest = *std::min_element(rates.begin(), rates.end());
  std::vector<uint64_t> out(la.rate_ceilings_milli_hz, la.rate_ceilings_milli_hz + la.num_rate_ceilings);
  for (size_t i = 0; i < out.size(); ++i) {
    if (out[i] < lowest) {
      using bitoscope::display_text::formatFrequency;
      return std::unexpected(std::format("rate ceiling for {} channels, {}, is below lowest rate, {}: {} channels would have "
                                         "no rate",
                                         i + 1, formatFrequency(out[i]), formatFrequency(lowest), i + 1));
    }
  }
  return out;
}

std::expected<std::vector<ipc::la::RateGroup>, std::string> rateGroups(const bitoscope_logic_analyzer& la,
                                                                       const std::vector<uint64_t>& rates) {
  using bitoscope::display_text::channelsText;
  using bitoscope::display_text::formatFrequency;
  std::vector<ipc::la::RateGroup> out;
  if (la.num_rate_groups == 0) return out;
  if (la.rate_groups == nullptr) return std::unexpected(std::string("rate groups missing"));
  const uint64_t lowest = *std::min_element(rates.begin(), rates.end());
  const uint32_t every = sdk::everyChannel(la.num_channels);
  for (size_t i = 0; i < la.num_rate_groups; ++i) {
    const ipc::la::RateGroup group{la.rate_groups[i].channel_mask, la.rate_groups[i].rate_ceiling_milli_hz};
    if (group.channelMask == 0) return std::unexpected(std::format("rate group {} has no channel", i + 1));
    if ((group.channelMask & ~every) != 0) {
      return std::unexpected(std::format("rate group of {}, but this logic analyzer has channels 0 to {}",
                                         channelsText(group.channelMask), la.num_channels - 1));
    }
    if (std::ranges::contains(out, group.channelMask, &ipc::la::RateGroup::channelMask)) {
      return std::unexpected(std::format("two rate groups of {}", channelsText(group.channelMask)));
    }
    if (group.rateCeilingMilliHz < lowest) {
      return std::unexpected(std::format("rate ceiling of {}, {}, is below lowest rate, {}: no rate would be left",
                                         channelsText(group.channelMask), formatFrequency(group.rateCeilingMilliHz),
                                         formatFrequency(lowest)));
    }
    out.push_back(group);
  }
  if (!std::ranges::contains(out, every, &ipc::la::RateGroup::channelMask)) {
    return std::unexpected(std::format("no rate group holds all channels, 0 to {}: capture on all of them would have no "
                                       "rate", la.num_channels - 1));
  }
  return out;
}

bool isColorId(const std::string& id) {
  static constexpr std::string_view kPrefix = "color-";
  if (id.size() <= kPrefix.size() || id.compare(0, kPrefix.size(), kPrefix) != 0) return false;
  const std::string digits = id.substr(kPrefix.size());
  if (digits.size() > 2 || digits[0] == '0' || digits.find_first_not_of("0123456789") != std::string::npos) return false;
  const int n = std::stoi(digits);
  return n >= 1 && n <= kHostChannelColorCount;
}

std::expected<std::vector<ipc::la::ChannelPreset>, std::string> channelPresets(const bitoscope_logic_analyzer& la) {
  std::vector<ipc::la::ChannelPreset> out;
  if (la.num_channel_presets == 0) return out;
  if (la.channel_presets == nullptr) return std::unexpected(std::string("channel presets missing"));
  for (size_t i = 0; i < la.num_channel_presets; ++i) {
    const bitoscope_channel_preset& p = la.channel_presets[i];
    if (p.channel >= la.num_channels) {
      return std::unexpected(std::format("channel preset for channel {}, but this logic analyzer has channels 0 to {}",
                                         p.channel, la.num_channels - 1));
    }
    if (std::any_of(out.begin(), out.end(), [&](const ipc::la::ChannelPreset& o) { return o.channel == p.channel; })) {
      return std::unexpected(std::format("channel {} has two channel presets", p.channel));
    }
    ipc::la::ChannelPreset preset{p.channel, p.name != nullptr ? p.name : "", p.color_id != nullptr ? p.color_id : ""};
    if (!preset.colorId.empty() && !isColorId(preset.colorId)) {
      return std::unexpected(std::format("channel {}'s preset color \"{}\" is not one of \"color-1\" to \"color-32\"",
                                         p.channel, preset.colorId));
    }
    out.push_back(std::move(preset));
  }
  return out;
}

}

int sdk::addOwnFacet(bitoscope_device* device, const bitoscope_facet& f, bool commandRequired, OwnFacetMaker maker,
                     bitoscope_reply* reply) {
  try {
    if (device == nullptr) return BITOSCOPE_ERROR;
    const std::string where = std::format("bitoscope_add_facet (device \"{}\"): ", device->id);
    if (device->facetsFixed) return refused(reply, where + kFacetsAreIdentifys);
    if (empty(f.name)) return refused(reply, std::format("{}facet needs name", where));
    if (commandRequired && f.command == nullptr) {
      return refused(reply, std::format("{}facet \"{}\" has no command function", where, f.name));
    }
    const uint32_t major = f.version_major == 0 ? 1 : f.version_major;
    if (hasFacet(*device, f.name, major, f.protocol_major)) {
      return refused(reply, std::format(
          "{}facet \"{}\" major {}{} is registered already", where, f.name, major,
          f.protocol_major != 0 ? std::format(" for protocol major {}", f.protocol_major) : std::string()));
    }
    if (f.num_capabilities > 0 && f.capabilities == nullptr) {
      return refused(reply, std::format("{}capabilities missing", where));
    }
    if (f.info_size > 0 && f.info == nullptr) return refused(reply, std::format("{}info missing", where));
    sdk::FacetRegistration registration;
    registration.name = f.name;
    registration.major = major;
    registration.minor = f.version_minor;
    registration.protocolMajor = f.protocol_major;
    for (size_t i = 0; i < f.num_capabilities; ++i) {
      if (empty(f.capabilities[i])) return refused(reply, std::format("{}capability needs name", where));
      registration.capabilities.emplace_back(f.capabilities[i]);
    }
    auto tree = sdk::propertyTreeOf(f.properties, f.num_properties);
    if (!tree) return refused(reply, where + tree.error());
    const auto* info = static_cast<const uint8_t*>(f.info);
    registration.info.assign(info, info + f.info_size);
    registration.makeHandler = [name = registration.name, maker = std::move(maker),
                                device](const std::vector<ipc::props::PropertyValue>&) {
      return maker(name, device->session);
    };
    keepTree(*device, registration.name, std::move(*tree));
    device->facets.push_back(std::move(registration));
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

namespace bitoscope::plugin_c_sdk {

std::expected<void, std::string> addFoundDevice(bitoscope_found_devices& found, const char* id,
                                                plugin::Location location, const char* appearanceKey) {
  if (empty(id)) return std::unexpected(std::string("device needs id (host picks device by it)"));
  const std::string named = id;
  if (std::any_of(found.devices.begin(), found.devices.end(), [&](const SourceDevice& d) { return d.id == named; })) {
    return std::unexpected(std::format("id \"{}\" is found already", named));
  }
  SourceDevice located;
  located.id = named;
  if (appearanceKey != nullptr) located.appearanceKey = appearanceKey;
  located.location = std::move(location);
  found.devices.push_back(std::move(located));
  return {};
}

int foundDeviceAnswer(std::string_view function, const std::expected<void, std::string>& added) {
  if (!added) return refused(nullptr, std::format("{}: {}", function, added.error()));
  return BITOSCOPE_OK;
}

}

extern "C" {

int bitoscope_run_driver_sized(int argc, char** argv, const bitoscope_driver* driver, size_t driver_size) {
  try {
    if (driver == nullptr) {
      std::fprintf(stderr, "bitoscope driver: bitoscope_run_driver() was given no driver description\n");
      return sdk::kExitFailed;
    }
    const bitoscope_driver described = copiedFromPossiblyShorterStruct(driver, driver_size);
    std::vector<std::string> args;
    for (int i = 1; argv != nullptr && i < argc; ++i) args.emplace_back(argv[i] != nullptr ? argv[i] : "");
    auto stdio = sdk::takeStdio(2);
    if (!stdio) {
      std::fprintf(stderr, "bitoscope driver: cannot take stdin and stdout for host: %s\n", stdio.error().c_str());
      return sdk::kExitFailed;
    }
    sdk::DriverRunOptions options;
    options.endProcess = &sdk::endThisProcessWithoutCleanup;
    return sdk::runDriver(args, *stdio->in, *stdio->out, described, options);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "bitoscope driver: %s\n", e.what());
    return sdk::kExitFailed;
  } catch (...) {
    return sdk::kExitFailed;
  }
}

int bitoscope_add_found_device(bitoscope_found_devices* found, const char* id) {
  try {
    if (found == nullptr) return BITOSCOPE_ERROR;
    return sdk::foundDeviceAnswer("bitoscope_add_found_device", sdk::addFoundDevice(*found, id, {}, nullptr));
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_located_device_sized(bitoscope_found_devices* found, const bitoscope_found_device* device,
                                       size_t device_size) {
  try {
    if (found == nullptr || device == nullptr) return BITOSCOPE_ERROR;
    const bitoscope_found_device given = copiedFromPossiblyShorterStruct(device, device_size);
    auto location = sdk::locationOf(given);
    if (!location) return sdk::foundDeviceAnswer("bitoscope_add_located_device", std::unexpected(location.error()));
    return sdk::foundDeviceAnswer("bitoscope_add_located_device",
                                  sdk::addFoundDevice(*found, given.id, std::move(*location), given.appearance_key));
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_serial_device(bitoscope_found_devices* found, const char* id,
                                const bitoscope_serial_location* location, const char* appearance_key) {
  try {
    if (found == nullptr) return BITOSCOPE_ERROR;
    if (location == nullptr || empty(location->port)) {
      return sdk::foundDeviceAnswer("bitoscope_add_serial_device",
                                    std::unexpected(std::format("{} gives no serial port name", aboutDevice(id))));
    }
    return sdk::foundDeviceAnswer(
        "bitoscope_add_serial_device",
        sdk::addFoundDevice(*found, id, plugin::toLocation(plugin::SerialLocation{location->port}), appearance_key));
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_network_device(bitoscope_found_devices* found, const char* id,
                                 const bitoscope_network_location* location, const char* appearance_key) {
  try {
    if (found == nullptr) return BITOSCOPE_ERROR;
    if (location == nullptr || empty(location->address)) {
      return sdk::foundDeviceAnswer("bitoscope_add_network_device",
                                    std::unexpected(std::format("{} gives no network address", aboutDevice(id))));
    }
    const plugin::NetworkLocation network{location->address, location->port};
    return sdk::foundDeviceAnswer("bitoscope_add_network_device",
                                  sdk::addFoundDevice(*found, id, plugin::toLocation(network), appearance_key));
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_serial_location_of(const bitoscope_found_device* device, bitoscope_serial_location* location) {
  try {
    if (device == nullptr || location == nullptr) return BITOSCOPE_ERROR;
    auto given = sdk::locationOf(*device);
    if (!given || !plugin::serialLocationOf(*given)) return BITOSCOPE_ERROR;
    location->port = reinterpret_cast<const char*>(device->place);
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_network_location_of(const bitoscope_found_device* device, bitoscope_network_location* location) {
  try {
    if (device == nullptr || location == nullptr) return BITOSCOPE_ERROR;
    auto given = sdk::locationOf(*device);
    if (!given) return BITOSCOPE_ERROR;
    const auto network = plugin::networkLocationOf(*given);
    if (!network) return BITOSCOPE_ERROR;
    location->address = reinterpret_cast<const char*>(device->place + 2);
    location->port = network->port;
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_report_progress(bitoscope_progress* progress, int code, const char* detail) {
  try {
    if (progress == nullptr) return BITOSCOPE_ERROR;
    auto reported = sdk::reportProgress(*progress, code, detail != nullptr ? detail : "");
    if (!reported) return refused(nullptr, std::format("bitoscope_report_progress: {}", reported.error()));
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_set_name(bitoscope_device* device, const char* name) {
  try {
    if (device == nullptr) return BITOSCOPE_ERROR;
    device->name = name != nullptr ? name : "";
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_set_serial_number(bitoscope_device* device, const char* serial_number) {
  try {
    if (device == nullptr) return BITOSCOPE_ERROR;
    device->serialNumber = serial_number != nullptr ? serial_number : "";
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_logic_analyzer_sized(bitoscope_device* device, const bitoscope_logic_analyzer* analyzer,
                                       size_t analyzer_size, bitoscope_reply* reply) {
  try {
    if (device == nullptr || analyzer == nullptr) return BITOSCOPE_ERROR;
    const bitoscope_logic_analyzer la = copiedFromPossiblyShorterStruct(analyzer, analyzer_size);
    const std::string where = std::format("bitoscope_add_logic_analyzer (device \"{}\"): ", device->id);
    if (device->facetsFixed) return refused(reply, where + kFacetsAreIdentifys);
    if (la.capture == nullptr) return refused(reply, std::format("{}no capture function", where));
    if (la.num_channels == 0 || la.num_channels > kChannelMaskBits) {
      return refused(reply, std::format("{}{} channels; logic analyzer has 1 to 32", where, la.num_channels));
    }
    if (la.num_sample_rates == 0 || la.sample_rates_milli_hz == nullptr) {
      return refused(reply, std::format("{}no sample rate", where));
    }
    if (auto checked = sdk::checkDeviceBytes(la.device_bytes, la.num_channels); !checked) {
      return refused(reply, where + checked.error());
    }
    if (hasFacet(*device, ipc::la::kFacetName, ipc::la::kFacetMajor, 0)) {
      return refused(reply, std::format("{}device has logic analyzer already", where));
    }
    sdk::LogicAnalyzerRegistration registration;
    registration.numChannels = la.num_channels;
    registration.sampleRatesMilliHz.assign(la.sample_rates_milli_hz, la.sample_rates_milli_hz + la.num_sample_rates);
    registration.capture = la.capture;
    registration.deviceBytes = la.device_bytes;
    registration.prepare = la.prepare;
    if (la.rate_ceiling_reason != nullptr) registration.rateCeilingReason = la.rate_ceiling_reason;
    registration.applyDuringCapture = la.apply_during_capture;
    registration.silenceLimitMs = la.silence_limit_ms;
    auto ceilings = rateCeilings(la, registration.sampleRatesMilliHz);
    if (!ceilings) return refused(reply, where + ceilings.error());
    registration.rateCeilingsMilliHz = std::move(*ceilings);
    auto groups = rateGroups(la, registration.sampleRatesMilliHz);
    if (!groups) return refused(reply, where + groups.error());
    registration.rateGroups = std::move(*groups);
    auto presets = channelPresets(la);
    if (!presets) return refused(reply, where + presets.error());
    auto tree = sdk::propertyTreeOf(la.properties, la.num_properties);
    if (!tree) return refused(reply, where + tree.error());
    ipc::la::LaAcquisitionInfo described;
    described.numChannels = la.num_channels;
    described.supportedSampleRatesMilliHz = registration.sampleRatesMilliHz;
    described.bulkRing = true;
    described.rateCeilingsMilliHz = registration.rateCeilingsMilliHz;
    described.rateGroups = registration.rateGroups;
    const auto& rates = registration.sampleRatesMilliHz;
    described.defaultSampleRateMilliHz =
        std::find(rates.begin(), rates.end(), la.default_sample_rate_milli_hz) != rates.end()
            ? la.default_sample_rate_milli_hz
            : rates.front();
    described.channelPresets = std::move(*presets);
    auto info = ipc::la::encodeInfo(described);
    if (!info) return refused(reply, std::format("{}its description could not be encoded: {}", where, info.error()));
    device->facets.push_back(sdk::FacetRegistration{
        std::string(ipc::la::kFacetName), ipc::la::kFacetMajor, kFacetMinor, 0, {}, std::move(*info),
        [registration = std::move(registration), device](const std::vector<ipc::props::PropertyValue>& values) {
          sdk::LogicAnalyzerRegistration session = registration;
          session.session = device->session;
          return std::unique_ptr<sdk::FacetHandler>(std::make_unique<sdk::LaRuntime>(session, values));
        }});
    keepTree(*device, std::string(ipc::la::kFacetName), std::move(*tree));
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_signal_generator_sized(bitoscope_device* device, const bitoscope_signal_generator* generator,
                                         size_t generator_size, bitoscope_reply* reply) {
  try {
    if (device == nullptr || generator == nullptr) return BITOSCOPE_ERROR;
    const bitoscope_signal_generator g = copiedFromPossiblyShorterStruct(generator, generator_size);
    const std::string where = std::format("bitoscope_add_signal_generator (device \"{}\"): ", device->id);
    if (device->facetsFixed) return refused(reply, where + kFacetsAreIdentifys);
    if (g.start == nullptr) return refused(reply, std::format("{}no start function", where));
    if (g.stop == nullptr) return refused(reply, std::format("{}no stop function", where));
    if (g.configure == nullptr) return refused(reply, std::format("{}no configure function", where));
    if (g.num_channels == 0 || g.num_channels > kChannelMaskBits) {
      return refused(reply, std::format("{}{} outputs; signal generator has 1 to 32", where, g.num_channels));
    }
    if (g.num_waveforms > 0 && g.waveforms == nullptr) {
      return refused(reply, std::format("{}waveform names missing", where));
    }
    ipc::siggen::SignalGeneratorInfo described{g.num_channels, {}, g.min_frequency_milli_hz, g.max_frequency_milli_hz,
                                               g.supports_synchronized_start != 0};
    for (size_t i = 0; i < g.num_waveforms; ++i) {
      if (empty(g.waveforms[i])) return refused(reply, std::format("{}waveform needs name", where));
      described.supportedWaveforms.emplace_back(g.waveforms[i]);
    }
    const std::string name(ipc::siggen::kFacetName);
    if (hasFacet(*device, name, ipc::siggen::kFacetMajor, 0)) {
      return refused(reply, std::format("{}device has signal generator already", where));
    }
    auto tree = sdk::propertyTreeOf(g.properties, g.num_properties);
    if (!tree) return refused(reply, where + tree.error());
    const bool locked = g.locked_during_capture != 0;
    const std::span<const bitoscope_property> properties(g.properties, g.num_properties);
    const auto changeable = std::ranges::find_if(
        properties, [](const bitoscope_property& p) { return p.changeable_during_capture != 0; });
    if (locked && changeable != properties.end()) {
      return refused(reply, std::format("{}property \"{}\" may change during capture, but generator is locked during it",
                                        where, changeable->id));
    }
    auto info = ipc::siggen::encodeInfo(described);
    if (!info) return refused(reply, std::format("{}its description could not be encoded: {}", where, info.error()));
    const sdk::SignalGeneratorRegistration registration{g.start, g.stop, g.configure, nullptr, g.apply_properties};
    device->facets.push_back(sdk::FacetRegistration{
        name, ipc::siggen::kFacetMajor, kFacetMinor, 0, {}, std::move(*info),
        [registration, device](const std::vector<ipc::props::PropertyValue>&) {
          sdk::SignalGeneratorRegistration session = registration;
          session.session = device->session;
          return sdk::makeSignalGeneratorFacet(session);
        },
        locked ? kGeneratorLocked : ""});
    keepTree(*device, name, std::move(*tree));
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_read_square_wave(const bitoscope_waveform* waveform, bitoscope_square_wave* square,
                               bitoscope_reply* reply) {
  try {
    if (waveform == nullptr || square == nullptr) return BITOSCOPE_ERROR;
    const auto* bytes = static_cast<const uint8_t*>(waveform->params);
    auto decoded = ipc::siggen::decodeSquare(std::span<const uint8_t>(bytes, bytes != nullptr ? waveform->params_size : 0));
    if (!decoded) {
      if (reply != nullptr) reply->message = decoded.error().message;
      return BITOSCOPE_ERROR;
    }
    square->frequency_milli_hz = decoded->frequencyMilliHz;
    square->duty_percent = decoded->dutyPercent;
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_add_facet_sized(bitoscope_device* device, const bitoscope_facet* facet, size_t facet_size,
                              bitoscope_reply* reply) {
  try {
    if (device == nullptr || facet == nullptr) return BITOSCOPE_ERROR;
    const bitoscope_facet f = copiedFromPossiblyShorterStruct(facet, facet_size);
    const sdk::GenericRegistration generic{f.command, nullptr, f.apply_properties};
    constexpr bool commandRequired = true;
    return sdk::addOwnFacet(
        device, f, commandRequired,
        [generic](const std::string& name, void* session) {
          sdk::GenericRegistration registration = generic;
          registration.session = session;
          return sdk::makeGenericFacet(name, registration);
        },
        reply);
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}


int bitoscope_reply_payload(bitoscope_reply* reply, const void* payload, size_t payload_size) {
  try {
    if (reply == nullptr || (payload == nullptr && payload_size > 0)) return BITOSCOPE_ERROR;
    const auto* bytes = static_cast<const uint8_t*>(payload);
    reply->payload.assign(bytes, bytes + payload_size);
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int bitoscope_reply_refused_property(bitoscope_reply* reply, const char* id) {
  try {
    if (reply == nullptr) return BITOSCOPE_ERROR;
    reply->refusedProperty = id != nullptr ? id : "";
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int64_t bitoscope_property_integer(const bitoscope_capture* capture, const char* id) {
  try {
    const bitoscope_property_value* value = valueNamed(capture, id);
    return value != nullptr ? value->integer : 0;
  } catch (...) {
    return 0;
  }
}

int bitoscope_property_boolean(const bitoscope_capture* capture, const char* id) {
  try {
    const bitoscope_property_value* value = valueNamed(capture, id);
    return value != nullptr ? value->boolean : 0;
  } catch (...) {
    return 0;
  }
}

uint32_t bitoscope_property_enum_index(const bitoscope_capture* capture, const char* id) {
  try {
    const bitoscope_property_value* value = valueNamed(capture, id);
    return value != nullptr ? value->enum_index : 0;
  } catch (...) {
    return 0;
  }
}

void bitoscope_device_gone(bitoscope_sink* sink, const char* reason) {
  try {
    const std::string why = reason != nullptr && reason[0] != '\0' ? reason : "device is gone";
    if (auto sent = sdk::sendDeviceLost(why); !sent) {
      sdk::logLine(ipc::LogLevel::warning, std::format("host could not be told that device is gone: {}", sent.error()));
    }
    if (sink != nullptr) bitoscope_fail_capture(sink, why.c_str());
  } catch (...) {
  }
}

int bitoscope_send_event(const char* facet, const void* payload, size_t payload_size) {
  try {
    if (empty(facet) || (payload == nullptr && payload_size > 0)) return BITOSCOPE_ERROR;
    const auto* bytes = static_cast<const uint8_t*>(payload);
    auto sent = sdk::sendFacetEvent(facet, ipc::Bytes(bytes, bytes + payload_size));
    if (!sent) return refused(nullptr, std::format("bitoscope_send_event ({}): {}", facet, sent.error()));
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

}
