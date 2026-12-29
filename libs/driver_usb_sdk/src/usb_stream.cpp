/*
 * SPDX-License-Identifier: MIT
 */

#include "usb_stream.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <exception>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "block_keeper.h"
#include "data_gap_watch.h"
#include "delivery_lag.h"
#include "numbers_as_text.h"
#include "saturating_math.h"
#include "sink_facts.h"
#include "usb_device_api.h"
#include "usb_stream_properties.h"

namespace bitoscope::plugin_c_sdk {

using display_text::withThousands;
using plugin::LogLevel;

namespace {

constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
constexpr size_t kRecentStatuses = 8;
constexpr std::string_view kCompletedName = "LIBUSB_TRANSFER_COMPLETED";

uint64_t ceilDiv(uint64_t a, uint64_t b) { return a / b + (a % b != 0 ? 1 : 0); }

std::string hexByte(uint8_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  return std::format("0x{}{}", kDigits[value >> 4], kDigits[value & 0xF]);
}

std::string sizeText(uint64_t bytes) {
  if (bytes >= 1024 * 1024) return std::format("{} MiB", withThousands(bytes >> 20));
  if (bytes >= 1024) return std::format("{} KiB", withThousands(bytes >> 10));
  return std::format("{} bytes", withThousands(bytes));
}

std::string deviceNameOr(const char* deviceName) {
  return deviceName != nullptr && deviceName[0] != '\0' ? deviceName : "USB device";
}

struct Settings {
  uint8_t endpoint = 0;
  uint32_t transfers = 0;
  bool automaticTransfers = false;
  uint32_t transferBytes = 0;
  uint64_t unitBytes = 0;
  uint64_t unitSamples = 0;
  uint64_t outUnitBytes = 0;
  uint64_t unitsPerChunk = 0;
  uint64_t prerollBytes = 0;
  bool drain = false;
  bool rawIo = false;
  bool waitForRoom = false;
  bool stopWhileReading = false;
  std::optional<uint64_t> silenceLimitMs;
  uint64_t lagLimitBytes = 0;
  uint64_t wantedBytes = kMax;
  uint64_t bytesPerSecond = 0;
  bitoscope_usb_started_fn started = nullptr;
  const DeviceByteCompactor* compactor = nullptr;
  bitoscope_usb_stalled_fn stalled = nullptr;
  bitoscope_usb_deliver_fn deliver = nullptr;
  void* user = nullptr;
  std::string deviceName;
  struct Resend {
    uint32_t blockBytes = 0;
    uint64_t memoryBytes = 0;
    bitoscope_usb_block_check_fn check = nullptr;
    bitoscope_usb_resume_fn resume = nullptr;
    bitoscope_usb_keep_sent_fn keepSent = nullptr;
    bitoscope_usb_reopen_fn reopen = nullptr;
    bitoscope_usb_mended_fn mended = nullptr;
    std::vector<uint8_t> clearEndpoints;
  };
  std::optional<Resend> resend;
};

std::expected<std::optional<Settings::Resend>, std::string> resendFor(const bitoscope_usb_stream& stream) {
  if (stream.resend == nullptr) return std::nullopt;
  const bitoscope_usb_resend& r = *stream.resend;
  if (stream.deliver == nullptr) {
    return std::unexpected(std::string("resend delivers whole checked blocks: deliver is required"));
  }
  if (r.block_bytes == 0) return std::unexpected(std::string("resend: block_bytes is 0"));
  if (r.memory_bytes < r.block_bytes) {
    return std::unexpected(
        std::format("resend: memory_bytes {} holds no block of {} bytes", withThousands(r.memory_bytes),
                    withThousands(r.block_bytes)));
  }
  if (r.check == nullptr || r.resume == nullptr || r.keep_sent == nullptr) {
    return std::unexpected(std::string("resend: check, resume and keep_sent are required"));
  }
  Settings::Resend out;
  out.blockBytes = r.block_bytes;
  out.memoryBytes = r.memory_bytes;
  out.check = r.check;
  out.resume = r.resume;
  out.keepSent = r.keep_sent;
  out.reopen = r.reopen;
  out.mended = r.mended;
  if (r.num_clear_endpoints != 0 && r.clear_endpoints != nullptr) {
    out.clearEndpoints.assign(r.clear_endpoints, r.clear_endpoints + r.num_clear_endpoints);
  }
  return out;
}

std::expected<Settings, std::string> settingsFor(const SinkStreamFacts& facts, const bitoscope_usb_stream& stream) {
  if ((stream.endpoint & 0x80) == 0) {
    return std::unexpected(std::format("endpoint {} is OUT endpoint: samples arrive on IN endpoint (0x80 set)",
                                       hexByte(stream.endpoint)));
  }
  if (stream.deliver != nullptr && (stream.preroll_samples != 0 || stream.lag_limit_bytes != 0)) {
    return std::unexpected(
        std::string("deliver takes every byte as it comes: preroll_samples and lag_limit_bytes stay 0"));
  }
  Settings s;
  s.endpoint = stream.endpoint;
  s.unitBytes = facts.unitBytes;
  s.unitSamples = facts.unitSamples;
  s.compactor = facts.compactor;
  s.outUnitBytes = s.compactor != nullptr ? s.compactor->capturedUnitBytes() : s.unitBytes;
  s.unitsPerChunk = facts.chunkSamples / s.unitSamples;
  if (s.unitsPerChunk == 0) {
    return std::unexpected(
        std::format("ring slot holds {} samples, fewer than one unit of {}", withThousands(facts.chunkSamples),
                    withThousands(s.unitSamples)));
  }
  const uint64_t prerollUnits = ceilDiv(stream.preroll_samples, s.unitSamples);
  if (prerollUnits > kMax / s.unitBytes) {
    return std::unexpected(std::format("preroll_samples {} is too many", withThousands(stream.preroll_samples)));
  }
  s.prerollBytes = prerollUnits * s.unitBytes;
  s.bytesPerSecond = streamBytesPerSecond(facts.rateMilliHz, s.unitBytes, s.unitSamples);
  uint32_t transfers = 0;
  uint64_t transferBytes = 0;
  if (const auto choice = usbStreamChoice(facts.properties)) {
    transfers = choice->transfers;
    transferBytes = uint64_t{choice->transferKib} * kUsbTransferGranuleBytes;
  }
  if (transfers != 0 && (transfers < kMinUsbTransfers || transfers > kMaxUsbTransfers)) {
    return std::unexpected(std::format("transfers {}: {} to {} can be in flight", transfers, kMinUsbTransfers,
                                       kMaxUsbTransfers));
  }
  s.automaticTransfers = transfers == 0;
  s.transfers = transfers != 0 ? transfers : kDefaultUsbTransfers;
  if (transferBytes != 0) {
    s.transferBytes = static_cast<uint32_t>(transferBytes);
  } else {
    s.transferBytes = defaultTransferBytes(facts.rateMilliHz, s.unitBytes, s.unitSamples);
    if (transfers == 0) {
      const uint64_t inFlightMs = stream.resend != nullptr ? kResendInFlightMs : kDefaultInFlightMs;
      s.transfers = defaultTransferCount(s.bytesPerSecond, s.transferBytes, inFlightMs);
    }
  }
  if (facts.buffered || facts.silenceLimitMs == BITOSCOPE_NO_SILENCE_LIMIT) {
    s.silenceLimitMs.reset();
  } else if (facts.silenceLimitMs != 0) {
    s.silenceLimitMs = facts.silenceLimitMs;
  } else {
    s.silenceLimitMs = defaultSilenceLimitMs(s.transferBytes, facts.rateMilliHz, s.unitBytes, s.unitSamples);
  }
  s.lagLimitBytes = facts.buffered ? 0 : stream.lag_limit_bytes;
  if (facts.samplesToLimit) {
    const uint64_t bytes = saturatingMul(ceilDiv(*facts.samplesToLimit, s.unitSamples), s.unitBytes);
    s.wantedBytes = s.prerollBytes + (std::min)(bytes, kMax - s.prerollBytes);
  }
  s.drain = stream.drain != 0;
  s.rawIo = stream.raw_io != 0;
  s.waitForRoom = stream.wait_for_room != 0;
  s.stopWhileReading = stream.stop_while_reading != 0;
  s.started = stream.started;
  s.stalled = stream.stalled;
  s.deliver = stream.deliver;
  s.user = stream.user;
  s.deviceName = deviceNameOr(stream.device_name);
  auto resend = resendFor(stream);
  if (!resend) return std::unexpected(resend.error());
  s.resend = std::move(*resend);
  if (stream.device == nullptr) return std::unexpected(std::string("bitoscope_stream_usb(): no USB device"));
  return s;
}

class DeviceStop {
 public:
  explicit DeviceStop(const bitoscope_usb_stream& stream) : stream_(stream) {}

  void call() const {
    if (stream_.stop == nullptr) return;
    std::string why;
    try {
      if (stream_.stop(stream_.user) == BITOSCOPE_OK) return;
    } catch (const std::exception& e) {
      why = std::format(": stop threw: {}", e.what());
    } catch (...) {
      why = ": stop threw";
    }
    plugin::log(LogLevel::warning, "{} stop failed{}", deviceNameOr(stream_.device_name), why);
  }

  void callOnceAtEnd() {
    if (!std::exchange(calledAtEnd_, true)) call();
  }

 private:
  const bitoscope_usb_stream& stream_;
  bool calledAtEnd_ = false;
};

class RecentStatuses {
 public:
  void remember(std::string_view name) {
    names_[count_ % names_.size()].assign(name);
    ++count_;
  }

  std::string text() const {
    if (count_ == 0) return "none";
    const size_t held = (std::min)(count_, names_.size());
    std::string out;
    std::string_view runName;
    size_t run = 0;
    const auto flush = [&] {
      if (run == 0) return;
      if (!out.empty()) out += ", ";
      out += std::format("{} x{}", runName, run);
    };
    for (size_t k = count_ - held; k < count_; ++k) {
      const std::string_view name = names_[k % names_.size()];
      if (run > 0 && name == runName) {
        ++run;
        continue;
      }
      flush();
      runName = name;
      run = 1;
    }
    flush();
    return out;
  }

 private:
  std::array<std::string, kRecentStatuses> names_;
  size_t count_ = 0;
};

class UsbStreamRun {
 public:
  UsbStreamRun(bitoscope_sink* sink, const Settings& settings, DeviceStop& stop, UsbStreamTransports& transports,
               std::unique_ptr<UsbStreamTransport> transport)
      : sink_(sink),
        s_(settings),
        stop_(stop),
        transports_(transports),
        t_(std::move(transport)),
        prerollLeft_(settings.prerollBytes),
        lag_(settings.bytesPerSecond, settings.lagLimitBytes, settings.wantedBytes) {
    if (!s_.resend) return;
    keeper_.emplace(s_.resend->blockBytes, [this](std::span<const uint8_t> block, uint64_t number) {
      return s_.resend->check(s_.user, block.data(), number) == BITOSCOPE_OK;
    });
    keepEmit_ = [this](std::span<const uint8_t> blocks) {
      deliver(blocks);
      return end_ == End::none;
    };
  }

  int run() {
    try {
      stream();
    } catch (...) {
      stopWhileReading();
      throw;
    }
    stopWhileReading();
    cancelAndWait();
    switch (end_) {
      case End::done:
        return BITOSCOPE_OK;
      case End::gone:
        return BITOSCOPE_DEVICE_GONE;
      case End::none:
      case End::failed:
        break;
    }
    return BITOSCOPE_ERROR;
  }

 private:
  enum class End { none, done, failed, gone };

  struct Slot {
    bool inFlight = false;
    bool done = false;
    TransferStatus status = TransferStatus::completed;
    uint64_t bytes = 0;
  };

  void stream() {
    if (s_.resend) agreeOnKeptBytes();
    if (end_ == End::none && s_.drain) drain();
    if (end_ == End::none) startTransfers();
    lag_.nothingArrivedUntil(t_->nowMs());
    if (end_ == End::none && s_.started != nullptr && s_.started(s_.user) != BITOSCOPE_OK) {
      fail(std::format("{} start failed", s_.deviceName));
    }
    lastActivityMs_ = t_->nowMs();
    lastLoopMs_ = lastActivityMs_;
    lastDataMs_ = lastActivityMs_;
    if (s_.resend) gaps_.emplace(lastActivityMs_, dataGapReportOverMs(s_.transferBytes, s_.bytesPerSecond), t_->threadCpu());
    while (end_ == End::none) {
      if (bitoscope_stopping(sink_) != 0) {
        end_ = End::done;
        break;
      }
      done_.clear();
      const uint64_t waitFromMs = t_->nowMs();
      t_->waitForCompletions(kStreamPollMs, done_);
      if (lag_.isChecked()) takeAllCompleted();
      const uint64_t now = t_->nowMs();
      if (gaps_) gaps_->waited(now - waitFromMs);
      if (now > lastLoopMs_ + kLoopPausedMs) lastActivityMs_ += now - lastLoopMs_;
      lastLoopMs_ = now;
      for (const TransferDone& d : done_) markDone(d, now);
      if (gaps_) reportDataGaps(now);
      if (lag_.isChecked()) checkLag(now);
      processInOrder();
      if (end_ == End::none) checkStall(now);
    }
  }

  std::string place() const {
    if (s_.deliver != nullptr) return std::format("byte {} of USB stream", withThousands(deliveredBytes_));
    return std::format("sample {}", withThousands(delivered_));
  }

  std::string deliveredText() const {
    if (s_.deliver != nullptr) return std::format("{} bytes", withThousands(deliveredBytes_));
    return std::format("{} samples", withThousands(delivered_));
  }

  std::string afterDelivered() const {
    return std::format(", after {} were delivered - capture fails at {}", deliveredText(), place());
  }

  void fail(const std::string& reason) {
    bitoscope_fail_capture(sink_, reason.c_str());
    end_ = End::failed;
  }

  void gone(std::string_view usbName) {
    const std::string reason = std::format("{} was disconnected (USB: {})", s_.deviceName, usbName);
    plugin::log(LogLevel::error, "{}{}", reason, afterDelivered());
    bitoscope_device_gone(sink_, reason.c_str());
    end_ = End::gone;
  }

  void goneBeforeStart(std::string_view usbName) {
    if (!s_.resend || s_.resend->reopen == nullptr) {
      gone(usbName);
      return;
    }
    fail(std::format("{} left USB before capture started (USB: {})", s_.deviceName, usbName));
  }

  void drain() {
    std::vector<uint8_t> scratch(kDrainReadBytes);
    uint32_t fullReadsInARow = 0;
    uint64_t thrownAway = 0;
    stop_.call();
    const uint64_t startMs = t_->nowMs();
    for (;;) {
      const auto read = t_->readNow(scratch, kDrainReadTimeoutMs);
      if (!read) {
        if (read.error().noDevice) {
          goneBeforeStart(read.error().name);
          return;
        }
        plugin::log(LogLevel::warning, "bulk IN drain ended with {} after {} bytes thrown away", read.error().name,
                    withThousands(thrownAway));
        return;
      }
      if (*read == 0) return;
      thrownAway += *read;
      const uint64_t elapsedMs = t_->nowMs() - startMs;
      if (elapsedMs >= kDrainLimitMs) {
        plugin::log(LogLevel::error, "stale data from earlier run could not be cleared: {} still sending after {} ms, "
                    "{} bytes thrown away; capture fails at sample 0", s_.deviceName, withThousands(elapsedMs),
                    withThousands(thrownAway));
        fail(std::format("stale data of earlier run not cleared: {} still sending, {} bytes in {} ms", s_.deviceName,
                         withThousands(thrownAway), withThousands(elapsedMs)));
        return;
      }
      const bool full = *read == scratch.size();
      fullReadsInARow = full ? fullReadsInARow + 1 : 0;
      if (!full) scratch.resize(kDrainReadBytes);
      if (fullReadsInARow >= kFullDrainReadsBeforeLarger) {
        scratch.resize((std::min)(2 * scratch.size(), size_t{kLargestDrainReadBytes}));
      }
    }
  }

  bool allocateTransfers() {
    if (auto allocated = t_->allocate(s_.transfers, s_.transferBytes, s_.rawIo); !allocated) {
      fail(std::format("USB transfers could not be set up: {}", allocated.error()));
      return false;
    }
    slots_.assign(s_.transfers, Slot{});
    return true;
  }

  void startTransfers() {
    if (!allocateTransfers()) return;
    for (uint32_t i = 0; i < s_.transfers; ++i) {
      if (!submit(i)) return;
    }
    plugin::log(LogLevel::info, "USB stream: {} transfers of {} KiB in flight on endpoint {}",
                withThousands(s_.transfers), withThousands(s_.transferBytes / 1024), hexByte(s_.endpoint));
  }

  std::expected<void, UsbError> putInFlight(uint32_t transfer) {
    auto submitted = t_->submit(transfer);
    if (!submitted) return submitted;
    slots_[transfer].inFlight = true;
    ++inFlight_;
    order_.push_back(transfer);
    return submitted;
  }

  Slot& tookBack(uint32_t transfer) {
    slots_[transfer].inFlight = false;
    --inFlight_;
    return slots_[transfer];
  }

  bool submit(uint32_t transfer) {
    const auto submitted = putInFlight(transfer);
    if (submitted) return true;
    if (submitted.error().noDevice) {
      goneBeforeStart(submitted.error().name);
    } else {
      fail(std::format("USB transfer could not be queued: {}", submitted.error().name));
    }
    return false;
  }

  void markDone(const TransferDone& d, uint64_t now) {
    Slot& slot = tookBack(d.transfer);
    slot.done = true;
    slot.status = d.status;
    slot.bytes = d.bytes;
    lastActivityMs_ = now;
    if (d.status == TransferStatus::completed) {
      lastDataMs_ = now;
      arrivedBytes_ += d.bytes;
    }
    if (gaps_) gaps_->completed(d.completedAtMs.value_or(now));
  }

  void takeAllCompleted() {
    for (size_t taken = 0; taken < done_.size();) {
      taken = done_.size();
      t_->waitForCompletions(0, done_);
    }
  }

  void checkLag(uint64_t now) {
    if (arrivedBytes_ == 0) {
      lag_.nothingArrivedUntil(now);
      return;
    }
    const auto failed = [](const TransferDone& d) { return d.status != TransferStatus::completed; };
    if (done_.empty() || std::ranges::any_of(done_, failed)) return;
    const auto lag = lag_.onArrival(now, arrivedBytes_, inFlight_ == 0);
    if (!lag) return;
    const std::string reason = std::format("delivery fell {} ({} ms) behind sampling; device may drop data",
                                           sizeText(*lag), withThousands(lag_.lagMs()));
    plugin::log(LogLevel::error, "{}{}", reason, afterDelivered());
    fail(reason);
  }

  void reportDataGaps(uint64_t now) {
    const std::optional<ThreadCpu> cpu = t_->threadCpu();
    for (const TransferDone& d : done_) {
      if (d.status != TransferStatus::completed) continue;
      const auto gap = gaps_->dataTaken(now, d.completedAtMs.value_or(now), done_.size(), cpu);
      if (!gap) continue;
      DataGapPlace place{deliveredBytes_, s_.transfers, 0, 0};
      (void)bitoscope_ring_fill(sink_, &place.ringHighestSlots, &place.ringSlots);
      plugin::log(LogLevel::info, "{}", dataGapLine(*gap, place));
    }
  }

  void processInOrder() {
    while (end_ == End::none && !order_.empty() && slots_[order_.front()].done) {
      const uint32_t transfer = order_.front();
      order_.pop_front();
      slots_[transfer].done = false;
      handle(transfer, slots_[transfer].status, slots_[transfer].bytes);
    }
  }

  void handle(uint32_t transfer, TransferStatus status, uint64_t bytes) {
    if (status != TransferStatus::completed && s_.resend) {
      const std::string name(transferStatusName(status));
      recent_.remember(name);
      keep(transfer, bytes);
      mend(std::format("{} carrying {} bytes", name, withThousands(bytes)), status == TransferStatus::noDevice, name);
      return;
    }
    if (status == TransferStatus::noDevice) {
      recent_.remember(transferStatusName(status));
      gone(transferStatusName(status));
      return;
    }
    if (status != TransferStatus::completed) {
      recent_.remember(transferStatusName(status));
      if (t_->deviceIsGone()) {
        gone(transferStatusName(status));
        return;
      }
      const std::string name(transferStatusName(status));
      plugin::log(LogLevel::error, "USB transfer ended with {} carrying {} bytes{}", name, withThousands(bytes),
                  afterDelivered());
      fail(std::format("USB transfer ended with {}; stream lost from {}", name, place()));
      return;
    }
    if (s_.resend) {
      keep(transfer, bytes);
      if (end_ != End::none) {
        recent_.remember(kCompletedName);
        return;
      }
      if (keeper_->broken()) {
        recent_.remember(kCompletedName);
        mend(std::format("block {} failed check", keeper_->held()), false, std::string(kCompletedName));
        return;
      }
      resubmit(transfer, bytes);
      return;
    }
    deliver(t_->received(transfer).first(static_cast<size_t>(bytes)));
    if (end_ != End::none) {
      recent_.remember(kCompletedName);
      return;
    }
    resubmit(transfer, bytes);
  }

  void agreeOnKeptBytes() {
    const uint64_t postedBytes = uint64_t{s_.transfers} * s_.transferBytes;
    if (s_.resend->keepSent(s_.user, postedBytes, &keptBytes_) != BITOSCOPE_OK) {
      fail(std::format("{} cannot keep {} bytes of posted USB transfers", s_.deviceName,
                       withThousands(postedBytes)));
      return;
    }
    if (keptBytes_ < postedBytes) {
      fail(std::format("{} keeps last {} bytes it sent, fewer than {} bytes of posted USB transfers", s_.deviceName,
                       withThousands(keptBytes_), withThousands(postedBytes)));
      return;
    }
    if (keptBytes_ >= s_.resend->memoryBytes) {
      fail(std::format("{} keeps last {} bytes it sent, which leaves no room in its memory of {} bytes",
                       s_.deviceName, withThousands(keptBytes_),
                       withThousands(s_.resend->memoryBytes)));
    }
  }

  void keep(uint32_t transfer, uint64_t bytes) {
    if (gaps_) gaps_->checkBegan(t_->nowMs());
    (void)keeper_->feed(t_->received(transfer).first(static_cast<size_t>(bytes)), keepEmit_);
    if (gaps_) gaps_->checkEnded(t_->nowMs());
  }

  struct MendPhases {
    uint64_t backMs = 0;
    uint64_t presenceMs = 0;
    uint64_t returnMs = 0;
    uint64_t clearMs = 0;
    uint64_t resumeMs = 0;
  };

  void mend(std::string what, bool gone, std::string usbName) {
    const uint64_t brokeAtMs = transports_.nowMs();
    const std::string cause = what;
    const uint64_t dataLastMs = lastDataMs_;
    if (gaps_) gaps_->mendBegan(brokeAtMs);
    MendPhases phases;
    for (;;) {
      uint64_t phaseAtMs = t_->nowMs();
      const bool collectedGone = collect();
      phases.backMs += t_->nowMs() - phaseAtMs;
      if (collectedGone) {
        gone = true;
        usbName = std::string(transferStatusName(TransferStatus::noDevice));
      }
      if (end_ != End::none) return;
      if (!worthMending(what)) return;
      if (!gone) {
        phaseAtMs = t_->nowMs();
        gone = t_->deviceIsGone();
        phases.presenceMs += t_->nowMs() - phaseAtMs;
      }
      if (gone) {
        const uint64_t leftAtMs = transports_.nowMs();
        if (!comeBack(brokeAtMs, usbName)) return;
        phases.returnMs += transports_.nowMs() - leftAtMs;
        gone = false;
      }
      phaseAtMs = t_->nowMs();
      const HaltsAnswer halts = clearHalts();
      phases.clearMs += t_->nowMs() - phaseAtMs;
      const bool leftAtReset = halts == HaltsAnswer::refused && resetLeftUsb();
      if (halts == HaltsAnswer::deviceGone || leftAtReset) {
        gone = true;
        usbName = std::string(transferStatusName(TransferStatus::noDevice));
        what = std::format("{} at {}", usbName, leftAtReset ? "USB port reset" : "clear halt");
        continue;
      }
      const uint64_t block = keeper_->held();
      std::array<char, 256> why{};
      phaseAtMs = t_->nowMs();
      const int resumed = s_.resend->resume(s_.user, block, why.data(), why.size());
      phases.resumeMs += t_->nowMs() - phaseAtMs;
      why.back() = '\0';
      const std::string said(why.data());
      if (resumed == BITOSCOPE_USB_RESUME_REFUSED) {
        refusedAt(block, said);
        return;
      }
      if (resumed != BITOSCOPE_OK) {
        what = said.empty() ? std::format("resume of block {} failed", block)
                            : std::format("resume of block {} failed: {}", block, said);
        plugin::log(LogLevel::warning, "{}: {}", s_.deviceName, what);
        continue;
      }
      const uint64_t acceptedMs = t_->nowMs();
      keeper_->resumeAtHeld();
      if (const auto refused = submitAll()) {
        what = std::format("USB transfer could not be queued: {}", *refused);
        usbName = *refused;
        continue;
      }
      if (s_.resend->mended != nullptr) s_.resend->mended(s_.user, cause.c_str(), acceptedMs - dataLastMs);
      lastActivityMs_ = t_->nowMs();
      lastLoopMs_ = lastActivityMs_;
      const auto n = [](uint64_t value) { return withThousands(value); };
      plugin::log(LogLevel::info, "USB stream mended after {}: {} sends again from block {} ({}); no data for {} ms, "
                  "mend {} ms: transfers back {} ms, presence check {} ms, wait for return to USB {} ms, clear halts "
                  "{} ms, resume {} ms", what, s_.deviceName, n(block), place(), n(acceptedMs - dataLastMs),
                  n(acceptedMs - brokeAtMs), n(phases.backMs), n(phases.presenceMs), n(phases.returnMs),
                  n(phases.clearMs), n(phases.resumeMs));
      if (gaps_) gaps_->mendEnded(t_->nowMs());
      return;
    }
  }

  bool collect() {
    for (uint32_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].inFlight) t_->cancel(i);
    }
    while (inFlight_ > 0) {
      done_.clear();
      t_->waitForCompletions(kStreamPollMs, done_);
      const uint64_t now = t_->nowMs();
      for (const TransferDone& d : done_) markDone(d, now);
    }
    bool gone = false;
    while (!order_.empty()) {
      const uint32_t transfer = order_.front();
      order_.pop_front();
      Slot& slot = slots_[transfer];
      slot.done = false;
      if (slot.status == TransferStatus::noDevice) gone = true;
      keep(transfer, slot.bytes);
    }
    return gone;
  }

  bool worthMending(const std::string& what) {
    const uint64_t held = keeper_->held();
    const uint64_t now = transports_.nowMs();
    if (mends_ > 0 && held == heldAtLastMend_) {
      ++fruitless_;
    } else {
      fruitless_ = 0;
      stuckSinceMs_ = now;
    }
    if (fruitless_ >= kQuickMends && !mayMendAgain(held, now - stuckSinceMs_, what)) return false;
    heldAtLastMend_ = held;
    ++mends_;
    return true;
  }

  bool mayMendAgain(uint64_t held, uint64_t stuckMs, const std::string& what) {
    if (bitoscope_stopping(sink_) != 0) {
      end_ = End::done;
      return false;
    }
    if (stuckMs >= comeBackLimitMs(s_.resend->memoryBytes, s_.bytesPerSecond, keptBytes_)) {
      const std::string stuck = std::format("{} ms", withThousands(stuckMs));
      plugin::log(LogLevel::error, "USB stream broke again at block {} after {} mends in {} that brought no new block; "
                  "last: {}{}", held, fruitless_, stuck, what, afterDelivered());
      fail(std::format("no new block at block {} in {}; last: {}", held, stuck, what));
      return false;
    }
    transports_.sleepMs(kFruitlessMendPauseMs);
    return true;
  }

  enum class HaltsAnswer { cleared, refused, deviceGone };

  HaltsAnswer clearHalts() {
    std::vector<uint8_t> endpoints{s_.endpoint};
    endpoints.insert(endpoints.end(), s_.resend->clearEndpoints.begin(), s_.resend->clearEndpoints.end());
    for (const uint8_t endpoint : endpoints) {
      const auto cleared = t_->clearHalt(endpoint);
      if (cleared) continue;
      plugin::log(LogLevel::warning, "{} endpoint {} halt not cleared: {}", s_.deviceName, hexByte(endpoint),
                  cleared.error().name);
      return cleared.error().noDevice ? HaltsAnswer::deviceGone : HaltsAnswer::refused;
    }
    return HaltsAnswer::cleared;
  }

  bool resetLeftUsb() {
    const uint64_t beganMs = t_->nowMs();
    const auto reset = t_->resetDevice();
    if (reset) {
      plugin::log(LogLevel::info, "{} did not answer: USB port reset in {} ms", s_.deviceName,
                  withThousands(t_->nowMs() - beganMs));
      return false;
    }
    plugin::log(LogLevel::warning, "{} did not answer and its USB port was not reset: {}", s_.deviceName,
                reset.error().name);
    return reset.error().noDevice;
  }

  void refusedAt(uint64_t block, const std::string& why) {
    const std::string reason = std::format("{} no longer holds block {}{}; stream lost from {}", s_.deviceName,
                                           withThousands(block),
                                           why.empty() ? std::string() : std::format(": {}", why), place());
    plugin::log(LogLevel::error, "{}{}", reason, afterDelivered());
    fail(reason);
  }

  std::optional<std::string> submitAll() {
    for (uint32_t i = 0; i < s_.transfers; ++i) {
      if (const auto submitted = putInFlight(i); !submitted) return submitted.error().name;
    }
    return std::nullopt;
  }

  bool comeBack(uint64_t brokeAtMs, const std::string& usbName) {
    if (s_.resend->reopen == nullptr) {
      gone(usbName);
      return false;
    }
    const uint64_t held = keeper_->held();
    const uint64_t limitMs = comeBackLimitMs(s_.resend->memoryBytes, s_.bytesPerSecond, keptBytes_);
    const std::string limit = withThousands(limitMs);
    plugin::log(LogLevel::info, "{} left USB at block {} ({}); waiting up to {} ms for it to come back", s_.deviceName,
                withThousands(held), usbName, limit);
    t_.reset();
    slots_.clear();
    for (;;) {
      if (bitoscope_stopping(sink_) != 0) {
        end_ = End::done;
        return false;
      }
      bitoscope_usb_device* device = nullptr;
      const int reopened = s_.resend->reopen(s_.user, &device);
      if (reopened == BITOSCOPE_OK && device != nullptr) return attach(device, brokeAtMs);
      if (reopened != BITOSCOPE_DEVICE_GONE) {
        fail(std::format("{} left USB and could not be opened again", s_.deviceName));
        return false;
      }
      const uint64_t waited = transports_.nowMs() - brokeAtMs;
      if (waited >= limitMs) {
        plugin::log(LogLevel::error, "{} left USB and did not come back within {} ms{}", s_.deviceName, limit,
                    afterDelivered());
        const std::string reason = std::format("{} left USB, not back within {} ms", s_.deviceName, limit);
        bitoscope_device_gone(sink_, reason.c_str());
        end_ = End::gone;
        return false;
      }
      transports_.sleepMs(kComeBackPollMs);
    }
  }

  bool attach(bitoscope_usb_device* device, uint64_t brokeAtMs) {
    t_ = transports_.open(device);
    if (!t_) {
      fail(std::format("{} came back but cannot stream samples", s_.deviceName));
      return false;
    }
    if (!allocateTransfers()) return false;
    plugin::log(LogLevel::info, "{} back after {} ms", s_.deviceName, withThousands(transports_.nowMs() - brokeAtMs));
    return true;
  }

  void resubmit(uint32_t transfer, uint64_t bytes) {
    const uint64_t submitAtMs = t_->nowMs();
    const auto submitted = putInFlight(transfer);
    if (gaps_) gaps_->resubmitted(t_->nowMs() - submitAtMs);
    if (submitted) {
      recent_.remember(kCompletedName);
      return;
    }
    recent_.remember(submitted.error().name);
    if (submitted.error().noDevice && s_.resend) {
      mend(std::format("resubmission refused with {}", submitted.error().name), true, submitted.error().name);
      return;
    }
    if (submitted.error().noDevice) {
      gone(submitted.error().name);
      return;
    }
    ++refused_;
    plugin::log(LogLevel::error, "USB transfer resubmission refused with {} (its {} bytes were delivered), after {} "
                "were delivered; {} transfer(s) still in flight ({} refused in this stream)", submitted.error().name,
                withThousands(bytes), deliveredText(), inFlight_, refused_);
  }

  Room roomOf() const { return s_.compactor != nullptr ? Room::capturedBytes : Room::deviceBytes; }

  void deliver(std::span<const uint8_t> data) {
    if (s_.deliver != nullptr) {
      if (data.empty() || end_ != End::none) return;
      const uint64_t handedAtMs = t_->nowMs();
      const int answer = s_.deliver(s_.user, data.data(), data.size());
      if (gaps_) gaps_->handedOver(t_->nowMs() - handedAtMs);
      if (answer != BITOSCOPE_OK) {
        end_ = bitoscope_capture_failed(sink_) != 0 ? End::failed : End::done;
        return;
      }
      deliveredBytes_ += data.size();
      return;
    }
    if (prerollLeft_ != 0) {
      const uint64_t drop = (std::min)(static_cast<uint64_t>(data.size()), prerollLeft_);
      prerollLeft_ -= drop;
      data = data.subspan(static_cast<size_t>(drop));
    }
    while (!data.empty() && end_ == End::none) {
      const uint64_t carried = carry_.size();
      const uint64_t have = carried + data.size();
      if (have < s_.unitBytes) {
        carry_.insert(carry_.end(), data.begin(), data.end());
        return;
      }
      const uint64_t units = (std::min)(have / s_.unitBytes, s_.unitsPerChunk);
      const uint64_t samples = units * s_.unitSamples;
      auto* room = static_cast<uint8_t*>(beginSamples(sink_, samples, s_.waitForRoom, roomOf()));
      if (room == nullptr) {
        end_ = bitoscope_capture_failed(sink_) != 0 ? End::failed : End::done;
        return;
      }
      const auto taken = static_cast<size_t>(units * s_.unitBytes - carried);
      if (s_.compactor == nullptr) {
        if (carried != 0) std::memcpy(room, carry_.data(), static_cast<size_t>(carried));
        std::memcpy(room + carried, data.data(), taken);
      } else {
        uint64_t first = 0;
        size_t from = 0;
        if (carried != 0) {
          from = static_cast<size_t>(s_.unitBytes - carried);
          unit_.assign(carry_.begin(), carry_.end());
          unit_.insert(unit_.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(from));
          s_.compactor->compact(unit_.data(), 1, room);
          first = 1;
        }
        s_.compactor->compact(data.data() + from, units - first, room + first * s_.outUnitBytes);
      }
      carry_.clear();
      data = data.subspan(taken);
      if (commitSamples(sink_, samples, roomOf()) != BITOSCOPE_OK) {
        end_ = bitoscope_capture_failed(sink_) != 0 ? End::failed : End::done;
        return;
      }
      delivered_ += samples;
    }
  }

  std::string deviceWordOnStall() {
    if (s_.stalled == nullptr) return {};
    std::array<char, 256> why{};
    if (s_.stalled(s_.user, why.data(), why.size()) != BITOSCOPE_OK) return {};
    why.back() = '\0';
    return std::string(why.data());
  }

  void checkStall(uint64_t now) {
    if (inFlight_ == 0 && s_.resend) {
      mend("every resubmission refused", false, recent_.text());
      return;
    }
    if (inFlight_ == 0) {
      const std::string recent = recent_.text();
      plugin::log(LogLevel::error, "USB stream dead: no transfer in flight, every resubmission refused{}; nothing more "
                  "can arrive. Last statuses: {}", afterDelivered(), recent);
      fail(std::format("no USB transfer in flight; last: {}", recent));
      return;
    }
    const uint64_t silentMs = now > lastActivityMs_ ? now - lastActivityMs_ : 0;
    if (!s_.silenceLimitMs || silentMs < *s_.silenceLimitMs) return;
    if (s_.resend) {
      const std::string silence = std::format("no USB transfer for {} ms", silentMs);
      mend(silence, false, silence);
      return;
    }
    const std::string recent = recent_.text();
    const std::string flying = std::to_string(inFlight_);
    plugin::log(LogLevel::error, "USB stream stalled: no transfer completed in {} ms with {} in flight{}. Last "
                "statuses: {}", withThousands(silentMs), flying, afterDelivered(), recent);
    const std::string said = deviceWordOnStall();
    if (!said.empty()) {
      fail(std::format("{} (no USB transfer for {} ms)", said, silentMs));
      return;
    }
    fail(std::format("no USB transfer completed in {} ms, {} in flight; last: {}", silentMs, flying, recent));
  }

  void stopWhileReading() {
    if (!s_.stopWhileReading || end_ == End::gone) return;
    const bool reads = !slots_.empty();
    if (reads) {
      t_->resubmitCompletedFor(kResubmitWhileStoppingMs);
      throwAwayCompleted(0);
      for (uint32_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].inFlight) (void)putInFlight(i);
      }
    }
    stop_.callOnceAtEnd();
    if (reads) t_->resubmitCompletedFor(0);
  }

  void throwAwayCompleted(uint32_t timeoutMs) {
    done_.clear();
    t_->waitForCompletions(timeoutMs, done_);
    for (const TransferDone& d : done_) tookBack(d.transfer);
  }

  void cancelAndWait() {
    for (uint32_t i = 0; i < slots_.size(); ++i) {
      if (slots_[i].inFlight) t_->cancel(i);
    }
    while (inFlight_ > 0) throwAwayCompleted(kStreamPollMs);
  }

  bitoscope_sink* sink_;
  const Settings& s_;
  DeviceStop& stop_;
  UsbStreamTransports& transports_;
  std::unique_ptr<UsbStreamTransport> t_;
  std::vector<Slot> slots_;
  std::deque<uint32_t> order_;
  std::vector<TransferDone> done_;
  std::vector<uint8_t> carry_;
  std::vector<uint8_t> unit_;
  uint32_t inFlight_ = 0;
  End end_ = End::none;
  uint64_t delivered_ = 0;
  uint64_t deliveredBytes_ = 0;
  uint64_t arrivedBytes_ = 0;
  uint64_t prerollLeft_ = 0;
  uint64_t lastActivityMs_ = 0;
  uint64_t lastLoopMs_ = 0;
  uint64_t lastDataMs_ = 0;
  uint64_t refused_ = 0;
  DeliveryLag lag_;
  RecentStatuses recent_;
  std::optional<BlockKeeper> keeper_;
  std::optional<DataGapWatch> gaps_;
  BlockKeeper::Emit keepEmit_;
  uint64_t keptBytes_ = 0;
  uint64_t mends_ = 0;
  uint64_t heldAtLastMend_ = 0;
  uint64_t fruitless_ = 0;
  uint64_t stuckSinceMs_ = 0;
};

template <typename T>
T copiedFromPossiblyShorterStruct(const T* from, size_t size) {
  T out{};
  std::memcpy(&out, from, (std::min)(size, sizeof(T)));
  return out;
}

bool refusedInStart(const bitoscope_sink& sink) {
  if (!sinkStreamFacts(sink).starting) return false;
  plugin::log(LogLevel::error, "bitoscope_stream_usb() in prepare function: samples are streamed by capture function");
  return true;
}

int failAndStop(bitoscope_sink* sink, DeviceStop& stop, const std::string& reason) {
  bitoscope_fail_capture(sink, reason.c_str());
  stop.callOnceAtEnd();
  return BITOSCOPE_ERROR;
}

class SystemTransports final : public UsbStreamTransports {
 public:
  explicit SystemTransports(uint8_t endpoint) : endpoint_(endpoint) {}

  uint64_t nowMs() override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
  }
  void sleepMs(uint32_t ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
  std::unique_ptr<UsbStreamTransport> open(bitoscope_usb_device* device) override {
    if (device == nullptr || !device->opened) return nullptr;
    return device->opened->system().streamTransport(endpoint_);
  }

 private:
  uint8_t endpoint_;
};

}

CppStream::CppStream(plugin::Sink& sink, const plugin::UsbStream& stream) : sink_(sink), stream_(stream) {
  c_.device = stream.device != nullptr ? stream.device->get() : nullptr;
  c_.endpoint = stream.endpoint;
  c_.user = this;
  c_.started = stream.started ? &CppStream::started : nullptr;
  c_.stop = stream.stop ? &CppStream::stop : nullptr;
  c_.stalled = stream.stalled ? &CppStream::stalled : nullptr;
  c_.drain = stream.drain ? 1 : 0;
  c_.raw_io = stream.rawIo ? 1 : 0;
  c_.wait_for_room = stream.waitForRoom ? 1 : 0;
  c_.keep_core_awake = stream.keepCoreAwake ? 1 : 0;
  c_.stop_while_reading = stream.stopWhileReading ? 1 : 0;
  c_.preroll_samples = stream.prerollSamples;
  c_.lag_limit_bytes = stream.lagLimitBytes;
  c_.deliver = stream.deliver ? &CppStream::deliver : nullptr;
  c_.device_name = stream.deviceName.empty() ? nullptr : stream.deviceName.c_str();
  if (stream.resend) {
    const plugin::UsbResend& r = *stream.resend;
    resend_.block_bytes = r.blockBytes;
    resend_.memory_bytes = r.memoryBytes;
    resend_.check = r.check ? &CppStream::check : nullptr;
    resend_.resume = r.resume ? &CppStream::resume : nullptr;
    resend_.keep_sent = r.keepSent ? &CppStream::keepSent : nullptr;
    resend_.reopen = r.reopen ? &CppStream::reopen : nullptr;
    resend_.mended = r.mended ? &CppStream::mended : nullptr;
    resend_.clear_endpoints = r.clearEndpoints.empty() ? nullptr : r.clearEndpoints.data();
    resend_.num_clear_endpoints = r.clearEndpoints.size();
    c_.resend = &resend_;
  }
}

int CppStream::failed(std::string_view reason) {
  sink_.fail(reason);
  return BITOSCOPE_ERROR;
}

std::string CppStream::deviceName() const { return deviceNameOr(c_.device_name); }

int CppStream::stop(void* user) {
  auto* self = static_cast<CppStream*>(user);
  const auto stopped = self->stream_.stop();
  if (!stopped) plugin::log(LogLevel::warning, "{} stop failed: {}", self->deviceName(), stopped.error());
  return BITOSCOPE_OK;
}

template <typename Call>
int CppStream::guarded(Call&& call, std::string_view what) {
  try {
    auto result = call();
    return result ? BITOSCOPE_OK : failed(result.error());
  } catch (const std::exception& e) {
    return failed(std::format("{} threw: {}", what, e.what()));
  } catch (...) {
    return failed(std::format("{} threw", what));
  }
}

int CppStream::stalled(void* user, char* why, size_t whySize) {
  auto* self = static_cast<CppStream*>(user);
  if (whySize == 0) return BITOSCOPE_ERROR;
  try {
    const std::string said = self->stream_.stalled();
    const size_t length = (std::min)(said.size(), whySize - 1);
    std::memcpy(why, said.data(), length);
    why[length] = '\0';
    return BITOSCOPE_OK;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int CppStream::started(void* user) {
  auto* self = static_cast<CppStream*>(user);
  return self->guarded([self] { return self->stream_.started(); }, "started");
}

int CppStream::deliver(void* user, const uint8_t* bytes, uint64_t count) {
  auto* self = static_cast<CppStream*>(user);
  try {
    auto result = self->stream_.deliver(std::span<const uint8_t>(bytes, static_cast<size_t>(count)));
    if (!result) return self->failed(result.error());
    return *result ? BITOSCOPE_OK : BITOSCOPE_CAPTURE_OVER;
  } catch (const std::exception& e) {
    return self->failed(std::format("deliver threw: {}", e.what()));
  } catch (...) {
    return self->failed("deliver threw");
  }
}

namespace {

void copyWhy(std::string_view text, char* why, size_t whySize) {
  if (why == nullptr || whySize == 0) return;
  const size_t length = (std::min)(text.size(), whySize - 1);
  std::memcpy(why, text.data(), length);
  why[length] = '\0';
}

}

int CppStream::check(void* user, const uint8_t* block, uint64_t number) {
  auto* self = static_cast<CppStream*>(user);
  try {
    const std::span<const uint8_t> bytes(block, self->stream_.resend->blockBytes);
    return self->stream_.resend->check(bytes, number) ? BITOSCOPE_OK : BITOSCOPE_ERROR;
  } catch (...) {
    return BITOSCOPE_ERROR;
  }
}

int CppStream::resume(void* user, uint64_t block, char* why, size_t whySize) {
  auto* self = static_cast<CppStream*>(user);
  try {
    const auto resumed = self->stream_.resend->resume(block);
    if (resumed) return BITOSCOPE_OK;
    copyWhy(resumed.error().why, why, whySize);
    return resumed.error().refused ? BITOSCOPE_USB_RESUME_REFUSED : BITOSCOPE_ERROR;
  } catch (const std::exception& e) {
    copyWhy(std::format("resume threw: {}", e.what()), why, whySize);
  } catch (...) {
    copyWhy("resume threw", why, whySize);
  }
  return BITOSCOPE_ERROR;
}

int CppStream::keepSent(void* user, uint64_t postedBytes, uint64_t* keptBytes) {
  auto* self = static_cast<CppStream*>(user);
  try {
    const auto kept = self->stream_.resend->keepSent(postedBytes);
    if (!kept) return self->failed(kept.error());
    *keptBytes = *kept;
    return BITOSCOPE_OK;
  } catch (const std::exception& e) {
    return self->failed(std::format("keepSent threw: {}", e.what()));
  } catch (...) {
    return self->failed("keepSent threw");
  }
}

int CppStream::reopen(void* user, bitoscope_usb_device** device) {
  auto* self = static_cast<CppStream*>(user);
  try {
    const auto reopened = self->stream_.resend->reopen();
    if (!reopened) return self->failed(reopened.error());
    if (!*reopened) return BITOSCOPE_DEVICE_GONE;
    *device = self->stream_.device != nullptr ? self->stream_.device->get() : nullptr;
    return BITOSCOPE_OK;
  } catch (const std::exception& e) {
    return self->failed(std::format("reopen threw: {}", e.what()));
  } catch (...) {
    return self->failed("reopen threw");
  }
}

void CppStream::mended(void* user, const char* cause, uint64_t downMs) {
  auto* self = static_cast<CppStream*>(user);
  std::string why;
  try {
    self->stream_.resend->mended(cause, downMs);
    return;
  } catch (const std::exception& e) {
    why = e.what();
  } catch (...) {
    why = "unknown exception";
  }
  plugin::log(LogLevel::warning, "{} mended threw: {}", self->deviceName(), why);
}

std::string_view transferStatusName(TransferStatus status) {
  switch (status) {
    case TransferStatus::completed:
      return kCompletedName;
    case TransferStatus::error:
      return "LIBUSB_TRANSFER_ERROR";
    case TransferStatus::timedOut:
      return "LIBUSB_TRANSFER_TIMED_OUT";
    case TransferStatus::cancelled:
      return "LIBUSB_TRANSFER_CANCELLED";
    case TransferStatus::stall:
      return "LIBUSB_TRANSFER_STALL";
    case TransferStatus::noDevice:
      return "LIBUSB_TRANSFER_NO_DEVICE";
    case TransferStatus::overflow:
      return "LIBUSB_TRANSFER_OVERFLOW";
    case TransferStatus::unknown:
      break;
  }
  return "LIBUSB_TRANSFER_(unknown status)";
}

uint64_t streamBytesPerSecond(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples) {
  if (unitSamples == 0) return 0;
  return saturatingMul(rateMilliHz, unitBytes) / saturatingMul(unitSamples, 1000);
}

uint32_t defaultTransferBytes(uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples) {
  if (rateMilliHz == 0 || unitSamples == 0) return kMaxDefaultTransferBytes;
  const uint64_t bytes = ceilDiv(saturatingMul(saturatingMul(rateMilliHz, unitBytes), kDefaultTransferFillMs),
                                 saturatingMul(unitSamples, 1'000'000));
  const uint64_t rounded = saturatingMul(ceilDiv(bytes, kUsbTransferGranuleBytes), kUsbTransferGranuleBytes);
  return static_cast<uint32_t>(std::clamp<uint64_t>(rounded, kUsbTransferGranuleBytes, kMaxDefaultTransferBytes));
}

uint32_t defaultTransferCount(uint64_t bytesPerSecond, uint32_t transferBytes, uint64_t inFlightMs) {
  if (transferBytes == 0) return kDefaultUsbTransfers;
  const uint64_t perInFlight = uint64_t{transferBytes} * 1000 / inFlightMs;
  const uint64_t count = bytesPerSecond / perInFlight + (bytesPerSecond % perInFlight != 0 ? 1 : 0);
  return static_cast<uint32_t>(std::clamp<uint64_t>(count, kDefaultUsbTransfers, kMaxUsbTransfers));
}

uint32_t transferCountWithin(uint32_t transfers, uint32_t transferBytes, uint64_t memoryLimitBytes) {
  if (transferBytes == 0) return transfers;
  const uint64_t fitting = memoryLimitBytes / 4 * 3 / transferBytes;
  return static_cast<uint32_t>((std::min)(uint64_t{transfers}, (std::max)(fitting, uint64_t{kMinUsbTransfers})));
}

uint64_t comeBackLimitMs(uint64_t memoryBytes, uint64_t bytesPerSecond, uint64_t keptBytes) {
  if (bytesPerSecond == 0 || keptBytes >= memoryBytes) return 0;
  return (std::min)(saturatingMul(memoryBytes - keptBytes, 1000) / bytesPerSecond, kLongestComeBackMs);
}

uint64_t defaultSilenceLimitMs(uint64_t transferBytes, uint64_t rateMilliHz, uint64_t unitBytes, uint64_t unitSamples) {
  const uint64_t perSecond = saturatingMul(rateMilliHz, unitBytes);
  if (perSecond == 0) return kSilenceFloorMs;
  const uint64_t periodMs = ceilDiv(saturatingMul(saturatingMul(transferBytes, 1'000'000), unitSamples), perSecond);
  return (std::max)(kSilenceFloorMs, saturatingMul(periodMs, kSilenceTransferPeriods));
}

int runUsbStream(bitoscope_sink* sink, const bitoscope_usb_stream& stream, UsbStreamTransports& transports) {
  if (sink == nullptr) return BITOSCOPE_ERROR;
  DeviceStop stop(stream);
  try {
    if (refusedInStart(*sink)) return BITOSCOPE_ERROR;
    std::optional<plugin::CoreKeeper> coreKeeper;
    if (stream.keep_core_awake != 0) coreKeeper.emplace();
    auto settings = settingsFor(sinkStreamFacts(*sink), stream);
    if (!settings) return failAndStop(sink, stop, settings.error());
    auto transport = transports.open(stream.device);
    if (!transport) return failAndStop(sink, stop, "bitoscope_stream_usb(): USB device cannot stream samples");
    if (const auto limit = transport->memoryLimitBytes(); limit && settings->automaticTransfers) {
      settings->transfers = transferCountWithin(settings->transfers, settings->transferBytes, *limit);
    }
    UsbStreamRun run(sink, *settings, stop, transports, std::move(transport));
    const SilenceWatchedByStream watched(*sink);
    const int answer = run.run();
    if (answer != BITOSCOPE_DEVICE_GONE) stop.callOnceAtEnd();
    return answer;
  } catch (const std::exception& e) {
    return failAndStop(sink, stop, std::format("USB stream failed: {}", e.what()));
  } catch (...) {
    return failAndStop(sink, stop, "USB stream failed");
  }
}

void streamUsbThrough(plugin::Sink& sink, const plugin::UsbStream& stream, UsbStreamTransports& transports) {
  CppStream bridge(sink, stream);
  (void)runUsbStream(sink.get(), bridge.c(), transports);
}

}

namespace bitoscope::plugin {

void streamUsb(Sink& sink, const UsbStream& stream) {
  plugin_c_sdk::CppStream bridge(sink, stream);
  bitoscope_stream_usb(sink.get(), &bridge.c());
}

}

extern "C" void bitoscope_stream_usb_sized(bitoscope_sink* sink, const bitoscope_usb_stream* stream,
                                           size_t stream_size) {
  namespace sdk = bitoscope::plugin_c_sdk;
  try {
    if (sink == nullptr || sdk::refusedInStart(*sink)) return;
    if (stream == nullptr) {
      bitoscope_fail_capture(sink, "bitoscope_stream_usb(): no stream description");
      return;
    }
    const bitoscope_usb_stream copied = sdk::copiedFromPossiblyShorterStruct(stream, stream_size);
    sdk::SystemTransports transports(copied.endpoint);
    (void)sdk::runUsbStream(sink, copied, transports);
  } catch (...) {
    bitoscope_fail_capture(sink, "USB stream failed");
  }
}
