/*
 * SPDX-License-Identifier: MIT
 */

#include "soak_plan.h"

#include <bit>
#include <algorithm>
#include <cstdio>
#include <format>
#include <limits>
#include <numeric>

#include "display_text.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"
#include "numbers_as_text.h"

namespace fnirsi::tools {

namespace {

constexpr uint64_t kMaxSeconds = 86'400;
constexpr uint32_t kMinSlots = 2;
constexpr uint64_t kMaxPwmHz = 100'000'000;
constexpr uint32_t kMaxTolerance = 1000;

std::expected<uint64_t, std::string> number(std::string_view option, std::string_view text) {
  constexpr uint64_t kAny = std::numeric_limits<uint64_t>::max();
  return bitoscope::display_text::parseCount(text, option, 0, kAny);
}

std::expected<uint64_t, std::string> numberIn(std::string_view option, std::string_view text, uint64_t lo,
                                              uint64_t hi) {
  auto value = number(option, text);
  if (!value) return value;
  if (*value < lo || *value > hi) {
    return std::unexpected(std::format("{} {}: it must be {} to {}", option, text, lo, hi));
  }
  return value;
}

std::expected<std::array<uint64_t, kRigPorts>, std::string> fourNumbers(std::string_view option, std::string_view text,
                                                                        uint64_t lo, uint64_t hi) {
  std::array<uint64_t, kRigPorts> out{};
  size_t count = 0;
  size_t start = 0;
  while (true) {
    const size_t comma = text.find(',', start);
    const std::string_view item = text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
    if (count == kRigPorts) {
      return std::unexpected(std::format("{} {}: give one value per port P0-P3, four in all", option, text));
    }
    auto value = numberIn(option, item, lo, hi);
    if (!value) return std::unexpected(value.error());
    out[count++] = *value;
    if (comma == std::string_view::npos) break;
    start = comma + 1;
  }
  if (count != kRigPorts) {
    return std::unexpected(std::format("{} {}: give one value per port P0-P3, four in all", option, text));
  }
  return out;
}

std::string rateList() {
  std::string out;
  for (const auto& entry : kRateTable) out += std::format("{}{}", out.empty() ? "" : ", ", entry.hz);
  return out;
}

std::string quoted(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) out += c == '"' ? '\'' : (c == '\n' || c == '\r' ? ' ' : c);
  return std::format("{}\"", out);
}

std::string fixed(double value, int decimals) {
  char text[64];
  std::snprintf(text, sizeof(text), "%.*f", decimals, value);
  return text;
}

double samples(uint64_t num, uint64_t den) { return static_cast<double>(num) / static_cast<double>(den); }

bool contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

std::string named(const SoakOptions& options, const ChannelReport& channel, const Deviation& deviation,
                  const PwmCheckReport& report) {
  std::string text = describe(deviation, channel.shape, report.edge_tolerance, report.run_tolerance);
  const std::string prefix = std::format("channel {}", channel.channel);
  if (text.rfind(prefix, 0) == 0) {
    text = std::format("D{}{}", options.inputOf(channel.channel), text.substr(prefix.size()));
  }
  return text;
}

std::string inputList(uint32_t mask) {
  std::string out;
  for (uint32_t c = 0; c < kMostDlaInputs; ++c) {
    if ((mask >> c) & 1u) out += std::format("{}{}", out.empty() ? "" : ",", c);
  }
  return out;
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> out;
  size_t start = 0;
  while (true) {
    const size_t at = text.find(separator, start);
    out.push_back(text.substr(start, at == std::string_view::npos ? std::string_view::npos : at - start));
    if (at == std::string_view::npos) return out;
    start = at + 1;
  }
}

std::expected<uint32_t, std::string> parseInputs(std::string_view value) {
  const auto bad = [&](const std::string& why) {
    return std::unexpected(std::format("--inputs {}: {} (give inputs 0-{} and ranges a-b, comma-separated, each input "
                                       "once)", value, why, kMostDlaInputs - 1));
  };
  uint32_t mask = 0;
  for (const std::string_view item : split(value, ',')) {
    const size_t dash = item.find('-');
    const auto lo = numberIn("--inputs", item.substr(0, dash), 0, kMostDlaInputs - 1);
    if (!lo) return bad(lo.error());
    auto hi = lo;
    if (dash != std::string_view::npos) {
      hi = numberIn("--inputs", item.substr(dash + 1), 0, kMostDlaInputs - 1);
      if (!hi) return bad(hi.error());
      if (*hi < *lo) return bad(std::format("range {} runs backwards", item));
    }
    for (uint64_t c = *lo; c <= *hi; ++c) {
      if ((mask >> c) & 1u) return bad(std::format("D{} is given twice", c));
      mask |= 1u << c;
    }
  }
  return mask;
}

}

std::expected<SoakOptions, std::string> parseSoakArgs(std::span<const std::string_view> args) {
  SoakOptions o;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string_view arg = args[i];
    if (arg == "--help" || arg == "-h") {
      o.help = true;
      continue;
    }
    if (arg == "--record-all") {
      o.record_all = true;
      continue;
    }
    const bool takes_value = arg == "--rate-hz" || arg == "--channels" || arg == "--seconds" ||
                             arg == "--usb-transfer-kib" || arg == "--ring-mib" || arg == "--pwm-hz" ||
                             arg == "--duty" || arg == "--period" || arg == "--check-threads" ||
                             arg == "--edge-tolerance" || arg == "--run-tolerance" || arg == "--driver" ||
                             arg == "--driver-dir" || arg == "--timeline" || arg == "--inputs";
    if (!takes_value) return std::unexpected(std::format("unknown option '{}'; see --help", arg));
    if (i + 1 >= args.size()) return std::unexpected(std::format("{} needs value", arg));
    const std::string_view value = args[++i];
    if (arg == "--rate-hz") {
      auto rate = number(arg, value);
      if (!rate) return std::unexpected(rate.error());
      if (!rateIndexForHz(*rate)) {
        return std::unexpected(std::format("--rate-hz {}: not DLA rate ({})", value, rateList()));
      }
      o.rate_hz = *rate;
    } else if (arg == "--channels") {
      auto n = number(arg, value);
      if (!n) return std::unexpected(n.error());
      if (*n < 1 || *n > kMostDlaInputs) {
        return std::unexpected(std::format("--channels {}: DLA has 1 to {} channels", value, kMostDlaInputs));
      }
      o.channel_mask = static_cast<uint32_t>((uint64_t{1} << *n) - 1u);
    } else if (arg == "--inputs") {
      auto mask = parseInputs(value);
      if (!mask) return std::unexpected(mask.error());
      o.channel_mask = *mask;
    } else if (arg == "--seconds") {
      auto s = numberIn(arg, value, 1, kMaxSeconds);
      if (!s) return std::unexpected(s.error());
      o.seconds = *s;
    } else if (arg == "--usb-transfer-kib") {
      auto kib = numberIn(arg, value, 1, UINT32_MAX);
      if (!kib) return std::unexpected(kib.error());
      o.usb_transfer_kib = static_cast<uint32_t>(*kib);
    } else if (arg == "--ring-mib") {
      auto mib = number(arg, value);
      if (!mib) return std::unexpected(mib.error());
      if (*mib % kSlotMiB != 0 || *mib / kSlotMiB < kMinSlots || *mib / kSlotMiB > UINT32_MAX) {
        return std::unexpected(std::format("--ring-mib {}: ring is whole {} MiB slots, at least {}", value, kSlotMiB,
                                           kMinSlots));
      }
      o.ring_mib = *mib;
    } else if (arg == "--pwm-hz") {
      auto hz = fourNumbers(arg, value, 1, kMaxPwmHz);
      if (!hz) return std::unexpected(hz.error());
      for (uint32_t p = 0; p < kRigPorts; ++p) o.ports[p].milli_hz = (*hz)[p] * 1000;
    } else if (arg == "--duty") {
      auto duty = fourNumbers(arg, value, 1, 99);
      if (!duty) return std::unexpected(duty.error());
      for (uint32_t p = 0; p < kRigPorts; ++p) o.ports[p].duty_percent = static_cast<uint32_t>((*duty)[p]);
    } else if (arg == "--period") {
      const size_t eq = value.find('=');
      const std::string_view input = value.substr(0, eq == std::string_view::npos ? 0 : eq);
      if (eq == std::string_view::npos || input.size() != 2 || input[0] != 'D' || input[1] < '0' ||
          input[1] >= static_cast<char>('0' + kRigPorts)) {
        return std::unexpected(std::format("--period {}: give Dc=NUM/DEN for input D0-D3 that rig drives", value));
      }
      auto period = parseSamples(value.substr(eq + 1));
      if (!period) return std::unexpected(std::format("--period {}: {}", value, period.error()));
      if (period->first == 0) return std::unexpected(std::format("--period {}: period of zero samples", value));
      o.period[static_cast<size_t>(input[1] - '0')] = *period;
    } else if (arg == "--check-threads") {
      auto t = numberIn(arg, value, 0, kRigPorts);
      if (!t) return std::unexpected(t.error());
      o.check_threads = static_cast<uint32_t>(*t);
    } else if (arg == "--driver") {
      if (value.empty()) return std::unexpected("--driver needs device id, e.g. usb-1-15");
      o.driver_device_id = std::string(value);
    } else if (arg == "--driver-dir") {
      if (value.empty()) return std::unexpected("--driver-dir needs directory");
      o.driver_dir = std::string(value);
    } else if (arg == "--edge-tolerance") {
      auto t = numberIn(arg, value, 0, kMaxTolerance);
      if (!t) return std::unexpected(t.error());
      o.edge_tolerance = static_cast<uint32_t>(*t);
    } else if (arg == "--run-tolerance") {
      auto t = numberIn(arg, value, 0, kMaxTolerance);
      if (!t) return std::unexpected(t.error());
      o.run_tolerance = static_cast<uint32_t>(*t);
    } else {
      o.timeline_file = std::string(value);
    }
  }
  if ((o.channel_mask & ((1u << kRigPorts) - 1u)) == 0) {
    return std::unexpected(std::format("--inputs {}: capture holds none of rig's inputs D0-D3, so nothing can be "
                                       "checked", inputList(o.channel_mask)));
  }
  for (uint32_t c = 0; c < kRigPorts; ++c) {
    if (!o.period[c]) continue;
    if (!o.streamChannelOf(c)) {
      return std::unexpected(std::format("--period D{}: capture (inputs {}) does not hold D{}", c,
                                         inputList(o.channel_mask), c));
    }
  }
  if (o.check_threads > o.checkedChannels()) {
    return std::unexpected(std::format("--check-threads {}: at most one per checked input, {} here", o.check_threads,
                                       o.checkedChannels()));
  }
  return o;
}

std::string soakUsage() {
  return "usage: fnirsi_dla_max_throughput_soak_test [options]\n"
         "Starts fnirsi_dla driver on DLA, streams from it through bulk ring and checks every\n"
         "edge and run of PWM looped back from P0-P3 into D0-D3.\n"
         "  --driver ID           DLA to use, by device id fnirsi_dla lists (e.g. usb-1-15;\n"
         "                        default: sole one connected - several and none named is refused)\n"
         "  --driver-dir DIR      where fnirsi_dla is (default: this build's driver directory, drivers/\n"
         "                        next to bitoscope_cli)\n"
         "  --rate-hz N           sample rate, DLA rate (default 500000000)\n"
         "  --channels N          D0..D(N-1), N = 1 to 16, on DLA-32 Plus to 32 (default 4; DLA pads count\n"
         "                        it cannot stream to 2, 4, 8, 16 or 32 and drops pad channels); D0-D3 are\n"
         "                        checked\n"
         "  --inputs LIST         inputs to capture instead, e.g. 0,2,3,9 or 0-2,5 (any of D0-D15, on DLA-32\n"
         "                        Plus of D0-D31, at least one of D0-D3); stream holds them in input order\n"
         "  --seconds N           how long to stream (default 60)\n"
         "  --usb-transfer-kib N  driver's USB transfer size, set as its usb_transfer_kib property\n"
         "                        (default: automatic, 8, each about 0.1 s of data, at most 1 MiB)\n"
         "  --ring-mib N          bulk ring, whole 4 MiB slots (default 256)\n"
         "  --pwm-hz F0,F1,F2,F3  PWM on P0-P3, whole Hz (default 1300,2100,3700,5300)\n"
         "  --duty D0,D1,D2,D3    their duty, percent (default 25,50,75,40: acceptance runs' set)\n"
         "  --period Dc=NUM/DEN   check Dc against exact period of NUM/DEN samples instead of device's\n"
         "                        PWM clock model (round(200 MHz / f) ticks of 5 ns)\n"
         "  --check-threads N     threads checking channels, 0 = on ring reader's (default 0)\n"
         "  --edge-tolerance N    samples each edge may lie off its prediction (default 1)\n"
         "  --run-tolerance N     samples each run may differ from first run of its level on its input\n"
         "                        (default 2: each run has two edges, and each may sit up to --edge-tolerance\n"
         "                        off its own phase)\n"
         "  --record-all          also print every rig input's runs in segments (tools/run_segments.h)\n"
         "  --timeline FILE       write CSV of every chunk read from ring: wall_us, first_sample_index,\n"
         "                        num_samples, deficit_us (wall_us behind chunk's own sample time) and\n"
         "                        checker's running any_deviation (default: no file written)\n"
         "Exit code: 0 CLEAN, 2 DEVICE_LOSS, 3 HOST_BEHIND, 4 STALL, 5 PHASE_ONLY, 1 ERROR.\n";
}

std::expected<std::vector<CheckedChannel>, std::string> rigChannels(const SoakOptions& options) {
  std::vector<CheckedChannel> out;
  for (uint32_t c = 0; c < kRigPorts; ++c) {
    const auto stream_channel = options.streamChannelOf(c);
    if (!stream_channel) continue;
    const PortSignal& port = options.ports[c];
    const auto shape = options.period[c]
                           ? makePwmShape(options.period[c]->first, options.period[c]->second, port.duty_percent)
                           : dlaPwmShape(options.rate_hz, port.milli_hz, port.duty_percent);
    if (!shape) return std::unexpected(std::format("D{} (P{}): {}", c, c, shape.error()));
    out.push_back(CheckedChannel{*stream_channel, *shape});
  }
  return out;
}

uint32_t SoakOptions::channelCount() const { return static_cast<uint32_t>(std::popcount(channel_mask)); }
uint32_t SoakOptions::inputOf(uint32_t stream_channel) const {
  uint32_t k = 0;
  for (uint32_t c = 0; c < kMostDlaInputs; ++c) {
    if (((channel_mask >> c) & 1u) && k++ == stream_channel) return c;
  }
  return kMostDlaInputs;
}

std::optional<uint32_t> SoakOptions::streamChannelOf(uint32_t input) const {
  if (input >= kMostDlaInputs || ((channel_mask >> input) & 1u) == 0) return std::nullopt;
  return static_cast<uint32_t>(std::popcount(channel_mask & ((1u << input) - 1u)));
}

uint32_t SoakOptions::checkedChannels() const {
  return static_cast<uint32_t>(std::popcount(channel_mask & ((1u << kRigPorts) - 1u)));
}

std::vector<RecordedInput> recordedInputs(const SoakOptions& options) {
  std::vector<RecordedInput> out;
  if (!options.record_all) return out;
  for (uint32_t c = 0; c < kRigPorts; ++c) {
    if (const auto stream_channel = options.streamChannelOf(c)) out.push_back(RecordedInput{c, *stream_channel});
  }
  return out;
}

uint64_t dlaPwmTicks(uint64_t pwm_milli_hz) {
  if (pwm_milli_hz == 0) return 0;
  constexpr uint64_t kClockMilli = kPwmClockHz * 1000;
  if (pwm_milli_hz > kClockMilli * 2) return 0;
  return (2 * kClockMilli + pwm_milli_hz) / (2 * pwm_milli_hz);
}

std::expected<PwmShape, std::string> dlaPwmShape(uint64_t sample_rate_hz, uint64_t pwm_milli_hz,
                                                   uint32_t duty_percent) {
  if (sample_rate_hz == 0) return std::unexpected(std::string("sample rate of 0 Hz"));
  if (pwm_milli_hz == 0) return std::unexpected(std::string("PWM frequency of 0 Hz"));
  const uint64_t ticks = dlaPwmTicks(pwm_milli_hz);
  if (ticks == 0) {
    return std::unexpected(std::format("PWM of {} mHz is under one tick of DLA's {} Hz PWM clock", pwm_milli_hz,
                                       kPwmClockHz));
  }
  const uint64_t g = std::gcd(sample_rate_hz, kPwmClockHz);
  const uint64_t per_tick_num = sample_rate_hz / g;
  const uint64_t per_tick_den = kPwmClockHz / g;
  if (ticks > UINT64_MAX / per_tick_num) {
    return std::unexpected(std::format("PWM period of {} ticks at {} Hz is too large to check exactly", ticks,
                                       sample_rate_hz));
  }
  return makePwmShape(ticks * per_tick_num, per_tick_den, duty_percent);
}

PwmCheckConfig soakCheckConfig(const SoakOptions& options, std::vector<CheckedChannel> checked, uint64_t capture_id) {
  PwmCheckConfig config;
  config.num_channels = options.channelCount();
  config.sample_rate_milli_hz = options.rate_hz * 1000;
  config.capture_id = capture_id;
  config.channels = std::move(checked);
  config.edge_tolerance = options.edge_tolerance;
  config.run_tolerance = options.run_tolerance;
  config.run_reference = RunReference::FirstRun;
  config.workers = options.check_threads;
  return config;
}

std::string toleranceText(const SoakOptions& options) {
  return std::format("edge tolerance {}, run tolerance {} sample(s) of first run of its level", options.edge_tolerance,
                     options.run_tolerance);
}

std::string_view verdictName(SoakVerdict verdict) {
  switch (verdict) {
    case SoakVerdict::Clean: return "CLEAN";
    case SoakVerdict::DeviceLoss: return "DEVICE_LOSS";
    case SoakVerdict::HostBehind: return "HOST_BEHIND";
    case SoakVerdict::Stall: return "STALL";
    case SoakVerdict::PhaseOnly: return "PHASE_ONLY";
    case SoakVerdict::Error: return "ERROR";
  }
  return "ERROR";
}

int verdictExitCode(SoakVerdict verdict) {
  switch (verdict) {
    case SoakVerdict::Clean: return 0;
    case SoakVerdict::DeviceLoss: return 2;
    case SoakVerdict::HostBehind: return 3;
    case SoakVerdict::Stall: return 4;
    case SoakVerdict::PhaseOnly: return 5;
    case SoakVerdict::Error: return 1;
  }
  return 1;
}

std::string ringFailureText(uint64_t at_sample, uint64_t lost_samples, std::string_view stored_reason) {
  return std::format("driver could not deliver from sample {} on ({} samples lost): {}", at_sample, lost_samples,
                     bitoscope::display_text::displayText(stored_reason));
}

SoakClassification classifySoak(const SoakOptions& options, const SoakFacts& f, const PwmCheckReport& report) {
  using V = SoakVerdict;
  if (!f.setup_error.empty()) return {V::Error, std::format("run did not get going: {}", f.setup_error)};
  if (report.stream_error) return {V::DeviceLoss, std::format("stream broke: {}", report.stream_error->message)};
  for (const auto& ch : report.channels) {
    if (ch.run) return {V::DeviceLoss, std::format("wrong data: {}", named(options, ch, *ch.run, report))};
    if (ch.no_edge) return {V::DeviceLoss, std::format("wrong data: {}", named(options, ch, *ch.no_edge, report))};
  }
  if (f.ring_end == RingEnd::Failed) {
    const std::string record = ringFailureText(f.failed_at_sample, f.failed_lost_samples, f.ring_error);
    using bitoscope::bulk_ring::FailureKind;
    if (f.ring_failure_kind == FailureKind::RingFull || f.ring_failure_kind == FailureKind::ConsumerStale) {
      return {V::HostBehind, std::format("{}; ring held up to {} of {} slots", record, f.peak_slots, f.ring_slots)};
    }
    if (contains(f.ring_error, "no USB transfer")) return {V::Stall, std::format("device stopped sending: {}", record)};
    return {V::DeviceLoss, record};
  }
  if (f.ring_end == RingEnd::Invalid) return {V::Error, std::format("bulk ring broke its protocol: {}", f.ring_error)};
  if (f.chunks == 0) return {V::Stall, "no chunk arrived"};
  if (f.stalled) return {V::Stall, std::format("chunks stopped arriving after {} of them", f.chunks)};
  if (f.ring_end == RingEnd::Ended && f.ring_end_before_stop) {
    return {V::Stall, "driver ended stream before tool stopped it"};
  }
  for (const auto& ch : report.channels) {
    if (ch.phase) {
      return {V::PhaseOnly, std::format("every run stayed in its window, but {}; compare measured periods with "
                                        "expected ones before calling it data loss",
                                        named(options, ch, *ch.phase, report))};
    }
  }
  return {V::Clean, "every chunk arrived in order, and every checked edge and run was where PWM put it"};
}

std::string soakSummaryLine(const SoakOptions& options, const SoakFacts& f, const PwmCheckReport& report,
                            const SoakClassification& verdict) {
  const auto ringEnd = [](RingEnd end) {
    switch (end) {
      case RingEnd::Open: return "open";
      case RingEnd::Ended: return "ended";
      case RingEnd::Failed: return "failed";
      case RingEnd::Invalid: return "invalid";
    }
    return "open";
  };
  const bool failed = f.ring_end == RingEnd::Failed;
  std::string line = std::format("SOAK_RESULT verdict={}", verdictName(verdict.verdict));
  line += std::format(" rate_hz={}", options.rate_hz);
  line += std::format(" channels={}", options.channelCount());
  line += std::format(" inputs={}", inputList(options.channel_mask));
  line += std::format(" bits_per_s={}", options.rate_hz * options.channelCount());
  line += std::format(" seconds={}", options.seconds);
  line += std::format(" usb_transfer_kib={}",
                      options.usb_transfer_kib ? std::to_string(*options.usb_transfer_kib) : "default");
  line += std::format(" ring_slots={}", f.ring_slots);
  line += std::format(" bytes={}", f.bytes);
  line += std::format(" chunks={}", f.chunks);
  line += std::format(" wall_s={}", fixed(f.wall_seconds, 3));
  line += std::format(" achieved_mb_s={}",
                      fixed(f.wall_seconds > 0 ? static_cast<double>(f.bytes) / 1e6 / f.wall_seconds : 0.0, 1));
  line += std::format(" signal_s={}",
                      fixed(static_cast<double>(report.samples_per_channel) / static_cast<double>(options.rate_hz), 3));
  line += std::format(" peak_slots={}", f.peak_slots);
  line += std::format(" ring_end={}", ringEnd(f.ring_end));
  line += std::format(" failed_at={}", failed ? std::to_string(f.failed_at_sample) : std::string("-"));
  line += std::format(" failed_lost={}", failed ? std::to_string(f.failed_lost_samples) : std::string("-"));
  line += std::format(" ring_error={}", quoted(f.ring_error));
  line += std::format(" stream_error={}", quoted(report.stream_error ? report.stream_error->message : ""));
  line += std::format(" check_threads={}", options.check_threads);
  line += std::format(" checker_busy_pct={}",
                      fixed(f.wall_seconds > 0 ? 100.0 * f.checker_busy_seconds / f.wall_seconds : 0.0, 1));
  line += std::format(" edge_tolerance={}", options.edge_tolerance);
  line += std::format(" run_tolerance={}", options.run_tolerance);
  for (const auto& ch : report.channels) {
    const std::string d = std::format(" D{}", options.inputOf(ch.channel));
    std::string result = "OK";
    if (const auto first = ch.firstDeviation()) {
      const char* kind = first->kind == DeviationKind::EdgeOffPhase ? "PHASE"
                         : first->kind == DeviationKind::RunLength  ? "RUN"
                                                                    : "NOEDGE";
      result = std::format("{}@{}", kind, first->sample);
    }
    line += std::format("{}={}", d, result);
    line += std::format("{}_edges={}", d, ch.edges);
    line += std::format("{}_period={}", d, fixed(ch.measuredPeriod(), 3));
    line += std::format("{}_expected_period={}", d, fixed(samples(ch.shape.period_num, ch.shape.den), 3));
    line += std::format("{}_high={}", d, fixed(ch.high_runs.mean(), 3));
    line += std::format("{}_expected_high={}", d, fixed(samples(ch.shape.high_num, ch.shape.den), 3));
    line += std::format("{}_low={}", d, fixed(ch.low_runs.mean(), 3));
    line += std::format("{}_expected_low={}", d, fixed(samples(ch.shape.lowNum(), ch.shape.den), 3));
    line += std::format("{}_high_min={}{}_high_max={}", d, ch.high_runs.min, d, ch.high_runs.max);
    line += std::format("{}_low_min={}{}_low_max={}", d, ch.low_runs.min, d, ch.low_runs.max);
    line += std::format("{}_edges_exact={}{}_edges_off1={}", d, ch.edges_exact, d, ch.edges_off_by_one);
    line += std::format("{}_max_phase_error={}", d, ch.max_phase_error);
    line += std::format("{}_last_phase_error={}", d, ch.last_phase_error);
  }
  line += std::format(" why={}", quoted(verdict.why));
  return line;
}

void DeficitStats::update(int64_t deficit_us) {
  if (!seen) {
    seen = true;
    min_us = deficit_us;
    max_us = deficit_us;
  } else {
    if (deficit_us < min_us) min_us = deficit_us;
    if (deficit_us > max_us) max_us = deficit_us;
  }
  last_us = deficit_us;
}

int64_t deficitUs(uint64_t wall_us, uint64_t first_sample_index, uint64_t rate_hz) {
  const uint64_t whole_seconds = first_sample_index / rate_hz;
  const uint64_t remainder = first_sample_index % rate_hz;
  const uint64_t sample_time_us = whole_seconds * 1'000'000ull + (remainder * 1'000'000ull) / rate_hz;
  return static_cast<int64_t>(wall_us) - static_cast<int64_t>(sample_time_us);
}

std::string timelineHeader(const SoakOptions& options) {
  return std::format("# fnirsi_dla soak --timeline: rate_hz={} channels={} "
                     "inputs={}\nwall_us,first_sample_index,num_samples,deficit_us,any_deviation\n", options.rate_hz,
                     options.channelCount(), inputList(options.channel_mask));
}

std::string timelineRow(uint64_t wall_us, uint64_t first_sample_index, uint64_t num_samples, int64_t deficit_us,
                        bool any_deviation) {
  return std::format("{},{},{},{},{}\n", wall_us, first_sample_index, num_samples, deficit_us,
                     any_deviation ? "1" : "0");
}

}
