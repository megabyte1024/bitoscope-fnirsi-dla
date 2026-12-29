/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ipc_messages.h"
#include "ipc_protocol_version.h"
#include "ipc_time_limits.h"
#include "plugin_link.h"
#include "work_placement.h"

namespace bitoscope::host {

inline constexpr std::chrono::milliseconds kDefaultRequestTimeout = ipc::kAnswerLimit;
inline constexpr std::chrono::milliseconds kExitWait{2000};

enum class RequestFailure {
  NotReady,
  Closed,
  TimedOut,
  Rejected,
  Refused,
  SendFailed,
  InputClosed,
  Unexpected,
  NoProperties,
};

bool leavesUnanswered(RequestFailure failure);
std::string waitedText(std::chrono::milliseconds waited);

struct RequestError {
  RequestFailure kind = RequestFailure::Closed;
  std::string message;
  std::string property{};
  ipc::UnavailableReason unavailable = ipc::UnavailableReason::none;
};

struct HandshakeOffer {
  uint32_t minMajor = ipc::kProtocolMajor;
  uint32_t maxMajor = ipc::kProtocolMajor;
  uint32_t minor = ipc::kProtocolMinor;
  std::vector<ipc::FacetRequest> facets;
};

struct PluginEvents {
  std::function<void(const ipc::LogEvent&)> onLog;
  std::function<void(const ipc::FacetEvent&)> onFacetEvent;
  std::function<void(const ipc::DeviceListed&)> onDeviceListed;
  std::function<void(const ipc::DeviceDetached&)> onDeviceDetached;
  std::function<void(std::string_view reason)> onDeviceLost;
  std::function<void(std::string_view words)> onClosed;
  std::function<void(std::string_view notice)> onNotice;
  std::function<void(std::string_view plugin)> onEndedByHost;
  std::function<void(const ipc::OpenProgress&)> onOpenProgress;
};

class PluginConnection {
 public:
  PluginConnection(std::unique_ptr<PluginLink> link, PluginEvents events, cpu::WorkPlacement reader = {},
                   std::string_view kind = "plugin");
  ~PluginConnection();
  PluginConnection(const PluginConnection&) = delete;
  PluginConnection& operator=(const PluginConnection&) = delete;

  std::expected<ipc::HandshakeReply, RequestError> handshake(const HandshakeOffer& offer,
                                                             std::chrono::milliseconds timeout = kDefaultRequestTimeout);

  std::expected<ipc::Bytes, RequestError> command(std::string_view facet, std::span<const uint8_t> payload,
                                                  std::chrono::milliseconds timeout = kDefaultRequestTimeout);

  std::expected<void, RequestError> setProperties(std::string_view facet, const std::vector<ipc::props::PropertyValue>& values,
                                                  std::chrono::milliseconds timeout = kDefaultRequestTimeout);

  using PropertiesAnswered = std::function<void(std::expected<void, RequestError> answer)>;
  uint64_t postProperties(std::string_view facet, const std::vector<ipc::props::PropertyValue>& values,
                          PropertiesAnswered answered);
  std::optional<RequestError> giveUp(uint64_t request, std::chrono::milliseconds waited = kDefaultRequestTimeout);

  void endWaits();
  void endUnanswering(std::chrono::milliseconds waited, RequestFailure failure = RequestFailure::TimedOut);
  void close(std::chrono::milliseconds grace = kShutdownGrace);

  const std::string& name() const;
  std::optional<ipc::DeviceInfo> device() const;
  std::string pluginVersion() const;
  std::optional<std::string> closedReason() const;
  std::optional<std::string> closedWords() const;
  std::optional<std::string> deviceLostReason() const;
  bool waitClosed(std::chrono::milliseconds timeout) const;

 private:
  struct Pending {
    bool done = false;
    std::expected<ipc::Envelope, RequestError> result = std::unexpected(RequestError{});
  };
  class Awaited;

  struct Posted {
    std::string what;
    std::function<void(std::expected<ipc::Envelope, RequestError>)> answered;
  };

  enum class Wait { fixed, restartedByOpenProgress };

  std::expected<void, RequestError> takesProperties(std::string_view facet) const;
  std::expected<void, RequestError> propertiesAnswer(std::expected<ipc::Envelope, RequestError> answer,
                                                     const std::string& what) const;
  RequestError noAnswer(std::string_view what, uint64_t id, std::chrono::milliseconds waited) const;

  std::expected<ipc::Envelope, RequestError> request(ipc::Body body, std::string_view what,
                                                     std::chrono::milliseconds timeout, Wait wait = Wait::fixed);
  void readLoop();
  void readMessages();
  void dispatch(ipc::Envelope envelope);
  bool complete(uint64_t id, std::expected<ipc::Envelope, RequestError> result);
  void closeWith(std::string reason) noexcept;
  RequestError closedError() const;
  std::map<uint64_t, Posted>::node_type takePosted();
  std::string endedWords(std::string_view detail);
  std::string named(std::string_view words) const;
  void notice(std::string text);
  std::expected<void, RequestError> send(const ipc::Envelope& envelope, std::string_view what, Deadline until);

  std::unique_ptr<PluginLink> link_;
  PluginEvents events_;
  cpu::WorkPlacement reader_placement_;
  const std::string kind_;

  mutable std::mutex mutex_;
  mutable std::condition_variable cv_;
  std::map<uint64_t, Pending*> pending_;
  std::map<uint64_t, Posted> posted_;
  uint64_t nextId_ = 1;
  std::optional<std::string> closed_;
  std::optional<ipc::DeviceInfo> device_;
  std::string pluginVersion_;
  std::optional<std::string> deviceLost_;
  bool closing_ = false;
  bool handshaking_ = false;
  uint64_t openProgressReports_ = 0;

  std::thread reader_;
};

}
