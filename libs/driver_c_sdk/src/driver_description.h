/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bitoscope_driver.h"
#include "device_source.h"
#include "device_watch.h"
#include "driver_calls.h"
#include "frame_output.h"
#include "ipc_byte_stream.h"
#include "ipc_protocol_version.h"
#include "ipc_time_limits.h"

namespace bitoscope::plugin_c_sdk {

inline constexpr std::chrono::milliseconds kBusyRetryDelay{200};
inline constexpr std::chrono::milliseconds kReenumerationPoll{100};
inline constexpr std::chrono::milliseconds kReenumerationLimit{4000};
inline constexpr std::chrono::milliseconds kFirstAnswerLimit{300};
inline constexpr std::chrono::milliseconds kRestOfListTakes{10'000};
inline constexpr std::chrono::milliseconds kListAnswerLimit = ipc::kStartLimit - kRestOfListTakes;

static_assert(ipc::kStartLimit == std::chrono::milliseconds(BITOSCOPE_START_LIMIT_MS));
static_assert(ipc::kAnswerLimit == std::chrono::milliseconds(BITOSCOPE_ANSWER_LIMIT_MS));
static_assert(BITOSCOPE_STOP_LIMIT_MS < BITOSCOPE_ANSWER_LIMIT_MS);

using RetrySleep = std::function<void(std::chrono::milliseconds delay)>;
using DeviceSourceFactory = std::function<std::unique_ptr<DeviceSource>(const bitoscope_driver& driver,
                                                                        const bitoscope_connection& connection)>;

struct DriverRunOptions {
  uint32_t minProtocolMajor = ipc::kProtocolMajor;
  uint32_t maxProtocolMajor = ipc::kProtocolMajor;
  DeviceSourceFactory deviceSource;
  std::chrono::milliseconds busyRetryDelay = kBusyRetryDelay;
  RetrySleep sleep;
  WatchClock* clock = nullptr;
  WatchTiming watchTiming;
  std::chrono::milliseconds firstAnswerLimit = kFirstAnswerLimit;
  std::chrono::milliseconds listAnswerLimit = kListAnswerLimit;
  std::function<void(int exit)> endProcess;
};

std::expected<void, std::string> checkDriverDescription(const bitoscope_driver& driver);

std::unique_ptr<DeviceSource> deviceSourceFor(const bitoscope_driver& driver, const bitoscope_connection& connection,
                                              const DriverRunOptions& options);

std::expected<void, std::string> reportProgress(bitoscope_progress& progress, int code, std::string_view detail);

int runDriver(std::span<const std::string> args, ipc::ByteSource& in, ipc::ByteSink& out,
              const bitoscope_driver& driver, const DriverRunOptions& options = {});

}
