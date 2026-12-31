/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "device_source.h"
#include "frame_output.h"
#include "ipc_byte_stream.h"
#include "ipc_messages.h"

namespace bitoscope::plugin_c_sdk {

std::vector<ipc::PluginMessage> entryChanges(const std::vector<ipc::DeviceInfo>& before,
                                        const std::vector<ipc::DeviceInfo>& after);

struct WatchTiming {
  std::chrono::milliseconds settleAfterLastNotice{250};
  std::chrono::milliseconds recheckAfterChangeList{1500};
};

inline constexpr std::chrono::seconds kListAgainMergeWindow{1};

class WatchClock {
 public:
  virtual ~WatchClock() = default;
  virtual std::chrono::steady_clock::time_point now() const = 0;
  virtual void wait(std::unique_lock<std::mutex>& lock, std::condition_variable& woken,
                    std::optional<std::chrono::steady_clock::time_point> until) = 0;
};

WatchClock& steadyWatchClock();

struct WatchedDevices {
  std::function<std::expected<std::vector<ipc::DeviceInfo>, std::string>()> look;
  std::function<std::vector<ipc::DeviceInfo>()> known;
  std::function<void(std::function<void()> told)> whenAnswered;
};

struct WatchReport {
  std::string driverName;
  std::string pluginVersion;
};

int runWatch(ipc::ByteSource& in, FrameOutput& out, const WatchedDevices& devices, ChangeNotices& notices,
             WatchTiming timing, const WatchReport& report = {},
             WatchClock& clock = steadyWatchClock());

}
