/*
 * SPDX-License-Identifier: MIT
 */

#include "bitoscope_driver_cpp.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <format>
#include <string>
#include <utility>
#include <variant>

#include "cpp_twins.h"
#include "device_location.h"
#include "numbers_as_text.h"
#include "place_bytes.h"
#include "driver_model.h"
#include "facet_properties.h"
#include "frame_output.h"
#include "generic_facet.h"
#include "ipc_signal_generator.h"
#include "plugin_model.h"

namespace bitoscope::plugin {

using display_text::withThousands;

namespace {

bool sizeMatches(Sink& sink, std::span<const uint8_t> samples, uint64_t numSamples) {
  const uint64_t want = sink.sampleBytes(numSamples);
  if (samples.size() == want) return true;
  sink.fail(std::format("write of {} samples with {} bytes; they take {} bytes", withThousands(numSamples),
                        withThousands(samples.size()), withThousands(want)));
  return false;
}

namespace siggen = bitoscope::ipc::siggen;

}

std::expected<SquareWave, std::string> decodeSquareWave(std::span<const uint8_t> params) {
  auto square = siggen::decodeSquare(params);
  if (!square) return std::unexpected(square.error().message);
  return SquareWave{square->frequencyMilliHz, square->dutyPercent};
}

bool Sink::writeRuns(std::span<const uint8_t> payload, uint64_t numSamples) {
  return bitoscope_write_runs(sink_, payload.data(), payload.size(), numSamples) == BITOSCOPE_OK;
}

bool Sink::write(std::span<const uint8_t> samples, uint64_t numSamples) {
  if (!sizeMatches(*this, samples, numSamples)) return false;
  return bitoscope_write_samples(sink_, samples.data(), numSamples) == BITOSCOPE_OK;
}

bool Sink::writeNow(std::span<const uint8_t> samples, uint64_t numSamples) {
  if (!sizeMatches(*this, samples, numSamples)) return false;
  return bitoscope_write_samples_now(sink_, samples.data(), numSamples) == BITOSCOPE_OK;
}

std::span<uint8_t> Sink::begin(uint64_t maxSamples, bool wait) {
  void* room = bitoscope_begin_samples(sink_, maxSamples, wait ? 1 : 0);
  if (room == nullptr) return {};
  return std::span<uint8_t>(static_cast<uint8_t*>(room), static_cast<size_t>(sampleBytes(maxSamples)));
}

bool Sink::commit(uint64_t numSamples) { return bitoscope_commit_samples(sink_, numSamples) == BITOSCOPE_OK; }

uint64_t Sink::maxChunkSamples() const { return bitoscope_max_chunk_samples(sink_); }

uint64_t Sink::sampleBytes(uint64_t numSamples) const { return bitoscope_sample_bytes(sink_, numSamples); }

uint64_t Sink::slotBytes() const { return bitoscope_slot_bytes(sink_); }

bool Sink::stopping() const { return bitoscope_stopping(sink_) != 0; }

bool Sink::failed() const { return bitoscope_capture_failed(sink_) != 0; }

void Sink::fail(std::string_view reason) { bitoscope_fail_capture(sink_, std::string(reason).c_str()); }

void Sink::deviceGone(std::string_view reason) { bitoscope_device_gone(sink_, std::string(reason).c_str()); }

bool Sink::setDeviceBytes(const DeviceBytes& bytes) {
  const bitoscope_device_bytes c{static_cast<int>(bytes.layout), bytes.channelMask, bytes.strideBytes};
  return bitoscope_set_device_bytes(sink_, &c) == BITOSCOPE_OK;
}

std::optional<RingFill> Sink::ringFill() const {
  RingFill fill;
  if (bitoscope_ring_fill(sink_, &fill.highWaterSlots, &fill.slotCount) != BITOSCOPE_OK) return std::nullopt;
  return fill;
}

std::expected<void, std::string> LogicAnalyzer::prepare(const Capture&, Sink&) { return {}; }

std::expected<void, PropertyRefusal> LogicAnalyzer::applyDuringCapture(std::span<const PropertyValue>) { return {}; }
std::expected<void, PropertyRefusal> SignalGenerator::applyProperties(std::span<const PropertyValue>, bool) { return {}; }

LogicAnalyzer* Session::logicAnalyzer() { return nullptr; }
SignalGenerator* Session::signalGenerator() { return nullptr; }

std::expected<CommandAnswer, std::string> Session::command(std::string_view, std::span<const uint8_t>) {
  return std::unexpected(std::string("session answers no commands of its own facets"));
}

std::expected<void, std::string> sendEvent(std::string_view facet, std::span<const uint8_t> payload) {
  return plugin_c_sdk::sendFacetEvent(std::string(facet), ipc::Bytes(payload.begin(), payload.end()));
}

bool Device::setName(std::string_view name) {
  return bitoscope_set_name(device_, std::string(name).c_str()) == BITOSCOPE_OK;
}

bool Device::setSerialNumber(std::string_view serialNumber) {
  return bitoscope_set_serial_number(device_, std::string(serialNumber).c_str()) == BITOSCOPE_OK;
}

namespace {

std::expected<void, std::string> refusalOf(int status, const bitoscope_reply& reply) {
  if (status == BITOSCOPE_OK) return {};
  return std::unexpected(reply.message);
}

}

std::expected<void, std::string> Device::add(const LogicAnalyzerInfo& analyzer) {
  const plugin_c_sdk::CLogicAnalyzer twin(analyzer);
  if (!twin.error().empty()) {
    std::string why = std::format("logic analyzer was refused: its properties: {}", twin.error());
    log(LogLevel::error, "{}", why);
    return std::unexpected(std::move(why));
  }
  bitoscope_reply reply;
  return refusalOf(bitoscope_add_logic_analyzer(device_, &twin.get(), &reply), reply);
}

std::expected<void, std::string> Device::add(const SignalGeneratorInfo& generator) {
  const plugin_c_sdk::CSignalGenerator twin(generator);
  if (!twin.error().empty()) {
    std::string why = std::format("signal generator was refused: its properties: {}", twin.error());
    log(LogLevel::error, "{}", why);
    return std::unexpected(std::move(why));
  }
  bitoscope_reply reply;
  return refusalOf(bitoscope_add_signal_generator(device_, &twin.get(), &reply), reply);
}

namespace {

class SessionFacet final : public plugin_c_sdk::FacetHandler {
 public:
  SessionFacet(std::string name, Session* session) : name_(std::move(name)), session_(session) {}

  plugin_c_sdk::FacetAnswer handle(std::span<const uint8_t> payload) override {
    if (session_ == nullptr) return ipc::Refusal{std::format("facet \"{}\" has no session", name_)};
    try {
      auto answer = session_->command(name_, payload);
      if (!answer) return ipc::Refusal{std::format("facet \"{}\" does not know this command: {}", name_,
                                                   answer.error())};
      return ipc::FacetReply{answer->ok, std::move(answer->message),
                             ipc::Bytes(answer->payload.begin(), answer->payload.end())};
    } catch (const std::exception& e) {
      return ipc::FacetReply{false, std::format("facet's command function threw: {}", e.what()), {}};
    } catch (...) {
      return ipc::FacetReply{false, "facet's command function threw", {}};
    }
  }

 private:
  std::string name_;
  Session* session_;
};

}

std::expected<void, std::string> Device::add(const FacetInfo& facet) {
  std::vector<const char*> capabilities;
  for (const std::string& capability : facet.capabilities) capabilities.push_back(capability.c_str());
  bitoscope_facet f{};
  f.name = facet.name.c_str();
  f.version_major = facet.versionMajor;
  f.version_minor = facet.versionMinor;
  f.capabilities = capabilities.empty() ? nullptr : capabilities.data();
  f.num_capabilities = capabilities.size();
  f.info = facet.info.empty() ? nullptr : facet.info.data();
  f.info_size = facet.info.size();
  constexpr bool commandRequired = false;
  bitoscope_reply reply;
  const int status = plugin_c_sdk::addOwnFacet(
      device_, f, commandRequired,
      [](const std::string& name, void* session) -> std::unique_ptr<plugin_c_sdk::FacetHandler> {
        return std::make_unique<SessionFacet>(name, static_cast<Session*>(session));
      },
      &reply);
  return refusalOf(status, reply);
}

namespace {

int64_t valueOf(const Capture& capture, std::string_view id, auto field) {
  const auto it = capture.properties.find(id);
  if (it == capture.properties.end()) {
    plugin_c_sdk::logMissingProperty(id);
    return 0;
  }
  return static_cast<int64_t>(it->second.*field);
}

}

int64_t Capture::integer(std::string_view id) const { return valueOf(*this, id, &PropertyValue::integer); }

bool Capture::boolean(std::string_view id) const { return valueOf(*this, id, &PropertyValue::boolean) != 0; }

uint32_t Capture::enumIndex(std::string_view id) const {
  return static_cast<uint32_t>(valueOf(*this, id, &PropertyValue::enumIndex));
}

Location toLocation(const SerialLocation& location) {
  Location out{Transport::serial, {}};
  plugin_c_sdk::appendTerminatedText(out.place, location.port);
  return out;
}

Location toLocation(const NetworkLocation& location) {
  Location out{Transport::network, {}};
  plugin_c_sdk::appendLe16(out.place, location.port);
  plugin_c_sdk::appendTerminatedText(out.place, location.address);
  return out;
}

std::optional<SerialLocation> serialLocationOf(const Location& location) {
  if (location.transport != Transport::serial) return std::nullopt;
  const auto port = plugin_c_sdk::terminatedTextAt(location.place, 0);
  if (!port) return std::nullopt;
  return SerialLocation{std::string(*port)};
}

std::optional<NetworkLocation> networkLocationOf(const Location& location) {
  if (location.transport != Transport::network || location.place.size() < 2) return std::nullopt;
  const auto address = plugin_c_sdk::terminatedTextAt(location.place, 2);
  if (!address) return std::nullopt;
  return NetworkLocation{std::string(*address), plugin_c_sdk::le16At(location.place, 0)};
}

bool Progress::report(ProgressCode code, std::string_view detail) {
  return bitoscope_report_progress(progress_, static_cast<int>(code), std::string(detail).c_str()) == BITOSCOPE_OK;
}

namespace {

int addEnumerated(bitoscope_found_devices* found, const EnumeratedDevice& device) {
  const plugin_c_sdk::CFoundDevice given(device.id, device.location, device.appearanceKey, nullptr);
  return bitoscope_add_located_device(found, &given.get());
}

int statusOf(DeviceProblem problem) {
  switch (problem) {
    case DeviceProblem::busy:
      return BITOSCOPE_BUSY;
    case DeviceProblem::noPermission:
      return BITOSCOPE_NO_PERMISSION;
    case DeviceProblem::firmwareLoading:
      return BITOSCOPE_FIRMWARE_LOADING;
    case DeviceProblem::notSupported:
      return BITOSCOPE_NOT_SUPPORTED;
    case DeviceProblem::other:
      break;
  }
  return BITOSCOPE_ERROR;
}

constexpr const char* kNoOpen =
    "driver description has no open function: it returns session that runs device's facets";

bool hasFacet(const bitoscope_device& device, std::string_view name) {
  return std::any_of(device.facets.begin(), device.facets.end(),
                     [&](const bitoscope::plugin_c_sdk::FacetRegistration& r) { return r.name == name; });
}

std::string missingFacetOf(const bitoscope_device& device, Session& session) {
  if (hasFacet(device, plugin_c_sdk::kLaFacetName) && session.logicAnalyzer() == nullptr) return "logic analyzer";
  if (hasFacet(device, siggen::kFacetName) && session.signalGenerator() == nullptr) {
    return "signal generator";
  }
  return {};
}

template <typename Call>
int deviceCall(bitoscope_reply* reply, std::string_view function, Call&& call) {
  DeviceFailure failure;
  try {
    std::expected<void, DeviceFailure> done = call();
    if (done) return BITOSCOPE_OK;
    failure = std::move(done.error());
  } catch (const std::exception& e) {
    failure.detail = std::format("{} threw: {}", function, e.what());
  } catch (...) {
    failure.detail = std::format("{} threw", function);
  }
  if (!failure.detail.empty()) (void)bitoscope_reply_message(reply, failure.detail.c_str());
  return statusOf(failure.problem);
}

}

Finder::Finder(bitoscope_finder* finder) : finder_(finder, &bitoscope_free_finder) {}

Driver::Driver(DriverDescription description) : description_(std::move(description)) {
  driver_.display_name = description_.displayName.c_str();
  driver_.version = description_.version.c_str();
  driver_.transport = static_cast<bitoscope_transport>(description_.transport);
  driver_.finder = description_.finder.get();
  driver_.enumerate = description_.enumerate ? &Driver::enumerate : nullptr;
  driver_.identify = description_.identify ? &Driver::identify : nullptr;
  driver_.user = this;
  driver_.open = &Driver::open;
  driver_.close = &Driver::close;
  driver_.held_check = description_.heldCheck ? &Driver::heldCheck : nullptr;
}

int Driver::enumerate(void* user, const bitoscope_connection* connection, bitoscope_found_devices* found) {
  auto* self = static_cast<Driver*>(user);
  try {
    auto ids = self->description_.enumerate(plugin_c_sdk::cppConnection(connection));
    if (!ids) {
      log(LogLevel::error, "devices could not be looked for: {}", ids.error());
      return BITOSCOPE_ERROR;
    }
    for (const EnumeratedDevice& device : *ids) {
      if (addEnumerated(found, device) != BITOSCOPE_OK) return BITOSCOPE_ERROR;
    }
    return BITOSCOPE_OK;
  } catch (const std::exception& e) {
    log(LogLevel::error, "enumerate threw: {}", e.what());
  } catch (...) {
    log(LogLevel::error, "enumerate threw");
  }
  return BITOSCOPE_ERROR;
}

int Driver::identify(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                     bitoscope_reply* reply) {
  auto* self = static_cast<Driver*>(user);
  Device described(device);
  return deviceCall(reply, "identify", [&] { return self->description_.identify(plugin_c_sdk::cppFoundDevice(*found), described); });
}

int Driver::open(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                 bitoscope_progress* progress, void** session, bitoscope_reply* reply) {
  auto* self = static_cast<Driver*>(user);
  Device described(device);
  Progress reports(progress);
  return deviceCall(reply, "open", [&]() -> std::expected<void, DeviceFailure> {
    if (!self->description_.open) return std::unexpected(DeviceFailure{DeviceProblem::other, kNoOpen});
    auto opened = self->description_.open(plugin_c_sdk::cppFoundDevice(*found), described, reports);
    if (!opened) return std::unexpected(std::move(opened.error()));
    if (*opened == nullptr) return std::unexpected(DeviceFailure{DeviceProblem::other, "open gave no session"});
    if (auto missing = missingFacetOf(*device, **opened); !missing.empty()) {
      return std::unexpected(DeviceFailure{DeviceProblem::other, std::format(
          "open gave session without {}, though identify described one", missing)});
    }
    *session = opened->release();
    return {};
  });
}

void Driver::close([[maybe_unused]] void* user, void* session) { delete static_cast<Session*>(session); }

int Driver::heldCheck(void* user, const bitoscope_found_device* device) {
  try {
    return static_cast<Driver*>(user)->description_.heldCheck(plugin_c_sdk::cppFoundDevice(*device)) ? BITOSCOPE_BUSY : BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_OK;
  }
}

int Driver::run(int argc, char** argv) {
  if (!description_.open) {
    std::fprintf(stderr, "bitoscope driver: %s\n", kNoOpen);
    return 1;
  }
  return bitoscope_run_driver(argc, argv, &driver_);
}

int runDriver(int argc, char** argv, DriverDescription description) {
  Driver driver(std::move(description));
  return driver.run(argc, argv);
}

}
