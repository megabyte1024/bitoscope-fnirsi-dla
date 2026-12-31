/*
 * SPDX-License-Identifier: MIT
 */

#include "identity_cache.h"

#include <algorithm>
#include <format>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

#include "driver_calls.h"
#include "plugin_session.h"

namespace bitoscope::plugin_c_sdk {

struct IdentityCache::Question {
  explicit Question(const SourceDevice& device) : found(device), description(device.id) {}

  const SourceDevice found;
  DeviceDescription description;
  Attempt attempt;
  bool done = false;
  bool waitedFor = false;
  std::thread thread;
};

IdentityCache::IdentityCache(const bitoscope_driver& driver, const bitoscope_connection& connection,
                             DeviceSource& source, std::function<void()> pauseBeforeBusyIsBelieved)
    : driver_(driver),
      connection_(connection),
      source_(source),
      pauseBeforeBusyIsBelieved_(std::move(pauseBeforeBusyIsBelieved)) {}

IdentityCache::~IdentityCache() {
  for (const auto& question : questions_) {
    if (question->thread.joinable()) question->thread.join();
  }
}

void IdentityCache::whenAnswered(std::function<void()> told) {
  std::lock_guard lock(mutex_);
  told_ = std::move(told);
}

bool IdentityCache::waitNewAnswers(WatchClock& clock, std::chrono::milliseconds limit) {
  const auto waiting = [this] {
    return std::ranges::any_of(questions_, [](const auto& question) { return !question->done && !question->waitedFor; });
  };
  const SteadyTime until = clock.now() + limit;
  std::unique_lock lock(mutex_);
  while (waiting() && clock.now() < until) clock.wait(lock, answered_, until);
  const bool allAnswered = !waiting();
  for (const auto& question : questions_) question->waitedFor = true;
  return allAnswered;
}

bool IdentityCache::stillAsks() const {
  const std::lock_guard lock(mutex_);
  return std::ranges::any_of(questions_, [](const auto& question) { return !question->done; });
}

bool IdentityCache::becameBusy(const Known& known, const AvailabilityCheck& checked) {
  const bool wasBusy = known.heldElsewhere && known.heldElsewhere->availability == Availability::busy;
  return checked.availability == Availability::busy && !wasBusy;
}

void IdentityCache::takeCheck(Known& known, AvailabilityCheck checked, SteadyTime now) {
  if (checked.availability != Availability::free) {
    known.checkFoundUnavailable = true;
    known.heldElsewhere = std::move(checked);
    return;
  }
  known.heldElsewhere.reset();
  if (identifyDue(known, now)) ask(known);
}

void IdentityCache::look(std::span<const SourceDevice> found, SteadyTime now) {
  takeAnswers(now);
  order_.clear();
  std::vector<Known*> askedAgain;
  std::set<std::string> present;
  for (const SourceDevice& located : found) {
    present.insert(located.id);
    order_.push_back(located.id);
    auto known = known_.find(located.id);
    if (known != known_.end() &&
        (known->second.absentSince || known->second.found.appearanceKey != located.appearanceKey)) {
      known_.erase(known);
      known = known_.end();
    }
    if (known == known_.end()) known = known_.emplace(located.id, Known{}).first;
    Known& device = known->second;
    device.found = located;
    const bool held_by_this_driver = device.asked != nullptr;
    if (device.notSupported || held_by_this_driver) continue;
    AvailabilityCheck checked = source_.check(located);
    if (pauseBeforeBusyIsBelieved_ && becameBusy(device, checked)) {
      askedAgain.push_back(&device);
    } else {
      takeCheck(device, std::move(checked), now);
    }
  }
  if (!askedAgain.empty()) pauseBeforeBusyIsBelieved_();
  for (Known* const device : askedAgain) takeCheck(*device, source_.check(device->found), now);

  for (auto known = known_.begin(); known != known_.end();) {
    Known& device = known->second;
    if (present.contains(known->first)) {
      ++known;
      continue;
    }
    if (!device.absentSince) device.absentSince = now;
    if (!mayComeBack(device) || now - *device.absentSince >= kFirmwareGracePeriod) {
      known = known_.erase(known);
      continue;
    }
    order_.push_back(known->first);
    ++known;
  }
}

std::vector<ipc::DeviceInfo> IdentityCache::entries(SteadyTime now) {
  takeAnswers(now);
  std::vector<ipc::DeviceInfo> out;
  for (const std::string& id : order_) {
    Known& device = known_.at(id);
    if (device.notSupported || (device.absentSince && !mayComeBack(device))) continue;
    if (!device.absentSince) device.listed = entryOf(device);
    out.push_back(device.listed);
  }
  return out;
}

ipc::DeviceInfo IdentityCache::entryOf(const Known& known) const {
  if (known.heldElsewhere) {
    return unavailableEntry(known, reasonOfCheck(known.heldElsewhere->availability), known.heldElsewhere->detail);
  }
  if (known.asked != nullptr) {
    return known.answered ? known.listed : unavailableEntry(known, ipc::UnavailableReason::noAnswerYet, {});
  }
  switch (known.failure) {
    case Failure::busy:
      return unavailableEntry(known, ipc::UnavailableReason::busy, known.failureDetail);
    case Failure::noPermission:
      return unavailableEntry(known, ipc::UnavailableReason::noPermission, known.failureDetail);
    case Failure::firmwareLoading:
      return unavailableEntry(known, ipc::UnavailableReason::firmwareLoading, known.failureDetail);
    case Failure::none:
      if (known.identified) return *known.identified;
      break;
    case Failure::other:
      break;
  }
  return unavailableEntry(known, ipc::UnavailableReason::other, known.failureDetail);
}

bool IdentityCache::mayComeBack(const Known& known) {
  return known.asked != nullptr || known.failure == Failure::firmwareLoading;
}

bool IdentityCache::identifyDue(const Known& known, SteadyTime now) const {
  switch (known.failure) {
    case Failure::noPermission:
    case Failure::firmwareLoading:
      return false;
    case Failure::other:
      return now >= known.otherRetryAt;
    case Failure::busy:
      return true;
    case Failure::none:
      break;
  }
  return !known.identified || known.checkFoundUnavailable;
}

void IdentityCache::ask(Known& known) {
  known.checkFoundUnavailable = false;
  auto question = std::make_unique<Question>(known.found);
  {
    std::lock_guard lock(mutex_);
    questions_.reserve(questions_.size() + 1);
  }
  try {
    question->thread = std::thread([this, asked = question.get()] { answer(*asked); });
  } catch (const std::system_error& error) {
    question->attempt = Attempt{BITOSCOPE_ERROR, std::format("system gives no thread to ask device: {}", error.what())};
    question->done = true;
  }
  known.asked = question.get();
  std::lock_guard lock(mutex_);
  questions_.push_back(std::move(question));
}

void IdentityCache::answer(Question& question) {
  const GivenDevice given(question.found, connection_);
  Attempt attempt = callIdentify(driver_, given.get(), question.description.device());
  std::function<void()> told;
  {
    std::lock_guard lock(mutex_);
    question.attempt = std::move(attempt);
    question.done = true;
    told = told_;
  }
  answered_.notify_all();
  if (told) told();
}

void IdentityCache::takeAnswers(SteadyTime now) {
  std::vector<std::unique_ptr<Question>> done;
  {
    std::lock_guard lock(mutex_);
    const auto open = std::ranges::stable_partition(questions_, [](const auto& question) { return !question->done; });
    done.assign(std::make_move_iterator(open.begin()), std::make_move_iterator(open.end()));
    questions_.erase(open.begin(), open.end());
  }
  for (const auto& question : done) {
    if (question->thread.joinable()) question->thread.join();
    const auto known = known_.find(question->found.id);
    if (known != known_.end() && known->second.asked == question.get()) take(known->second, *question, now);
  }
}

void IdentityCache::take(Known& known, Question& question, SteadyTime now) const {
  known.asked = nullptr;
  known.answered = true;
  known.failureDetail.clear();
  Attempt& attempt = question.attempt;
  if (attempt.status == BITOSCOPE_OK) {
    ipc::DeviceInfo described = question.description.info(genericNameOf(driver_, known.found));
    described.identified = true;
    known.identified = std::move(described);
    known.failure = Failure::none;
    known.otherRetryDelay = std::chrono::seconds{0};
    return;
  }
  switch (attempt.status) {
    case BITOSCOPE_NOT_SUPPORTED:
      known.notSupported = true;
      logLine(ipc::LogLevel::info, std::format(
          "device \"{}\" is not supported by this driver{}; it is not listed", known.found.id,
          attempt.text.empty() ? std::string() : std::format(": {}", attempt.text)));
      return;
    case BITOSCOPE_BUSY:
      known.failure = Failure::busy;
      return;
    case BITOSCOPE_NO_PERMISSION:
      known.failure = Failure::noPermission;
      return;
    case BITOSCOPE_FIRMWARE_LOADING:
      known.failure = Failure::firmwareLoading;
      return;
    default:
      break;
  }
  known.failure = Failure::other;
  known.failureDetail = attempt.text.empty()
                            ? std::format("driver's identify function returned {}", attempt.status)
                            : std::move(attempt.text);
  known.otherRetryDelay = known.otherRetryDelay == std::chrono::seconds{0}
                              ? kFirstOtherRetry
                              : (std::min)(known.otherRetryDelay * 2, std::chrono::seconds{kLongestOtherRetry});
  known.otherRetryAt = now + known.otherRetryDelay;
}

ipc::DeviceInfo IdentityCache::unavailableEntry(const Known& known, ipc::UnavailableReason reason,
                                                const std::string& detail) const {
  ipc::DeviceInfo info;
  if (known.identified) {
    info = *known.identified;
  } else {
    info.id = known.found.id;
    info.name = genericNameOf(driver_, known.found);
  }
  info.unavailable = reason;
  info.unavailableDetail = detail;
  return info;
}

}
