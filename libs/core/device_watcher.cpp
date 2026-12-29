/*
 * SPDX-License-Identifier: MIT
 */

#include "device_watcher.h"

#include <algorithm>
#include <condition_variable>
#include <format>
#include <new>
#include <utility>
#include <variant>

#include "ipc_frame.h"
#include "memory_exhausted.h"
#include "plugin_connection.h"
#include "wait_guard.h"

namespace bitoscope::host {

namespace {

constexpr std::chrono::milliseconds kStopGrace{2000};
constexpr std::chrono::milliseconds kListAgainLimit{5000};

std::expected<ipc::DeviceList, std::string> readFirstList(PluginLink& link, ipc::FrameReader& reader) {
  const std::string& who = link.name();
  auto frame = reader.next();
  if (!frame) return std::unexpected(brokenOffText(link, "--watch", frame.error()));
  if (!frame->has_value()) return std::unexpected(std::format("{}: --watch wrote no device list; driver {}", who,
                                                              endingText(link)));
  auto envelope = ipc::decodeEnvelope(**frame);
  if (!envelope) {
    return std::unexpected(std::format("{}: protocol error: its --watch output does not decode ({})", who,
                                       envelope.error().message));
  }
  auto* list = std::get_if<ipc::DeviceList>(&envelope->body);
  if (list == nullptr) return std::unexpected(std::format("{}: protocol error: --watch did not start with device list",
                                                          who));
  if (!list->supportsWatch) return std::unexpected(std::format("{}: driver cannot watch for devices (its device list "
                                                               "says so)", who));
  return std::move(*list);
}

}

std::vector<std::string> watchArguments(const DriverConnection& connection) {
  return driverArguments({"--watch"}, connection);
}

std::vector<std::string> driverArguments(std::vector<std::string> modeArguments, const DriverConnection& connection) {
  std::vector<std::string> arguments = std::move(modeArguments);
  const auto add = [&arguments](std::string option, std::string value) {
    arguments.push_back(std::move(option));
    arguments.push_back(std::move(value));
  };
  if (!connection.networkAddress.empty()) add("--network-address", connection.networkAddress);
  if (connection.networkPort) add("--network-port", std::to_string(*connection.networkPort));
  if (!connection.serialPort.empty()) add("--serial-port", connection.serialPort);
  return arguments;
}

std::expected<std::unique_ptr<DeviceWatcher>, std::string> DeviceWatcher::start(std::unique_ptr<PluginLink> link,
                                                                                 DeviceWatcherEvents events,
                                                                                 std::chrono::milliseconds timeout,
                                                                                 std::stop_token end) {
  wait_guard::mayWait("DeviceWatcher::start");
  std::mutex mutex;
  std::condition_variable_any cv;
  bool finished = false;
  bool timedOut = false;
  PluginLink& l = *link;
  std::thread watchdog([&] {
    std::unique_lock lock(mutex);
    if (!cv.wait_for(lock, end, timeout, [&] { return finished; })) {
      timedOut = true;
      lock.unlock();
      l.shutdown(end.stop_requested() ? kStopGrace : std::chrono::milliseconds(0));
    }
  });
  ipc::FrameReader reader(link->fromPlugin());
  auto first = readFirstList(*link, reader);
  {
    std::lock_guard lock(mutex);
    finished = true;
  }
  cv.notify_all();
  watchdog.join();

  if (timedOut) {
    return std::unexpected(std::format("{}: --watch wrote no device list within {}; it was ended", link->name(),
                                       waitedText(timeout)));
  }
  if (!first) {
    link->shutdown(kStopGrace);
    return std::unexpected(first.error());
  }
  if (events.onListed) events.onListed(*first);
  std::unique_ptr<DeviceWatcher> watcher(new DeviceWatcher(std::move(link), std::move(events), std::move(first->devices)));
  watcher->reader_ = std::thread([w = watcher.get()] { w->readLoop(); });
  return watcher;
}

std::expected<std::unique_ptr<DeviceWatcher>, std::string> DeviceWatcher::start(const std::filesystem::path& executable,
                                                                                 std::string name,
                                                                                 StderrLineFn onStderrLine,
                                                                                 DeviceWatcherEvents events,
                                                                                 std::chrono::milliseconds timeout,
                                                                                 const DriverConnection& connection,
                                                                                 std::stop_token end) {
  auto started = PluginProcess::start(
      PluginProcessOptions{executable, watchArguments(connection), std::move(name), std::move(onStderrLine)});
  if (!started) return std::unexpected(started.error());
  return start(std::unique_ptr<PluginLink>(std::move(*started)), std::move(events), timeout, std::move(end));
}

DeviceWatcher::DeviceWatcher(std::unique_ptr<PluginLink> link, DeviceWatcherEvents events,
                             std::vector<ipc::DeviceInfo> devices)
    : link_(std::move(link)), events_(std::move(events)), devices_(std::move(devices)) {}

DeviceWatcher::~DeviceWatcher() { stop(); }

bool DeviceWatcher::stop() {
  {
    std::lock_guard lock(mutex_);
    if (stopping_) return false;
    stopping_ = true;
  }
  wait_guard::mayWait("DeviceWatcher::stop");
  const bool ended = link_->shutdown(kStopGrace);
  if (reader_.joinable()) reader_.join();
  return ended;
}

std::expected<void, std::string> DeviceWatcher::listAgain() {
  auto bytes = ipc::encodeEnvelope(ipc::Envelope{0, ipc::ListAgain{}});
  if (!bytes) return std::unexpected(std::format("{}: list request could not be encoded: {}", link_->name(),
                                                 bytes.error()));
  {
    std::lock_guard lock(mutex_);
    if (stopping_) return std::unexpected(std::format("{}: device watch stopped; list request not sent",
                                                      link_->name()));
  }
  if (auto wrote = writeFrame(*link_, *bytes, std::chrono::steady_clock::now() + kListAgainLimit); !wrote) {
    return std::unexpected(std::format("{}: list request could not be sent: {}", link_->name(), wrote.error().message));
  }
  return {};
}

std::vector<ipc::DeviceInfo> DeviceWatcher::devices() const {
  std::lock_guard lock(mutex_);
  return devices_;
}

void DeviceWatcher::readLoop() {
  Ended ended;
  try {
    ended = readUntilEnded();
  } catch (const std::bad_alloc&) {
    ended = brokenOff(kOutOfMemory);
  } catch (...) {
    ended = brokenOff("reading failed");
  }
  bool report = false;
  {
    std::lock_guard lock(mutex_);
    report = !stopping_;
  }
  if (!report) return;
  link_->shutdown(ended.toldByDriver ? kStopGrace : std::chrono::milliseconds(0));
  if (events_.onEnded) callThoughItMayThrow([&] { events_.onEnded(ended.end); });
}

DeviceWatcher::Ended DeviceWatcher::brokenOff(std::string_view cause) const {
  return Ended{WatchEnd{textOrOutOfMemory([&] {
                          return std::format("{}: device watch ended: {}", link_->name(), cause);
                        }),
                        std::string(cause)}};
}

DeviceWatcher::Ended DeviceWatcher::readUntilEnded() {
  ipc::FrameReader reader(link_->fromPlugin());
  const std::string& who = link_->name();
  for (;;) {
    auto frame = reader.next();
    if (!frame) {
      const std::string cause = frame.error().kind == ipc::FrameErrorKind::truncated
                                    ? std::format("driver {} in middle of message", endingText(*link_))
                                    : std::format("protocol error: {}", frame.error().message);
      return Ended{WatchEnd{std::format("{}: {}", who, cause), cause}};
    }
    if (!frame->has_value()) {
      const std::string cause = std::format("driver {}", endingText(*link_));
      return Ended{WatchEnd{std::format("{}: device watch ended: {}", who, cause), cause}};
    }
    auto envelope = ipc::decodeEnvelope(**frame);
    if (!envelope) {
      const std::string cause = std::format("protocol error: message from --watch does not decode ({})",
                                            envelope.error().message);
      return Ended{WatchEnd{std::format("{}: {}", who, cause), cause}};
    }
    if (const auto* listed = std::get_if<ipc::DeviceListed>(&envelope->body)) {
      bool changed = false;
      {
        std::lock_guard lock(mutex_);
        const auto known = std::ranges::find(devices_, listed->device.id, &ipc::DeviceInfo::id);
        changed = known != devices_.end();
        if (changed) {
          *known = listed->device;
        } else {
          devices_.push_back(listed->device);
        }
      }
      if (changed && events_.onDeviceChanged) {
        events_.onDeviceChanged(listed->device);
      } else if (events_.onDeviceAppeared) {
        events_.onDeviceAppeared(listed->device);
      }
    } else if (const auto* detached = std::get_if<ipc::DeviceDetached>(&envelope->body)) {
      {
        std::lock_guard lock(mutex_);
        std::erase_if(devices_, [&](const ipc::DeviceInfo& d) { return d.id == detached->id; });
      }
      if (events_.onDeviceLost) events_.onDeviceLost(detached->id, detached->reason);
    } else if (const auto* log = std::get_if<ipc::LogEvent>(&envelope->body)) {
      if (events_.onLog) events_.onLog(*log);
    } else if (const auto* failed = std::get_if<ipc::WatchFailed>(&envelope->body)) {
      const std::string cause = failed->reason.empty() ? std::string("driver gave no reason") : failed->reason;
      return Ended{WatchEnd{std::format("{}: device watch stopped: {}", who, cause), cause}, true};
    }
  }
}

}
