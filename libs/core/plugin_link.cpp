/*
 * SPDX-License-Identifier: MIT
 */

#include "plugin_link.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#if !defined(_WIN32)
#include <csignal>
#endif

namespace bitoscope::host {

#if !defined(_WIN32)

namespace {

const char* signalName(int signal) {
  switch (signal) {
    case SIGHUP: return "SIGHUP";
    case SIGINT: return "SIGINT";
    case SIGQUIT: return "SIGQUIT";
    case SIGILL: return "SIGILL";
    case SIGTRAP: return "SIGTRAP";
    case SIGABRT: return "SIGABRT";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGKILL: return "SIGKILL";
    case SIGSEGV: return "SIGSEGV";
    case SIGPIPE: return "SIGPIPE";
    case SIGTERM: return "SIGTERM";
    case SIGXCPU: return "SIGXCPU";
    case SIGXFSZ: return "SIGXFSZ";
    case SIGSYS: return "SIGSYS";
    default: return nullptr;
  }
}

}

#endif

std::string exitText(int code) {
#if !defined(_WIN32)
  const int number = code - kSignalExitBase;
  if (const char* signal = signalName(number)) {
    if (number == SIGKILL) return std::format("was killed ({})", signal);
    constexpr std::array kCrashes{SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE, SIGSEGV, SIGSYS};
    const bool crashed = std::ranges::find(kCrashes, number) != kCrashes.end();
    return std::format("{} ({})", crashed ? "crashed" : "was ended", signal);
  }
#else
  const auto status = static_cast<uint32_t>(code);
  constexpr uint32_t kControlC = 0xC000013A;
  constexpr uint32_t kBreakpoint = 0x80000003;
  constexpr uint32_t kFirstErrorOfSystem = 0xC0000000;
  constexpr uint32_t kFirstBehindErrorsOfSystem = 0xD0000000;
  if (status == kControlC) return "was ended (Ctrl+C)";
  if (status == kBreakpoint || (status >= kFirstErrorOfSystem && status < kFirstBehindErrorsOfSystem)) {
    return std::format("crashed (code 0x{:08X})", status);
  }
#endif
  return std::format("exited (code {})", code);
}

std::string endingText(PluginLink& link) {
  constexpr std::chrono::milliseconds kExitFollowsEndOfOutput{2000};
  const auto code = link.waitForExit(kExitFollowsEndOfOutput);
  return code ? exitText(*code) : "ended its output";
}

std::string brokenOffText(PluginLink& link, std::string_view mode, const ipc::FrameError& error) {
  using enum ipc::FrameErrorKind;
  const bool outputEnded = error.kind == truncated || error.kind == streamFailed;
  return std::format("{}: {} output broke off: {}{}", link.name(), mode, error.message,
                     outputEnded ? std::format("; driver {}", endingText(link)) : std::string());
}

namespace {

class SinkUntil final : public ipc::ByteSink {
 public:
  SinkUntil(PluginLink& link, Deadline until) : link_(link), until_(until) {}

  std::expected<void, std::string> write(std::span<const uint8_t> bytes) override {
    auto wrote = link_.write(bytes, until_);
    if (wrote) return {};
    failure = wrote.error().kind;
    return std::unexpected(std::move(wrote.error().message));
  }

  WriteFailure failure = WriteFailure::Failed;

 private:
  PluginLink& link_;
  Deadline until_;
};

}

std::expected<void, WriteError> writeFrame(PluginLink& link, std::span<const uint8_t> message, Deadline until) {
  SinkUntil sink(link, until);
  if (auto wrote = ipc::FrameWriter(sink).write(message); !wrote) {
    return std::unexpected(WriteError{sink.failure, std::move(wrote.error().message)});
  }
  return {};
}

}
