/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "bitoscope_driver.h"
#include "device_source.h"
#include "device_watch.h"
#include "ipc_messages.h"

namespace bitoscope::plugin_c_sdk {

using SteadyTime = std::chrono::steady_clock::time_point;

inline constexpr std::chrono::seconds kFirstOtherRetry{2};
inline constexpr std::chrono::seconds kLongestOtherRetry{60};
inline constexpr std::chrono::seconds kFirmwareGracePeriod{5};

class IdentityCache {
 public:
  IdentityCache(const bitoscope_driver& driver, const bitoscope_connection& connection, DeviceSource& source,
                std::function<void()> pauseBeforeBusyIsBelieved = {});
  ~IdentityCache();
  IdentityCache(const IdentityCache&) = delete;
  IdentityCache& operator=(const IdentityCache&) = delete;

  void look(std::span<const SourceDevice> found, SteadyTime now);
  std::vector<ipc::DeviceInfo> entries(SteadyTime now);

  void whenAnswered(std::function<void()> told);
  bool waitNewAnswers(WatchClock& clock, std::chrono::milliseconds limit);
  bool stillAsks() const;

 private:
  enum class Failure { none, busy, noPermission, firmwareLoading, other };

  struct Question;

  struct Known {
    SourceDevice found;
    const Question* asked = nullptr;
    bool answered = false;
    std::optional<AvailabilityCheck> heldElsewhere;
    std::optional<ipc::DeviceInfo> identified;
    Failure failure = Failure::none;
    std::string failureDetail;
    std::chrono::seconds otherRetryDelay{0};
    SteadyTime otherRetryAt{};
    bool checkFoundUnavailable = false;
    bool notSupported = false;
    std::optional<SteadyTime> absentSince;
    ipc::DeviceInfo listed;
  };

  static bool becameBusy(const Known& known, const AvailabilityCheck& checked);
  void takeCheck(Known& known, AvailabilityCheck checked, SteadyTime now);
  bool identifyDue(const Known& known, SteadyTime now) const;
  static bool mayComeBack(const Known& known);
  void ask(Known& known);
  void answer(Question& question);
  void takeAnswers(SteadyTime now);
  void take(Known& known, Question& question, SteadyTime now) const;
  ipc::DeviceInfo entryOf(const Known& known) const;
  ipc::DeviceInfo unavailableEntry(const Known& known, ipc::UnavailableReason reason, const std::string& detail) const;

  const bitoscope_driver& driver_;
  const bitoscope_connection& connection_;
  DeviceSource& source_;
  const std::function<void()> pauseBeforeBusyIsBelieved_;
  std::map<std::string, Known> known_;
  std::vector<std::string> order_;

  mutable std::mutex mutex_;
  std::condition_variable answered_;
  std::function<void()> told_;
  std::vector<std::unique_ptr<Question>> questions_;
};

}
