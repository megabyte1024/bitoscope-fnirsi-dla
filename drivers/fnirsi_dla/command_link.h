/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "deadline.h"
#include "dla_model.h"
#include "fnirsi_protocol.h"

namespace fnirsi {

struct TransferFailure {
  std::string text;
  bool timed_out = false;
  size_t transferred = 0;
  bool halted = false;
  bool broken = false;
};

struct CommandFailure {
  std::string text;
  bool reply_timed_out = false;
};

class BulkTransport {
 public:
  virtual ~BulkTransport() = default;

  virtual std::expected<size_t, TransferFailure> bulkTransfer(uint8_t endpoint, std::span<uint8_t> data,
                                                              unsigned timeout_ms) = 0;
};

enum class WriteTimeoutAnswer { resendUntakenQuery, askForReplug };

struct Farewell {
  FramedCommand cmd;
  std::vector<uint8_t> payload;
};

class CommandLink {
 public:
  static constexpr int kQueryWriteAttempts = 6;

  explicit CommandLink(BulkTransport& transport, std::function<void(std::string_view)> note = {})
      : transport_(transport), note_(std::move(note)) {}

  CommandLink(const CommandLink&) = delete;
  CommandLink& operator=(const CommandLink&) = delete;

  [[nodiscard]] std::expected<void, std::string> sendFramed(FramedCommand cmd, std::span<const uint8_t> payload,
                                                            const Deadline& deadline) {
    if (auto refused = refusal()) {
      return std::unexpected(std::move(*refused));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto refused = refusal()) {
      return std::unexpected(std::move(*refused));
    }
    return writeFramedLocked(cmd, payload, deadline);
  }

  [[nodiscard]] std::expected<std::vector<uint8_t>, std::string> sendDirect(
      DirectCommand cmd, std::span<const uint8_t> payload, bool read_reply,
      const Deadline& deadline) {
    auto exchanged = exchangeDirect(cmd, payload, read_reply, deadline);
    if (!exchanged) return std::unexpected(std::move(exchanged.error().text));
    return std::move(*exchanged);
  }

  [[nodiscard]] std::expected<std::vector<uint8_t>, CommandFailure> askDirect(DirectCommand cmd,
                                                                              std::span<const uint8_t> payload) {
    constexpr bool readReply = true;
    return exchangeDirect(cmd, payload, readReply, Deadline::none());
  }

  void whileHeld(const std::function<void()>& work) {
    std::lock_guard<std::mutex> lock(mutex_);
    work();
  }

  void recoverCommandEndpoints(std::function<void()> clear_halts) {
    std::lock_guard<std::mutex> lock(mutex_);
    clear_halts_ = std::move(clear_halts);
  }

 private:
  static constexpr unsigned kDirectTransferMs = 1000;
  static constexpr unsigned kFramedTransferMs = 2000;
  static constexpr const char* kNoTimeMessage = "command not sent: no time left for it";

  static bool leavesTimeForTransfer(const Deadline& deadline) { return deadline.left() >= Deadline::kShortestTransfer; }
  static bool leavesTimeForExchange(const Deadline& deadline) { return deadline.left() >= Deadline::kShortestExchange; }

  [[nodiscard]] std::expected<void, std::string> writeDirectLocked(DirectCommand cmd, std::span<uint8_t> buf,
                                                                   bool& recovered, const Deadline& deadline) {
    const int attempts = changesNoState(cmd) ? kQueryWriteAttempts : 1;
    for (int attempt = 1;; ++attempt) {
      const unsigned timeout_ms = deadline.transferTimeoutMs(kDirectTransferMs);
      const auto written = transport_.bulkTransfer(kEndpointCommandOut, buf, timeout_ms);
      if (written) {
        return {};
      }
      const TransferFailure& failure = written.error();
      const bool time_for_another = leavesTimeForExchange(deadline);
      if (time_for_another && recoverOnce(recovered, failure, changesNoState(cmd))) continue;
      if (failure.timed_out && write_timeouts_ == WriteTimeoutAnswer::askForReplug) {
        const bool had_usual_time = timeout_ms == kDirectTransferMs;
        return std::unexpected(std::format("command write failed: {}{}", failure.text,
                                           had_usual_time ? std::format("; {}", kWchReplugAdvice) : std::string()));
      }
      if (failure.halted && failure.transferred == 0) {
        return std::unexpected(std::format("command write failed: {}; {}", failure.text, kReplugAdvice));
      }
      if (attempts == 1 || !failure.timed_out || failure.transferred != 0) {
        return std::unexpected(std::format("command write failed: {}", failure.text));
      }
      if (attempt >= attempts) {
        return std::unexpected(
            std::format("command write failed: {} ({} writes, none taken); {}", failure.text, attempts, kReplugAdvice));
      }
      if (!time_for_another) {
        return std::unexpected(std::format("command write failed: {} ({} write{}, none taken)", failure.text, attempt,
                                           attempt == 1 ? "" : "s"));
      }
      if (note_) {
        note_(std::format("command 0a {:02x} write not taken ({}), sending it again: write {} of {}",
                          static_cast<unsigned>(cmd), failure.text, attempt + 1, attempts));
      }
    }
  }

  [[nodiscard]] std::expected<std::vector<uint8_t>, CommandFailure> exchangeDirect(
      DirectCommand cmd, std::span<const uint8_t> payload, bool read_reply, const Deadline& deadline) {
    if (auto refused = refusal()) {
      return std::unexpected(CommandFailure{std::move(*refused)});
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto refused = refusal()) {
      return std::unexpected(CommandFailure{std::move(*refused)});
    }
    if (!leavesTimeForExchange(deadline)) {
      return std::unexpected(CommandFailure{kNoTimeMessage});
    }
    auto buf = buildDirectCommand(cmd, payload);
    bool recovered = false;
    for (;;) {
      auto sent = writeDirectLocked(cmd, buf, recovered, deadline);
      if (!sent) return std::unexpected(CommandFailure{std::move(sent.error())});
      if (!read_reply) {
        return std::vector<uint8_t>{};
      }
      std::vector<uint8_t> reply(kDirectCommandSize, 0);
      auto read = transport_.bulkTransfer(kEndpointCommandIn, reply, deadline.transferTimeoutMs(kDirectTransferMs));
      constexpr bool mayBeTakenTwice = true;
      if (!read && changesNoState(cmd) && leavesTimeForExchange(deadline) &&
          recoverOnce(recovered, read.error(), mayBeTakenTwice)) {
        continue;
      }
      if (!read) {
        return std::unexpected(
            CommandFailure{std::format("command reply read failed: {}", read.error().text), read.error().timed_out});
      }
      reply.resize(*read);
      return reply;
    }
  }

  bool recoverOnce(bool& recovered, const TransferFailure& failure, bool mayBeTakenTwice) {
    if (!clear_halts_ || recovered) return false;
    const bool nothing_taken = failure.halted || (failure.timed_out && failure.transferred == 0);
    if (!nothing_taken && !(failure.broken && mayBeTakenTwice)) return false;
    clear_halts_();
    recovered = true;
    if (note_) note_(std::format("command endpoints cleared after {}, sending command again", failure.text));
    return true;
  }

 public:

  void shutdown(std::span<const Farewell> farewell, const std::function<void()>& teardown) {
    refuseSendersThatWouldKeepLockTaken();
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.load() == State::Closed) {
      return;
    }
    for (const Farewell& f : farewell) {
      (void)writeFramedLocked(f.cmd, f.payload, Deadline::none());
    }
    state_.store(State::Closed);
    teardown();
  }

  bool isOpen() const { return state_.load() == State::Open; }

  void answerWriteTimeouts(WriteTimeoutAnswer answer) {
    std::lock_guard<std::mutex> lock(mutex_);
    write_timeouts_ = answer;
  }

  void reopen() {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.store(State::Open);
  }

 private:
  static constexpr const char* kClosedMessage = "command link is closed (device was shut down)";
  static constexpr const char* kClosingMessage =
      "command link is shutting down (shutdown is pending)";

  static constexpr bool changesNoState(DirectCommand cmd) {
    return cmd == DirectCommand::kFlush || cmd == DirectCommand::kGetMcuVersion ||
           cmd == DirectCommand::kGetDeviceData || cmd == DirectCommand::kGetStreamState;
  }

  void refuseSendersThatWouldKeepLockTaken() {
    State expected = State::Open;
    state_.compare_exchange_strong(expected, State::Closing);
  }

  std::optional<std::string> refusal() const {
    switch (state_.load()) {
      case State::Open:
        return std::nullopt;
      case State::Closing:
        return std::string(kClosingMessage);
      case State::Closed:
        return std::string(kClosedMessage);
    }
    return std::nullopt;
  }

  std::expected<void, std::string> writeFramedLocked(FramedCommand cmd, std::span<const uint8_t> payload,
                                                     const Deadline& deadline) {
    if (!leavesTimeForTransfer(deadline)) return std::unexpected(kNoTimeMessage);
    auto buf = buildFramedCommand(cmd, payload);
    bool recovered = false;
    unsigned timeout_ms = deadline.transferTimeoutMs(kFramedTransferMs);
    auto written = transport_.bulkTransfer(kEndpointCommandOut, buf, timeout_ms);
    constexpr bool mayBeTakenTwice = false;
    if (!written && leavesTimeForTransfer(deadline) && recoverOnce(recovered, written.error(), mayBeTakenTwice)) {
      timeout_ms = deadline.transferTimeoutMs(kFramedTransferMs);
      written = transport_.bulkTransfer(kEndpointCommandOut, buf, timeout_ms);
    }
    if (!written) {
      if (written.error().timed_out && write_timeouts_ == WriteTimeoutAnswer::askForReplug) {
        const bool had_usual_time = timeout_ms == kFramedTransferMs;
        return std::unexpected(std::format("framed command write failed: {}{}", written.error().text,
                                           had_usual_time ? std::format("; {}", kWchReplugAdvice) : std::string()));
      }
      return std::unexpected(std::format("framed command write failed: {}", written.error().text));
    }
    return {};
  }

  BulkTransport& transport_;
  std::function<void(std::string_view)> note_;
  std::function<void()> clear_halts_;
  std::mutex mutex_;
  enum class State { Open, Closing, Closed };
  std::atomic<State> state_{State::Open};
  WriteTimeoutAnswer write_timeouts_ = WriteTimeoutAnswer::resendUntakenQuery;
};

}
