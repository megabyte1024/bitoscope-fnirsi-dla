/*
 * SPDX-License-Identifier: MIT
 */

#include "plugin_connection.h"

#include "display_text.h"

#include <algorithm>
#include <format>
#include <new>
#include <utility>
#include <variant>

#include "ipc_frame.h"
#include "memory_exhausted.h"
#include "numbers_as_text.h"
#include "wait_guard.h"

namespace bitoscope::host {

using display_text::withThousands;

namespace {

std::string envelopeKind(const ipc::Body& body) {
  static constexpr const char* kNames[] = {"Handshake",      "HandshakeReply", "FacetCommand",  "FacetReply",
                                           "FacetEvent",     "LogEvent",       "DeviceList",    "DeviceListed",
                                           "DeviceDetached", "Refusal",        "SetProperties", "WatchFailed",
                                           "ListAgain",      "OpenProgress"};
  static_assert(std::size(kNames) == std::variant_size_v<ipc::Body>);
  return kNames[body.index()];
}

}

std::string waitedText(std::chrono::milliseconds waited) {
  constexpr uint64_t kMsPerSecond = 1000;
  const auto ms = static_cast<uint64_t>(waited.count());
  return ms % kMsPerSecond == 0 ? std::format("{} s", withThousands(ms / kMsPerSecond))
                                : std::format("{} ms", withThousands(ms));
}

bool leavesUnanswered(RequestFailure failure) {
  return failure == RequestFailure::TimedOut || failure == RequestFailure::InputClosed;
}

PluginConnection::PluginConnection(std::unique_ptr<PluginLink> link, PluginEvents events, cpu::WorkPlacement reader,
                                   std::string_view kind)
    : link_(std::move(link)), events_(std::move(events)), reader_placement_(std::move(reader)), kind_(kind) {
  reader_ = std::thread([this] { readLoop(); });
}

PluginConnection::~PluginConnection() {
  close();
  if (reader_.joinable()) reader_.join();
}

const std::string& PluginConnection::name() const { return link_->name(); }

std::optional<ipc::DeviceInfo> PluginConnection::device() const {
  std::lock_guard lock(mutex_);
  return device_;
}

std::string PluginConnection::pluginVersion() const {
  std::lock_guard lock(mutex_);
  return pluginVersion_;
}

std::string PluginConnection::named(std::string_view words) const { return std::format("{}: {}", name(), words); }

std::optional<std::string> PluginConnection::closedWords() const {
  std::lock_guard lock(mutex_);
  return closed_;
}

std::optional<std::string> PluginConnection::closedReason() const {
  const auto words = closedWords();
  return words ? std::optional(named(*words)) : std::nullopt;
}

std::optional<std::string> PluginConnection::deviceLostReason() const {
  std::lock_guard lock(mutex_);
  return deviceLost_;
}

bool PluginConnection::waitClosed(std::chrono::milliseconds timeout) const {
  if (timeout > std::chrono::milliseconds::zero()) wait_guard::mayWait("PluginConnection::waitClosed");
  std::unique_lock lock(mutex_);
  return cv_.wait_for(lock, timeout, [this] { return closed_.has_value(); });
}

void PluginConnection::endWaits() { closeWith("closed by host"); }

void PluginConnection::endUnanswering(std::chrono::milliseconds waited, RequestFailure failure) {
  closeWith(failure == RequestFailure::InputClosed
                ? std::format("{} closed its input and was ended", kind_)
                : std::format("{} did not answer within {} and was ended", kind_, waitedText(waited)));
  close();
}

void PluginConnection::close(std::chrono::milliseconds grace) {
  {
    std::lock_guard lock(mutex_);
    if (closing_) return;
    closing_ = true;
  }
  wait_guard::mayWait("PluginConnection::close");
  endWaits();
  if (link_->shutdown(grace) && events_.onEndedByHost) events_.onEndedByHost(name());
}

std::expected<void, RequestError> PluginConnection::send(const ipc::Envelope& envelope, std::string_view what,
                                                         Deadline until) {
  const auto notSent = [&](RequestFailure kind, std::string_view why) {
    return std::unexpected(RequestError{kind, std::format("{}: {} could not be sent: {}", name(), what, why)});
  };
  try {
    auto bytes = ipc::encodeEnvelope(envelope);
    if (!bytes) return notSent(RequestFailure::SendFailed, std::format("message could not be encoded: {}",
                                                                       bytes.error()));
    auto wrote = writeFrame(*link_, *bytes, until);
    if (wrote) return {};
    if (wrote.error().kind == WriteFailure::TimedOut) return notSent(RequestFailure::TimedOut, wrote.error().message);
    if (wrote.error().kind == WriteFailure::Cut) {
      closeWith(std::format("{} stopped reading in middle of {}; it was ended", kind_, what));
      link_->shutdown(std::chrono::milliseconds(0));
    }
    return notSent(RequestFailure::InputClosed, wrote.error().message);
  } catch (const std::bad_alloc&) {
    return notSent(RequestFailure::SendFailed, "out of memory");
  }
}

class PluginConnection::Awaited {
 public:
  explicit Awaited(PluginConnection& connection) : connection_(connection) {}
  ~Awaited() {
    std::lock_guard lock(connection_.mutex_);
    connection_.pending_.erase(id_);
  }
  Awaited(const Awaited&) = delete;
  Awaited& operator=(const Awaited&) = delete;

  uint64_t registerLocked() {
    id_ = connection_.nextId_++;
    connection_.pending_[id_] = &pending;
    return id_;
  }

  Pending pending;

 private:
  PluginConnection& connection_;
  uint64_t id_ = 0;
};

std::expected<ipc::Envelope, RequestError> PluginConnection::request(ipc::Body body, std::string_view what,
                                                                     std::chrono::milliseconds timeout, Wait wait) {
  Deadline until = std::chrono::steady_clock::now() + timeout;
  Awaited awaited(*this);
  Pending& pending = awaited.pending;
  uint64_t id = 0;
  {
    std::lock_guard lock(mutex_);
    if (closed_) return std::unexpected(RequestError{RequestFailure::Closed, named(*closed_)});
    id = awaited.registerLocked();
  }

  if (auto sent = send(ipc::Envelope{id, std::move(body)}, what, until); !sent) {
    std::unique_lock lock(mutex_);
    if (pending.done) return std::move(pending.result);
    if (sent.error().kind == RequestFailure::TimedOut) {
      lock.unlock();
      if (events_.onNotice) events_.onNotice(sent.error().message);
      return std::unexpected(std::move(sent.error()));
    }
    cv_.wait_for(lock, (std::min)(timeout, kExitWait), [this] { return closed_.has_value(); });
    if (closed_) return std::unexpected(RequestError{RequestFailure::Closed, named(*closed_)});
    return std::unexpected(std::move(sent.error()));
  }

  const bool restarts = wait == Wait::restartedByOpenProgress;
  std::unique_lock lock(mutex_);
  uint64_t reports = openProgressReports_;
  while (cv_.wait_until(lock, until, [&] { return pending.done || (restarts && openProgressReports_ != reports); })) {
    if (pending.done) return std::move(pending.result);
    reports = openProgressReports_;
    until = std::chrono::steady_clock::now() + timeout;
  }
  lock.unlock();
  RequestError unanswered = noAnswer(what, id, timeout);
  if (events_.onNotice) events_.onNotice(unanswered.message);
  return std::unexpected(std::move(unanswered));
}

RequestError PluginConnection::noAnswer(std::string_view what, uint64_t id, std::chrono::milliseconds waited) const {
  return RequestError{RequestFailure::TimedOut, std::format("{}: no answer to {} (request {}) within {}", name(), what,
                                                            id, waitedText(waited))};
}

std::expected<ipc::HandshakeReply, RequestError> PluginConnection::handshake(const HandshakeOffer& offer,
                                                                             std::chrono::milliseconds timeout) {
  wait_guard::mayWait("PluginConnection::handshake");
  {
    std::lock_guard lock(mutex_);
    handshaking_ = true;
  }
  auto answer = request(ipc::Handshake{offer.minMajor, offer.maxMajor, offer.minor, offer.facets}, "handshake",
                        timeout, Wait::restartedByOpenProgress);
  {
    std::lock_guard lock(mutex_);
    handshaking_ = false;
  }
  if (!answer) return std::unexpected(std::move(answer.error()));
  if (auto* refusal = std::get_if<ipc::Refusal>(&answer->body)) {
    return std::unexpected(
        RequestError{RequestFailure::Refused, std::format("{} refused handshake: {}", name(), refusal->message)});
  }
  auto* reply = std::get_if<ipc::HandshakeReply>(&answer->body);
  if (reply == nullptr) {
    return std::unexpected(RequestError{
        RequestFailure::Unexpected, std::format("{} answered handshake with {}", name(), envelopeKind(answer->body))});
  }
  if (!reply->accepted) {
    return std::unexpected(RequestError{
        RequestFailure::Rejected,
        reply->message.empty() ? std::format("{} refused handshake without giving reason", name()) : reply->message, {},
        reply->unavailable});
  }
  if (!reply->abbreviations.empty()) {
    std::vector<display_text::Abbreviation> usable;
    for (const ipc::Abbreviation& a : reply->abbreviations) {
      const display_text::Abbreviation entry{a.upper, a.shown, a.alsoWord};
      if (const auto problem = display_text::problemWith(entry)) {
        if (events_.onLog) {
          events_.onLog(ipc::LogEvent{ipc::LogLevel::warning,
                                      std::format("{} declares abbreviation that cannot be used: {}", name(), *problem),
                                      "handshake"});
        }
        continue;
      }
      usable.push_back(entry);
    }
    display_text::addAbbreviations(usable);
  }
  return std::move(*reply);
}

std::expected<ipc::Bytes, RequestError> PluginConnection::command(std::string_view facet,
                                                                  std::span<const uint8_t> payload,
                                                                  std::chrono::milliseconds timeout) {
  wait_guard::mayWait("PluginConnection::command");
  {
    std::lock_guard lock(mutex_);
    if (closed_) return std::unexpected(RequestError{RequestFailure::Closed, named(*closed_)});
    if (!device_) {
      return std::unexpected(
          RequestError{RequestFailure::NotReady, std::format("{}: no handshake yet: session starts with handshake",
                                                             name())});
    }
  }
  const std::string what = std::format("{} command", facet);
  auto answer = request(ipc::FacetCommand{std::string(facet), ipc::Bytes(payload.begin(), payload.end())}, what, timeout);
  if (!answer) return std::unexpected(std::move(answer.error()));
  if (auto* refusal = std::get_if<ipc::Refusal>(&answer->body)) {
    const std::string why =
        refusal->message.empty() ? std::format("{} refused {} without reason", name(), what) : refusal->message;
    return std::unexpected(RequestError{RequestFailure::Refused, why});
  }
  auto* reply = std::get_if<ipc::FacetReply>(&answer->body);
  if (reply == nullptr) {
    return std::unexpected(
        RequestError{RequestFailure::Unexpected, std::format("{} answered {} with {}", name(), what,
                                                             envelopeKind(answer->body))});
  }
  if (!reply->ok) {
    return std::unexpected(RequestError{
        RequestFailure::Rejected, reply->message.empty() ? std::format("{} rejected {} without reason", name(), what)
                                                         : reply->message});
  }
  return std::move(reply->payload);
}

std::expected<void, RequestError> PluginConnection::takesProperties(std::string_view facet) const {
  std::lock_guard lock(mutex_);
  if (closed_) return std::unexpected(RequestError{RequestFailure::Closed, named(*closed_)});
  if (!device_) {
    return std::unexpected(
        RequestError{RequestFailure::NotReady, std::format("{}: no handshake yet: session starts with handshake",
                                                           name())});
  }
  bool listed = false;
  for (const ipc::FacetInfo& info : device_->facets) {
    if (info.name == facet) {
      listed = !info.properties.empty();
      break;
    }
  }
  if (!listed) {
    return std::unexpected(RequestError{RequestFailure::NoProperties,
                                        std::format("{}: facet '{}' lists no properties: nothing was sent", name(),
                                                    facet)});
  }
  return {};
}

std::expected<void, RequestError> PluginConnection::propertiesAnswer(std::expected<ipc::Envelope, RequestError> answer,
                                                                     const std::string& what) const {
  if (!answer) return std::unexpected(std::move(answer.error()));
  if (auto* refusal = std::get_if<ipc::Refusal>(&answer->body)) {
    const std::string why =
        refusal->message.empty() ? std::format("{} refused {} without reason", name(), what) : refusal->message;
    return std::unexpected(RequestError{RequestFailure::Refused, why});
  }
  auto* reply = std::get_if<ipc::FacetReply>(&answer->body);
  if (reply == nullptr) {
    return std::unexpected(
        RequestError{RequestFailure::Unexpected, std::format("{} answered {} with {}", name(), what,
                                                             envelopeKind(answer->body))});
  }
  if (!reply->ok) {
    return std::unexpected(RequestError{
        RequestFailure::Rejected,
        reply->message.empty() ? std::format("{} rejected {} without reason", name(), what) : reply->message,
        reply->refusedProperty});
  }
  return {};
}

std::expected<void, RequestError> PluginConnection::setProperties(std::string_view facet,
                                                                   const std::vector<ipc::props::PropertyValue>& values,
                                                                   std::chrono::milliseconds timeout) {
  wait_guard::mayWait("PluginConnection::setProperties");
  if (auto takes = takesProperties(facet); !takes) return takes;
  const std::string what = std::format("setProperties for {}", facet);
  return propertiesAnswer(request(ipc::props::SetProperties{std::string(facet), values}, what, timeout), what);
}

uint64_t PluginConnection::postProperties(std::string_view facet, const std::vector<ipc::props::PropertyValue>& values,
                                          PropertiesAnswered answered) {
  if (auto takes = takesProperties(facet); !takes) {
    answered(std::move(takes));
    return 0;
  }
  const std::string what = std::format("setProperties for {}", facet);
  uint64_t id = 0;
  {
    std::lock_guard lock(mutex_);
    id = nextId_++;
    posted_[id] = Posted{what, [this, what, answered = std::move(answered)](std::expected<ipc::Envelope, RequestError> answer) {
                           answered(propertiesAnswer(std::move(answer), what));
                         }};
  }
  const Deadline until = std::chrono::steady_clock::now() + kDefaultRequestTimeout;
  const auto sent = send(ipc::Envelope{id, ipc::props::SetProperties{std::string(facet), values}}, what, until);
  if (!sent && !leavesUnanswered(sent.error().kind)) {
    complete(id, std::unexpected(sent.error()));
    return 0;
  }
  return id;
}

std::optional<RequestError> PluginConnection::giveUp(uint64_t request, std::chrono::milliseconds waited) {
  std::unique_lock lock(mutex_);
  const auto it = posted_.find(request);
  if (it == posted_.end()) return std::nullopt;
  RequestError error = noAnswer(it->second.what, request, waited);
  posted_.erase(it);
  lock.unlock();
  if (events_.onNotice) events_.onNotice(error.message);
  return error;
}

bool PluginConnection::complete(uint64_t id, std::expected<ipc::Envelope, RequestError> result) {
  std::optional<Posted> posted;
  {
    std::lock_guard lock(mutex_);
    if (auto it = pending_.find(id); it != pending_.end()) {
      it->second->result = std::move(result);
      it->second->done = true;
      pending_.erase(it);
    } else if (auto answered = posted_.find(id); answered != posted_.end()) {
      posted = std::move(answered->second);
      posted_.erase(answered);
    } else {
      return false;
    }
  }
  if (posted) {
    posted->answered(std::move(result));
  } else {
    cv_.notify_all();
  }
  return true;
}

RequestError PluginConnection::closedError() const {
  return RequestError{RequestFailure::Closed, textOrOutOfMemory([this] { return named(*closed_); })};
}

std::map<uint64_t, PluginConnection::Posted>::node_type PluginConnection::takePosted() {
  const std::lock_guard lock(mutex_);
  return posted_.empty() ? std::map<uint64_t, Posted>::node_type() : posted_.extract(posted_.begin());
}

void PluginConnection::closeWith(std::string reason) noexcept {
  {
    std::lock_guard lock(mutex_);
    if (closed_) return;
    closed_ = std::move(reason);
    for (auto& [id, pending] : pending_) {
      pending->result = std::unexpected(closedError());
      pending->done = true;
    }
    pending_.clear();
  }
  cv_.notify_all();
  while (auto posted = takePosted()) {
    callThoughItMayThrow([&] { posted.mapped().answered(std::unexpected(closedError())); });
  }
  if (events_.onClosed) callThoughItMayThrow([&] { events_.onClosed(*closed_); });
}

std::string PluginConnection::endedWords(std::string_view detail) {
  const std::optional<int> code = link_->waitForExit(kExitWait);
  if (!code) {
    link_->shutdown(std::chrono::milliseconds(0));
    return std::format("{} closed its output without exiting{}; it was ended", kind_, detail);
  }
  return std::format("{} {}{}", kind_, exitText(*code), detail);
}

void PluginConnection::notice(std::string text) {
  if (events_.onNotice) events_.onNotice(std::format("{}: {}", name(), text));
}

void PluginConnection::readLoop() {
  std::string why;
  try {
    return readMessages();
  } catch (const std::bad_alloc&) {
    why = kOutOfMemory;
  } catch (...) {
    why = "reading failed";
  }
  closeWith(std::move(why));
  link_->shutdown(kShutdownGrace);
}

void PluginConnection::readMessages() {
  if (!reader_placement_.asksNothing()) {
    if (auto placed = cpu::applyToThisThread(reader_placement_); !placed) {
      notice(std::format("reader thread: {}", placed.error()));
    }
  }
  ipc::FrameReader reader(link_->fromPlugin());
  for (;;) {
    auto frame = reader.next();
    if (!frame) {
      const ipc::FrameError& error = frame.error();
      if (error.kind == ipc::FrameErrorKind::truncated) {
        closeWith(endedWords(" in middle of message"));
      } else if (error.kind == ipc::FrameErrorKind::streamFailed) {
        closeWith(endedWords(std::format(" ({})", error.message)));
      } else {
        closeWith(std::format("protocol error: {}'s output is not plugin protocol ({})", kind_, error.message));
        link_->shutdown(kShutdownGrace);
      }
      return;
    }
    if (!frame->has_value()) {
      closeWith(endedWords(""));
      return;
    }
    auto envelope = ipc::decodeEnvelope(**frame);
    if (!envelope) {
      const ipc::DecodeError& error = envelope.error();
      if (error.kind == ipc::DecodeErrorKind::unknownMember) {
        const uint64_t id = error.requestId.value_or(0);
        const std::string what = std::format("message this host does not know (envelope member {}; plugin is newer)",
                                             error.member);
        if (id != 0 && complete(id, std::unexpected(RequestError{RequestFailure::Unexpected,
                                                                 std::format("{} answered with {}", name(), what)}))) {
          continue;
        }
        notice(std::format("skipped {}", what));
        continue;
      }
      closeWith(std::format("protocol error: {} wrote message that does not decode ({})", kind_, error.message));
      link_->shutdown(kShutdownGrace);
      return;
    }
    dispatch(std::move(*envelope));
  }
}

void PluginConnection::dispatch(ipc::Envelope envelope) {
  const uint64_t id = envelope.requestId;
  std::visit(
      [&](auto& body) {
        using T = std::decay_t<decltype(body)>;
        if constexpr (std::is_same_v<T, ipc::HandshakeReply> || std::is_same_v<T, ipc::FacetReply>) {
          if constexpr (std::is_same_v<T, ipc::HandshakeReply>) {
            std::lock_guard lock(mutex_);
            if (body.accepted && pending_.count(id) != 0) {
              device_ = body.device;
              pluginVersion_ = body.pluginVersion;
            }
          }
          if (!complete(id, std::move(envelope))) {
            notice(std::format("answer to request {}, which nothing waits for (it timed out)", id));
          }
        } else if constexpr (std::is_same_v<T, ipc::Refusal>) {
          const std::string message = body.message;
          if (id == 0 || !complete(id, std::move(envelope))) {
            notice(std::format("plugin refused message{}: {}",
                               id == 0 ? std::string() : std::format(" (request {})", id), message));
          }
        } else if constexpr (std::is_same_v<T, ipc::OpenProgress>) {
          bool handshaking = false;
          {
            std::lock_guard lock(mutex_);
            handshaking = handshaking_;
            if (handshaking) ++openProgressReports_;
          }
          cv_.notify_all();
          if (!handshaking) {
            notice(std::format("skipped open progress outside handshake: {}", body.detail));
          } else if (events_.onOpenProgress) {
            events_.onOpenProgress(body);
          }
        } else if constexpr (std::is_same_v<T, ipc::LogEvent>) {
          if (events_.onLog) events_.onLog(body);
        } else if constexpr (std::is_same_v<T, ipc::FacetEvent>) {
          if (events_.onFacetEvent) events_.onFacetEvent(body);
        } else if constexpr (std::is_same_v<T, ipc::DeviceListed>) {
          if (events_.onDeviceListed) events_.onDeviceListed(body);
        } else if constexpr (std::is_same_v<T, ipc::DeviceDetached>) {
          bool lost = false;
          {
            std::lock_guard lock(mutex_);
            if (device_ && device_->id == body.id && !deviceLost_) {
              deviceLost_ = body.reason;
              lost = true;
            }
          }
          if (lost && events_.onDeviceLost) events_.onDeviceLost(body.reason);
          if (events_.onDeviceDetached) events_.onDeviceDetached(body);
        } else if constexpr (std::is_same_v<T, ipc::Handshake> || std::is_same_v<T, ipc::FacetCommand> ||
                             std::is_same_v<T, ipc::props::SetProperties>) {
          const Deadline until = std::chrono::steady_clock::now() + kDefaultRequestTimeout;
          if (auto sent = send(ipc::Envelope{id, ipc::Refusal{"host does not take requests"}}, "refusal", until);
              !sent) {
            notice(std::format("request from plugin could not be refused: {}", sent.error().message));
          }
        } else {
          notice(std::format("skipped unexpected {}", envelopeKind(envelope.body)));
        }
      },
      envelope.body);
}

}
