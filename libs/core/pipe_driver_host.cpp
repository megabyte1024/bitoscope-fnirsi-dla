/*
 * SPDX-License-Identifier: MIT
 */

#include "pipe_driver_host.h"

#include <condition_variable>
#include <format>
#include <mutex>
#include <thread>
#include <utility>
#include <variant>

#include "ipc_firmware_update.h"
#include "ipc_frame.h"
#include "ipc_la_acquisition.h"
#include "ipc_signal_generator.h"
#include "path_text.h"
#include "wait_guard.h"

namespace bitoscope::host {

using display_text::pathText;

namespace {

std::expected<ipc::DeviceList, std::string> readDeviceList(PluginProcess& process) {
  const std::string who = process.name();
  ipc::FrameReader reader(process.fromPlugin());
  auto frame = reader.next();
  if (!frame) {
    if (frame.error().kind == ipc::FrameErrorKind::tooLarge) {
      return std::unexpected(std::format("{}: protocol error: its --list output is not driver protocol ({})", who,
                                         frame.error().message));
    }
    return std::unexpected(brokenOffText(process, "--list", frame.error()));
  }
  if (!frame->has_value()) {
    return std::unexpected(std::format("{}: --list wrote no device list; driver {}", who, endingText(process)));
  }
  auto envelope = ipc::decodeEnvelope(**frame);
  if (!envelope) {
    return std::unexpected(std::format("{}: protocol error: its --list output does not decode ({})", who,
                                       envelope.error().message));
  }
  auto* list = std::get_if<ipc::DeviceList>(&envelope->body);
  if (list == nullptr) {
    return std::unexpected(std::format("{}: protocol error: --list wrote something other than device list", who));
  }
  auto end = reader.next();
  if (!end || end->has_value()) {
    return std::unexpected(std::format("{}: protocol error: --list wrote more than its one device list", who));
  }
  return std::move(*list);
}

}

std::expected<ipc::DeviceList, std::string> listDevices(const std::filesystem::path& executable,
                                                        const StderrLineFn& onStderrLine,
                                                        std::chrono::milliseconds timeout, std::string name,
                                                        const DriverConnection& connection, std::stop_token end) {
  wait_guard::mayWait("listDevices");
  auto started = PluginProcess::start(
      PluginProcessOptions{executable, driverArguments({"--list"}, connection), std::move(name), onStderrLine});
  if (!started) return std::unexpected(started.error());
  PluginProcess& process = **started;

  std::mutex mutex;
  std::condition_variable_any cv;
  bool finished = false;
  bool timedOut = false;
  std::thread watchdog([&] {
    std::unique_lock lock(mutex);
    if (!cv.wait_for(lock, end, timeout, [&] { return finished; })) {
      timedOut = true;
      lock.unlock();
      if (end.stop_requested()) {
        process.shutdown(kShutdownGrace);
      } else {
        process.kill();
      }
    }
  });
  auto result = readDeviceList(process);
  std::optional<int> code;
  if (result) code = process.waitForExit(timeout);
  {
    std::lock_guard lock(mutex);
    finished = true;
  }
  cv.notify_all();
  watchdog.join();

  if (timedOut) {
    return std::unexpected(std::format("{}: --list did not finish within {}; it was ended", process.name(),
                                       waitedText(timeout)));
  }
  if (!result) return result;
  if (!code) return std::unexpected(std::format("{}: --list wrote its device list but did not exit", process.name()));
  if (*code != 0) {
    return std::unexpected(std::format("{}: --list {}", process.name(), exitText(*code)));
  }
  return result;
}

HandshakeOffer driverOffer() {
  const auto only = [](std::string_view facet, uint32_t major) {
    return ipc::FacetRequest{std::string(facet), major, major};
  };
  HandshakeOffer offer;
  offer.facets = {only(ipc::la::kFacetName, ipc::la::kFacetMajor), only(ipc::siggen::kFacetName, ipc::siggen::kFacetMajor),
                  only(ipc::firmware::kFacetName, ipc::firmware::kFacetMajor)};
  return offer;
}

PipeDriverHost::PipeDriverHost(PipeDriverHostOptions options) : options_(std::move(options)) {}

std::vector<std::string> PipeDriverHost::drivers() const {
  std::vector<std::string> out;
  for (const auto& path : listPluginExecutables(options_.driverDirectory)) out.push_back(pathText(path.stem()));
  return out;
}

std::expected<std::filesystem::path, std::string> PipeDriverHost::executableOf(std::string_view driver) const {
  for (const auto& path : listPluginExecutables(options_.driverDirectory)) {
    if (pathText(path.stem()) == driver) return path;
  }
  return std::unexpected(std::format("no driver \"{}\" in {}", driver, pathText(options_.driverDirectory)));
}

std::expected<ipc::DeviceList, std::string> PipeDriverHost::listDevices(std::string_view driver,
                                                                          const DriverConnection& connection,
                                                                          std::stop_token end) const {
  auto executable = executableOf(driver);
  if (!executable) return std::unexpected(executable.error());
  return host::listDevices(*executable, options_.onStderrLine, options_.startTimeout, std::string(driver), connection,
                           std::move(end));
}

std::expected<std::unique_ptr<DeviceWatcher>, std::string> PipeDriverHost::watch(
    std::string_view driver, DeviceWatcherEvents events, const DriverConnection& connection, std::stop_token end) const {
  auto executable = executableOf(driver);
  if (!executable) return std::unexpected(executable.error());
  return DeviceWatcher::start(*executable, std::string(driver), options_.onStderrLine, std::move(events),
                              options_.startTimeout, connection, std::move(end));
}

std::expected<std::shared_ptr<PluginConnection>, OpenRefusal> PipeDriverHost::connect(
    std::string_view driver, std::string_view deviceId, const DriverConnection& connection, std::stop_token endWait,
    uint64_t opening) const {
  const std::string id = std::format("{}/{}", driver, deviceId);
  auto executable = executableOf(driver);
  if (!executable) return std::unexpected(OpenRefusal{executable.error()});
  auto process = PluginProcess::start(
      PluginProcessOptions{*executable, driverArguments({"--device", std::string(deviceId)}, connection), id, options_.onStderrLine});
  if (!process) return std::unexpected(OpenRefusal{process.error()});

  PluginEvents events;
  if (options_.onLog) events.onLog = [f = options_.onLog, id](const ipc::LogEvent& e) { f(id, e); };
  if (options_.onFacetEvent) events.onFacetEvent = [f = options_.onFacetEvent, id](const ipc::FacetEvent& e) { f(id, e); };
  if (options_.onClosed) {
    events.onClosed = [f = options_.onClosed, id, opening](std::string_view reason) { f(id, opening, reason); };
  }
  if (options_.onNotice) events.onNotice = [f = options_.onNotice, id](std::string_view text) { f(id, text); };
  if (options_.onDeviceLost) {
    events.onDeviceLost = [f = options_.onDeviceLost, id, opening](std::string_view reason) { f(id, opening, reason); };
  }
  if (options_.onOpenProgress) {
    events.onOpenProgress = [f = options_.onOpenProgress, id](const ipc::OpenProgress& p) { f(id, p); };
  }
  events.onEndedByHost = options_.onEndedByHost;
  auto driverConnection =
      std::make_shared<PluginConnection>(std::move(*process), std::move(events), cpu::WorkPlacement{}, "driver");

  auto reply = [&, &waiting = *driverConnection] {
    const std::stop_callback ends(std::move(endWait), [&waiting] { waiting.endWaits(); });
    return waiting.handshake(driverOffer(), options_.startTimeout);
  }();
  if (!reply) {
    RequestError& error = reply.error();
    const bool answered = error.kind == RequestFailure::Rejected || error.kind == RequestFailure::Refused;
    if (leavesUnanswered(error.kind)) driverConnection->endUnanswering(options_.startTimeout, error.kind);
    std::string why = answered ? std::move(error.message) : driverConnection->closedWords().value_or(error.message);
    return std::unexpected(OpenRefusal{std::move(why), error.unavailable, !answered});
  }
  return driverConnection;
}

}
