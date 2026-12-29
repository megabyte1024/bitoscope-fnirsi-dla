/*
 * SPDX-License-Identifier: MIT
 */

#include "dla_analyzer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

#include "channel_padding.h"
#include "chip_temperature.h"
#include "data_rate_limit.h"
#include "numbered_blocks.h"
#include "overflow_advice.h"
#include "request_limit.h"
#include "stream_state.h"
#include "transfer_fill_time.h"

namespace plugin = bitoscope::plugin;

namespace fnirsi {

namespace {

constexpr std::string_view kThresholdId = "threshold";
constexpr std::string_view kPrerollId = "preroll";
constexpr std::string_view kGlitchFilterId = "glitch_filter";
constexpr std::string_view kGlitchWidthId = "glitch_width";
constexpr int64_t kShortestGlitchWidthNs = 2;
constexpr int64_t kLongestGlitchWidthNs = 1000;
constexpr int64_t kDefaultGlitchWidthNs = 8;
constexpr std::string_view kGlitchFilterNeedsFpga =
    "glitch filter needs newer FPGA firmware; update firmware or switch glitch filter off";
constexpr int64_t kThresholdLimitCentivolts = 500;
constexpr int64_t kDefaultThresholdCentivolts = 160;
constexpr int32_t kMillivoltsPerCentivolt = 10;
constexpr const char* kDeviceName = "DLA";
constexpr uint64_t kWchCleanBitsPerSecond = 1'600'000'000;

std::string inputName(uint32_t input) { return std::format("{}.{}", input / 4 + 1, input % 4 + 1); }

std::string inputFilterId(uint32_t input) { return std::format("{}_{}", kGlitchFilterId, input); }

std::expected<void, std::string> writeGlitchRegister(SampleStreamDevice& device, uint16_t reg, uint16_t value,
                                                     const Deadline& deadline) {
  if (const auto written = device.writeFpgaRegister(reg, value, deadline); !written) {
    return std::unexpected(std::format("glitch filter not set: {}", written.error()));
  }
  return {};
}

std::expected<void, std::string> checkGlitchRegister(SampleStreamDevice& device, uint16_t reg, uint16_t value,
                                                     const Deadline& deadline) {
  const auto in_fpga = device.readFpgaRegister(reg, deadline);
  if (!in_fpga) return std::unexpected("glitch filter not set: analyzer did not answer register read");
  if (*in_fpga != value) return std::unexpected(std::string(kGlitchFilterNeedsFpga));
  return {};
}

struct RegisterSetting {
  uint16_t reg = 0;
  uint16_t value = 0;
};

std::vector<RegisterSetting> glitchFilterSettings(uint16_t width_ns, uint32_t unfiltered_inputs, uint32_t inputs) {
  std::vector<RegisterSetting> settings{{kUnfilteredInputsRegister, static_cast<uint16_t>(unfiltered_inputs)}};
  if (inputs > 16) settings.push_back({kUnfilteredInputs17To32Register, static_cast<uint16_t>(unfiltered_inputs >> 16)});
  settings.push_back({kGlitchWidthRegister, width_ns});
  return settings;
}

std::expected<void, std::string> setGlitchFilter(SampleStreamDevice& device, uint16_t width_ns,
                                                 uint32_t unfiltered_inputs, uint32_t inputs,
                                                 const Deadline& deadline) {
  if (!device.numberedBlocks()) {
    if (width_ns == 0) return {};
    return std::unexpected(std::string(kGlitchFilterNeedsFpga));
  }
  if (width_ns == 0) return writeGlitchRegister(device, kGlitchWidthRegister, 0, deadline);
  const std::vector<RegisterSetting> settings = glitchFilterSettings(width_ns, unfiltered_inputs, inputs);
  for (const auto& [reg, value] : settings) {
    if (const auto written = writeGlitchRegister(device, reg, value, deadline); !written) return written;
  }
  for (const auto& [reg, value] : settings) {
    if (const auto checked = checkGlitchRegister(device, reg, value, deadline); !checked) return checked;
  }
  return {};
}

std::string whyNotReady(const std::string& last_reason, const Deadline& deadline) {
  constexpr auto kSecondsToGetReady = std::chrono::duration_cast<std::chrono::seconds>(kTimeToGetReady);
  static_assert(kSecondsToGetReady == kTimeToGetReady);
  static_assert(kTimeAfterWaits >= Deadline::kShortestExchange);
  if (deadline.left() > kTimeAfterWaits) return last_reason;
  static_assert(kWchReplugAdvice.starts_with(kReplugAdvice));
  const bool says_replug = last_reason.contains(kReplugAdvice);
  return std::format("analyzer was not ready within {} s ({}){}", kSecondsToGetReady.count(), last_reason,
                     says_replug ? "" : ": start again");
}

}

uint64_t prerollSamples(uint32_t preroll_ms, uint64_t hz) { return (uint64_t{preroll_ms} * hz + 999) / 1000; }

DlaAnalyzer::DlaAnalyzer(const DlaModel& model, std::shared_ptr<SampleStreamDevice> device, DlaUsbDriver usb_driver,
                         std::shared_ptr<CaptureLock> capture_lock, WaitClock clock)
    : model_(model),
      device_(std::move(device)),
      usb_driver_(usb_driver),
      capture_lock_(std::move(capture_lock)),
      clock_(std::move(clock)) {
  applied_threshold_.isNow(device_->appliedThresholdMillivolts(), AppliedThreshold::Clock::now());
}

namespace {

std::vector<bitoscope::plugin::PropertyNode> dlaAnalyzerProperties(uint32_t inputs) {
  const auto property = [](std::string_view id, std::string name, plugin::PropertyType type, plugin::Unit unit,
                           std::string help) {
    constexpr bool kChangeableDuringCapture = false;
    return plugin::PropertyNode{
        plugin::Property{std::string(id), std::move(name), std::move(type), unit, kChangeableDuringCapture,
                         std::move(help)}};
  };
  plugin::PropertyGroup filtered_inputs{"Filtered inputs", {}};
  for (uint32_t input = 0; input < inputs; ++input) {
    filtered_inputs.nodes.push_back(property(
        inputFilterId(input), inputName(input), plugin::BooleanType{true, plugin::BooleanStyle::onOff},
        plugin::Unit::none,
        "Glitch filter acts on this input when it is on. Input left out keeps its glitches and stays aligned in "
        "time with other inputs."));
  }
  return {
      plugin::PropertyNode{plugin::PropertyGroup{
          "Input",
          {property(kThresholdId, "Threshold",
                    plugin::DecimalType{2, -kThresholdLimitCentivolts, kThresholdLimitCentivolts,
                                        kDefaultThresholdCentivolts},
                    plugin::Unit::volt, "Input voltage above which sample reads as high."),
           property(kGlitchFilterId, "Glitch filter", plugin::BooleanType{false, plugin::BooleanStyle::onOff},
                    plugin::Unit::none, "Drops pulses shorter than width below, on all inputs. Works at every sample rate."),
           property(kGlitchWidthId, "Shortest pulse kept",
                    plugin::DecimalType{9, kShortestGlitchWidthNs, kLongestGlitchWidthNs, kDefaultGlitchWidthNs},
                    plugin::Unit::second,
                    "Used when glitch filter is on. Shorter pulses do not show; edges come later by this time."),
           plugin::PropertyNode{std::move(filtered_inputs)}}}},
      plugin::PropertyNode{plugin::PropertyGroup{
          "Diagnostics",
          {property(kPrerollId, "Pre-roll",
                    plugin::DecimalType{3, 0, int64_t{kMaxPrerollMs}, int64_t{kDefaultPrerollMs}}, plugin::Unit::second,
                    "Time dropped at start of streaming capture, so changed threshold settles.")}}},
  };
}

}

bitoscope::plugin::LogicAnalyzerInfo dlaAnalyzerInfo(const DlaModel& model, DlaUsbLink link) {
  bitoscope::plugin::LogicAnalyzerInfo info;
  info.numChannels = model.inputs;
  for (const auto& entry : kRateTable) info.sampleRatesMilliHz.push_back(entry.hz * 1000);
  info.properties = dlaAnalyzerProperties(model.inputs);
  bitoscope::plugin::addUsbStreamProperties(info.properties);
  for (uint32_t n = 1; n <= model.inputs; ++n) {
    info.rateCeilingsMilliHz.push_back(rateCeilingHz(n, model.inputs, link).value_or(0) * 1000);
  }
  info.rateCeilingReason = rateCeilingReason(model.inputs, link);
  constexpr const char* kRed = "color-3";
  constexpr const char* kYellow = "color-5";
  constexpr const char* kGreen = "color-6";
  constexpr const char* kBlue = "color-7";
  static constexpr std::array<const char*, 4> kWireColors{kRed, kYellow, kBlue, kGreen};
  for (uint32_t c = 0; c < model.inputs; ++c) {
    info.channelPresets.push_back({c, inputName(c), kWireColors[c % 4]});
  }
  return info;
}

std::expected<void, std::string> DlaAnalyzer::prepare(const bitoscope::plugin::Capture& capture,
                                                      bitoscope::plugin::Sink& sink) {
  const Deadline deadline(kRequestLimit, clock_);
  if (replug_needed_) return std::unexpected(std::format("last capture failed; {}", kWchReplugAdvice));
  if (const auto refusal = device_->fpgaRefusal()) return std::unexpected(*refusal);
  const auto glitch_width_ns =
      static_cast<uint16_t>(capture.boolean(kGlitchFilterId) ? capture.integer(kGlitchWidthId) : 0);
  uint32_t unfiltered_inputs = 0;
  std::string unfiltered_names;
  for (uint32_t input = 0; input < model_.inputs; ++input) {
    if (capture.boolean(inputFilterId(input))) continue;
    unfiltered_inputs |= 1u << input;
    unfiltered_names += std::format("{}{}", unfiltered_names.empty() ? " except inputs " : ", ", inputName(input));
  }
  const auto readyWithGlitchFilterSet = [&]() -> std::expected<std::optional<int32_t>, std::string> {
    const auto applied = device_->appliedThresholdWhenReady(deadline);
    if (!applied) return applied;
    return setGlitchFilter(*device_, glitch_width_ns, unfiltered_inputs, model_.inputs, deadline).transform([&] {
      return *applied;
    });
  };
  auto applied = readyWithGlitchFilterSet();
  if (!applied) {
    const auto came_back = device_->cameBackToUsb(deadline);
    if (!came_back) {
      applied = std::unexpected(came_back.error());
    } else if (*came_back) {
      applied = readyWithGlitchFilterSet();
    }
  }
  if (!applied) return std::unexpected(whyNotReady(applied.error(), deadline));
  const uint64_t hz = capture.sampleRateMilliHz / 1000;

  const int32_t threshold_millivolts =
      static_cast<int32_t>(capture.integer(kThresholdId)) * kMillivoltsPerCentivolt;
  const uint32_t preroll_ms = static_cast<uint32_t>(capture.integer(kPrerollId));
  const auto transfer_kib = static_cast<uint32_t>(capture.integer(BITOSCOPE_USB_TRANSFER_KIB_PROPERTY));

  const uint32_t depth = capture.buffered ? static_cast<uint32_t>(std::min<uint64_t>(capture.sampleLimit, 0xFFFFFFFFu)) : 0;
  if (capture.buffered && depth == 0) return std::unexpected("buffered mode requires nonzero sample_limit");

  const auto recorded = recordedChannelMask(capture.channelMask, model_.inputs);
  if (!recorded) return std::unexpected(recorded.error());
  const auto user_channels = static_cast<uint32_t>(std::popcount(capture.channelMask));
  const auto device_channels = static_cast<uint32_t>(std::popcount(*recorded));
  const DlaUsbLink link = device_->usbLink();
  if (hz * device_channels > maxDataRateBitsPerSecond(link)) {
    return std::unexpected(std::format("sample rate is too high: {}", rateCeilingReason(model_.inputs, link)));
  }
  numbered_ = device_->numberedBlocks();
  device_channels_ = device_channels;
  if (auto fills = checkTransferFillTime(transfer_kib, hz, device_channels); !fills) return std::unexpected(fills.error());

  auto param_setting = buildParameterSetting(hz, threshold_millivolts, depth);
  if (!param_setting.has_value()) return std::unexpected(param_setting.error());
  parameter_setting_ = *param_setting;
  recorded_mask_ = *recorded;
  if (!sink.setDeviceBytes({bitoscope::plugin::Layout::channelMajor, *recorded, 0})) {
    return std::unexpected("SDK refused DLA's device bytes");
  }

  if (const uint64_t bits_per_second = hz * device_channels;
      usb_driver_ == DlaUsbDriver::wch && bits_per_second > kWchCleanBitsPerSecond) {
    const uint64_t tenths = bits_per_second / 100'000'000;
    plugin::log(plugin::LogLevel::warning, "{}.{} Gbit/s on WCH driver is above 1.6 Gbit/s it kept clean in tests: "
                "capture fails if delivery falls behind (nothing broken is saved); WinUSB carries 2 Gbit/s",
                tenths / 10, tenths % 10);
  }

  stream_ = bitoscope::plugin::UsbStream{};
  stream_.started = [this] { return startDevice(); };
  stream_.stop = [this] { return stopDevice(); };
  stream_.drain = true;
  const auto now = AppliedThreshold::Clock::now();
  applied_threshold_.isNow(*applied, now);
  const bool threshold_settled =
      applied_threshold_.hasSettledAt(threshold_millivolts, std::chrono::milliseconds(preroll_ms), now);
  const uint32_t dropped_ms = threshold_settled ? 0 : preroll_ms;
  starting_threshold_millivolts_ = threshold_millivolts;
  stream_.prerollSamples = capture.buffered || numbered_ ? 0 : prerollSamples(dropped_ms, hz);
  constexpr uint64_t kSamplesPerRound = 8;
  block_skip_bytes_ = numbered_ && !capture.buffered
                            ? (prerollSamples(dropped_ms, hz) + kSamplesPerRound - 1) / kSamplesPerRound *
                                  device_channels
                            : 0;
  stream_.waitForRoom = numbered_;
  stream_.lagLimitBytes = numbered_ ? 0 : kDeliveryLagLimitBytes;
  stream_.deviceName = kDeviceName;
  const std::string wider = device_channels != user_channels ? std::format("recorded as {}, ", device_channels) : "";
  const std::string mode = capture.buffered ? std::format("buffered, depth={}", depth)
                                            : std::format("streaming, pre-roll {} ms", dropped_ms);
  started_line_ = std::format("capture started: {} Hz, {} channel(s), {}{}", hz, user_channels, wider, mode);
  if (glitch_width_ns != 0) {
    started_line_ += std::format(", glitch filter {} ns{}", glitch_width_ns, unfiltered_names);
  }
  return {};
}

std::expected<void, std::string> DlaAnalyzer::startDevice() {
  commands_answered_ = false;
  stop_answered_ = false;
  const auto sent = sendStart();
  applied_threshold_.isNow(starting_threshold_millivolts_, AppliedThreshold::Clock::now());
  if (!sent) return sent;
  commands_answered_ = true;
  plugin::log(plugin::LogLevel::info, "{}", started_line_);
  return {};
}

std::expected<void, std::string> DlaAnalyzer::sendStart() {
  if (auto r = device_->sendFramed(FramedCommand::kParameterSetting, parameter_setting_, Deadline::none());
      !r.has_value()) {
    return std::unexpected(std::format("ParameterSetting failed: {}", r.error()));
  }
  const auto simple_trigger = buildSimpleTrigger(recorded_mask_, device_->keptBlocks());
  if (auto r = device_->sendFramed(FramedCommand::kSimpleTrigger, simple_trigger, Deadline::none()); !r.has_value()) {
    return std::unexpected(std::format("SimpleTrigger failed: {}", r.error()));
  }
  return {};
}

std::expected<void, std::string> DlaAnalyzer::stopDevice() {
  if (auto r = device_->stopStream(); !r.has_value()) {
    return std::unexpected(std::format("Stop command failed: {}", r.error()));
  }
  stop_answered_ = true;
  return {};
}

std::expected<void, std::string> DlaAnalyzer::capture(const bitoscope::plugin::Capture&,
                                                      bitoscope::plugin::Sink& sink) {
  const CaptureLock::Capturing generator_locked(*capture_lock_);
  auto blocks = BlockPayload::create(block_skip_bytes_, kBlockChunkBlocks * kBlockPayloadBytes);
  if (!blocks) return std::unexpected(blocks.error());
  std::atomic<bool> overflow_cause_given{false};
  device_->setOverflowCause([&](const OverflowFacts& facts) {
    overflow_cause_given = true;
    return overflowAdvice(facts);
  });
  if (numbered_) {
    const PayloadWrite write = [&sink, channels = device_channels_](std::span<const uint8_t> payload) {
      return sink.write(payload, payload.size() / channels * 8);
    };
    stream_.deliver = [&blocks, &write](std::span<const uint8_t> bytes) -> std::expected<bool, std::string> {
      return blocks->feed(bytes, write);
    };
    device_->streamSamples(sink, stream_);
    stream_.deliver = nullptr;
  } else {
    device_->streamSamples(sink, stream_);
  }
  if (usb_driver_ == DlaUsbDriver::wch && sink.failed() && !numbered_) {
    replug_needed_ = true;
    plugin::log(plugin::LogLevel::error, "capture failed; {}", kWchReplugAdvice);
  }
  device_->setOverflowCause({});
  const auto fill = sink.ringFill();
  if (sink.failed() && device_->lastStreamFault() == kFaultSampleBufferOverflow) {
    if (!overflow_cause_given) {
      plugin::log(plugin::LogLevel::error, "{}", overflowAdvice(device_->lastOverflowFacts()));
    }
  } else if (sink.failed() && device_->lastStreamFault() == 0 && !device_->lastStreamLeftUsb() && commands_answered_ &&
             stop_answered_ && fill && fill->highWaterSlots == 0) {
    plugin::log(plugin::LogLevel::error, "analyzer answers but sends no samples: start again; if it still sends none, "
                "unplug and replug it; if that does not help, its FPGA image may be damaged: update firmware");
  }
  if (device_->readFpgaRegister(kAdcAddressRegister, Deadline::none()) == kAdcDieTemperature) {
    const ChipTemperatureCheck temperature =
        checkChipTemperature([this] { return device_->readFpgaRegister(kAdcValueRegister, Deadline::none()); });
    if (temperature.warning) plugin::log(plugin::LogLevel::warning, "{}", *temperature.warning);
    if (temperature.unreadable) {
      plugin::log(plugin::LogLevel::info, "{}", kChipTemperatureUnreadable);
    }
  }
  plugin::log(plugin::LogLevel::info, "capture stopped");
  return {};
}

}
