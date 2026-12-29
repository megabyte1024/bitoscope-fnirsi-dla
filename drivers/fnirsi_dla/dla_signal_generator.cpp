/*
 * SPDX-License-Identifier: MIT
 */

#include "dla_signal_generator.h"

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "fnirsi_protocol.h"
#include "numbers_as_text.h"
#include "request_limit.h"

namespace plugin = bitoscope::plugin;

namespace fnirsi {

namespace {

using bitoscope::display_text::withThousands;

constexpr std::chrono::milliseconds kTimeToPutBack{500};

PwmPort portFor(uint32_t index) { return static_cast<PwmPort>(static_cast<uint8_t>(PwmPort::kP0) + index); }

std::string nameOnDevice(uint32_t port) { return std::format("P{}", port); }

std::string portList(const std::vector<uint32_t>& ports) {
  std::string out;
  for (size_t k = 0; k < ports.size(); ++k) out += std::format("{}{}", k == 0 ? "" : ", ", nameOnDevice(ports[k]));
  return out;
}

enum class Field { enabled, frequency, duty };
constexpr std::string_view kEnabledSuffix = "_enabled";
constexpr std::string_view kFrequencySuffix = "_frequency";
constexpr std::string_view kDutySuffix = "_duty";

std::string propertyId(uint32_t port, std::string_view suffix) {
  return std::format("pwm{}{}", port, suffix);
}

struct Target {
  uint32_t port = 0;
  Field field = Field::enabled;
};

std::optional<Target> targetOf(std::string_view id) {
  for (uint32_t port = 0; port < kSigGenOutputs; ++port) {
    for (const auto& [suffix, field] : {std::pair{kEnabledSuffix, Field::enabled},
                                        std::pair{kFrequencySuffix, Field::frequency},
                                        std::pair{kDutySuffix, Field::duty}}) {
      if (id == propertyId(port, suffix)) return Target{port, field};
    }
  }
  return std::nullopt;
}

}

uint64_t nearestPwmFrequencyHz(uint64_t wanted_hz) {
  constexpr uint64_t kStepsPerSecond = 200'000'000;
  if (wanted_hz == 0) return 0;
  const uint64_t steps = (kStepsPerSecond + wanted_hz / 2) / wanted_hz;
  return (kStepsPerSecond + steps / 2) / steps;
}

DlaSignalGenerator::DlaSignalGenerator(std::shared_ptr<FramedCommandSender> device,
                                       std::shared_ptr<CaptureLock> capture_lock, WaitClock clock)
    : device_(std::move(device)), capture_lock_(std::move(capture_lock)), clock_(std::move(clock)) {}

bitoscope::plugin::SignalGeneratorInfo dlaGeneratorInfo() {
  bitoscope::plugin::SignalGeneratorInfo info;
  info.numChannels = kSigGenOutputs;
  info.supportedWaveforms = {"square"};
  info.minFrequencyMilliHz = 1'000;
  info.maxFrequencyMilliHz = uint64_t{kMaxPwmFrequencyHz} * 1000;
  info.supportsSynchronizedStart = false;
  info.properties = dlaGeneratorProperties();
  return info;
}

std::expected<std::vector<uint32_t>, std::string> DlaSignalGenerator::portsOf(uint32_t channelMask) const {
  if (channelMask == 0 || channelMask >= (1u << kSigGenOutputs)) {
    return std::unexpected("channel_mask must select at least one of 4 PWM ports (bits 0-3) and no others");
  }
  std::vector<uint32_t> ports;
  for (uint32_t i = 0; i < kSigGenOutputs; ++i) {
    if ((channelMask & (1u << i)) != 0) ports.push_back(i);
  }
  return ports;
}

std::expected<std::optional<bitoscope::plugin::SquareWave>, std::string> DlaSignalGenerator::squareOf(
    const bitoscope::plugin::Waveform& waveform) const {
  if (waveform.name.empty() && waveform.params.empty()) return std::optional<bitoscope::plugin::SquareWave>{};
  if (waveform.name != "square") return std::unexpected("only 'square' waveform is supported by this device's PWM outputs");
  auto square = bitoscope::plugin::decodeSquareWave(waveform.params);
  if (!square) return std::unexpected(std::format("malformed SquareWaveParams payload: {}", square.error()));
  if (square->frequencyMilliHz % 1000 != 0) return std::unexpected("frequency must be whole number of Hz");
  const uint64_t hz = square->frequencyMilliHz / 1000;
  if (hz < kMinPwmFrequencyHz || hz > kMaxPwmFrequencyHz) {
    return std::unexpected(
        std::format("frequency must be {} Hz to {} MHz", kMinPwmFrequencyHz, kMaxPwmFrequencyHz / 1'000'000));
  }
  return std::optional<bitoscope::plugin::SquareWave>(*square);
}

std::expected<std::string, std::string> DlaSignalGenerator::configure(uint32_t channelMask,
                                                                        const bitoscope::plugin::Waveform& waveform) {
  const auto idle = capture_lock_->holdIdle();
  if (!idle) return std::unexpected(idle.error());
  auto ports = portsOf(channelMask);
  if (!ports) return std::unexpected(ports.error());
  auto square = squareOf(waveform);
  if (!square) return std::unexpected(square.error());
  if (!square->has_value()) return std::unexpected("CONFIGURE requires waveform/waveform_params");
  for (const uint32_t i : *ports) {
    const Output before = std::exchange(
        outputs_[i], Output{outputs_[i].enabled, (*square)->frequencyMilliHz / 1000, (*square)->dutyPercent});
    if (outputs_[i].enabled && outputs_[i] != before) needs_frame_[i] = true;
  }
  const std::string message = "PWM output(s) configured (not enabled)";
  plugin::log(plugin::LogLevel::info, "{}", message);
  return message;
}

std::expected<std::string, std::string> DlaSignalGenerator::start(uint32_t channelMask,
                                                                    const bitoscope::plugin::Waveform& waveform) {
  const Deadline deadline(kRequestLimit, clock_);
  const auto idle = capture_lock_->holdIdle();
  if (!idle) return std::unexpected(idle.error());
  auto ports = portsOf(channelMask);
  if (!ports) return std::unexpected(ports.error());
  auto square = squareOf(waveform);
  if (!square) return std::unexpected(square.error());

  std::vector<Output> params;
  for (const uint32_t i : *ports) {
    Output output = outputs_[i];
    if (square->has_value()) {
      output.frequency_hz = (*square)->frequencyMilliHz / 1000;
      output.duty_percent = (*square)->dutyPercent;
    }
    output.enabled = true;
    params.push_back(output);
  }

  std::vector<uint32_t> started;
  for (size_t n = 0; n < ports->size(); ++n) {
    const uint32_t i = (*ports)[n];
    const auto outcome = send(i, params[n], deadline.earlierBy(kTimeToPutBack));
    if (!outcome.has_value()) return std::unexpected(rollBackStart(started, i, outcome.error(), deadline));
    started.push_back(i);
    outputs_[i] = params[n];
  }
  const std::string message = std::format("PWM output(s) started{}", realFrequencies(started));
  plugin::log(plugin::LogLevel::info, "{}", message);
  return message;
}

std::expected<std::string, std::string> DlaSignalGenerator::stop(uint32_t channelMask) {
  const Deadline deadline(kRequestLimit, clock_);
  const auto idle = capture_lock_->holdIdle();
  if (!idle) return std::unexpected(idle.error());
  auto ports = portsOf(channelMask);
  if (!ports) return std::unexpected(ports.error());
  std::string failures;
  std::vector<uint32_t> failed_ports;
  for (const uint32_t i : *ports) {
    Output stopped = outputs_[i];
    stopped.enabled = false;
    const auto outcome = send(i, stopped, deadline);
    if (!outcome.has_value()) {
      failed_ports.push_back(i);
      failures += std::format("{}{}: {}", failures.empty() ? "" : "; ", nameOnDevice(i), outcome.error());
    } else {
      outputs_[i].enabled = false;
    }
  }
  if (!failed_ports.empty()) {
    return std::unexpected(std::format(
        "PWM stop failed ({}); {}", failures,
        failed_ports.size() == ports->size() ? "no port was stopped" : "other ports were stopped"));
  }
  const std::string message = "PWM output(s) stopped";
  plugin::log(plugin::LogLevel::info, "{}", message);
  return message;
}

std::string DlaSignalGenerator::rollBackStart(const std::vector<uint32_t>& started, uint32_t failedPort,
                                              const std::string& error, const Deadline& deadline) {
  std::vector<uint32_t> to_stop = started;
  to_stop.push_back(failedPort);
  for (const uint32_t i : to_stop) outputs_[i].enabled = false;
  const PutBack back = putBack(to_stop, deadline);
  std::string message = std::format("PWM start failed on {}: {}; ", nameOnDevice(failedPort), error);
  if (back.failed.empty()) {
    message += std::format("{} stopped again, so nothing was left running", portList(to_stop));
  } else {
    message += std::format("rollback also failed for {} ({}) - those may still be running", portList(back.failed),
                           back.errors);
  }
  return message;
}

std::string DlaSignalGenerator::realFrequencies(const std::vector<uint32_t>& ports) const {
  std::string text;
  if (!device_->generatorTakesNearestPeriod()) return text;
  for (const uint32_t port : ports) {
    const Output& output = outputs_[port];
    const uint64_t real_hz = nearestPwmFrequencyHz(output.frequency_hz);
    if (!output.enabled || real_hz == output.frequency_hz) continue;
    text += std::format("; {} runs at {} Hz, nearest possible to {} Hz", nameOnDevice(port), withThousands(real_hz),
                        withThousands(output.frequency_hz));
  }
  return text;
}

std::expected<void, std::string> DlaSignalGenerator::send(uint32_t port, const Output& output,
                                                          const Deadline& deadline) {
  auto taken =
      output.enabled
          ? device_->sendFramed(FramedCommand::kPwmControl,
                                buildPwmStart(portFor(port), static_cast<uint32_t>(output.frequency_hz),
                                              output.duty_percent),
                                deadline)
          : device_->sendFramed(FramedCommand::kPwmControl, buildPwmStop(portFor(port)), deadline);
  needs_frame_[port] = !taken.has_value();
  return taken;
}

DlaSignalGenerator::PutBack DlaSignalGenerator::putBack(const std::vector<uint32_t>& ports,
                                                         const Deadline& deadline) {
  PutBack back;
  for (const uint32_t i : ports) {
    const auto sent = send(i, outputs_[i], deadline);
    if (sent.has_value()) continue;
    back.failed.push_back(i);
    back.errors += std::format("{}{}", back.errors.empty() ? "" : "; ", sent.error());
  }
  return back;
}

std::vector<bitoscope::plugin::PropertyNode> dlaGeneratorProperties() {
  std::vector<plugin::PropertyNode> groups;
  for (uint32_t port = 0; port < kSigGenOutputs; ++port) {
    const auto property = [&](std::string_view suffix, std::string name, plugin::PropertyType type, plugin::Unit unit,
                              std::string help) {
      constexpr bool kChangeableDuringCapture = false;
      return plugin::PropertyNode{plugin::Property{propertyId(port, suffix), std::move(name), std::move(type), unit,
                                                   kChangeableDuringCapture, std::move(help)}};
    };
    groups.push_back(plugin::PropertyNode{plugin::PropertyGroup{
        nameOnDevice(port),
        {property(kEnabledSuffix, "Output", plugin::BooleanType{false, plugin::BooleanStyle::onOff}, plugin::Unit::none,
                  "Turns output's square wave on or off."),
         property(kFrequencySuffix, "Frequency",
                  plugin::IntegerType{int64_t{kMinPwmFrequencyHz}, int64_t{kMaxPwmFrequencyHz},
                                      int64_t{kDefaultPwmFrequencyHz}},
                  plugin::Unit::hertz, "Requested square wave frequency, in whole hertz; analyzer rounds period to whole 5 ns steps, so actual "
                  "frequency can differ, most above 1 MHz."),
         property(kDutySuffix, "Duty", plugin::IntegerType{int64_t{0}, int64_t{100}, int64_t{kDefaultPwmDutyPercent}},
                  plugin::Unit::percent, "Share of each period output is high, rounded to whole 5 ns steps of period.")}}});
  }
  return groups;
}

std::expected<void, bitoscope::plugin::PropertyRefusal> DlaSignalGenerator::applyProperties(
    std::span<const bitoscope::plugin::PropertyValue> values, [[maybe_unused]] bool capturing) {
  const Deadline deadline(kRequestLimit, clock_);
  const auto idle = capture_lock_->holdIdle();
  if (!idle) {
    return std::unexpected(
        bitoscope::plugin::PropertyRefusal{values.empty() ? std::string() : values.front().id, idle.error()});
  }
  Outputs next = outputs_;
  std::array<std::string, kSigGenOutputs> named{};
  for (const bitoscope::plugin::PropertyValue& value : values) {
    const auto target = targetOf(value.id);
    if (!target) {
      return std::unexpected(bitoscope::plugin::PropertyRefusal{
          value.id, std::format("DLA's signal generator has no property \"{}\"", value.id)});
    }
    Output& output = next[target->port];
    switch (target->field) {
      case Field::enabled:
        output.enabled = value.boolean;
        break;
      case Field::frequency:
        output.frequency_hz = static_cast<uint64_t>(value.integer);
        break;
      case Field::duty:
        output.duty_percent = static_cast<uint32_t>(value.integer);
        break;
    }
    if (named[target->port].empty()) named[target->port] = value.id;
  }

  std::vector<uint32_t> sent;
  for (uint32_t port = 0; port < kSigGenOutputs; ++port) {
    const Output& was = outputs_[port];
    const Output& now = next[port];
    const bool must_send = needs_frame_[port] && !named[port].empty();
    const bool starts = now.enabled && (now != was || must_send);
    const bool stops = !now.enabled && (was.enabled || must_send);
    if (!starts && !stops) continue;
    const auto outcome = send(port, now, deadline.earlierBy(kTimeToPutBack));
    sent.push_back(port);
    if (!outcome.has_value()) {
      const PutBack back = putBack(sent, deadline);
      std::string message = std::format("{} could not be {}: {}; ", nameOnDevice(port), stops ? "stopped" : "started",
                                        outcome.error());
      if (back.failed.empty()) {
        message += std::format("{} put back as before", portList(sent));
      } else {
        message += std::format("putting back also failed for {} ({}) - {} may still be running", portList(back.failed),
                               back.errors, back.failed.size() == 1 ? "it" : "those");
      }
      plugin::log(plugin::LogLevel::warning, "{}", message);
      return std::unexpected(bitoscope::plugin::PropertyRefusal{named[port], message});
    }
  }
  outputs_ = next;
  if (!sent.empty()) {
    plugin::log(plugin::LogLevel::info, "PWM output(s) set: {}{}", portList(sent), realFrequencies(sent));
  }
  return {};
}

}
