/*
 * SPDX-License-Identifier: MIT
 */

#include "connection_link.h"

#include <format>
#include <utility>
#include <vector>

#include "ipc_firmware_update.h"

namespace bitoscope::host {

namespace {

RequestError inWords(const PluginConnection& connection, RequestError error) {
  const bool noAnswer = error.kind == RequestFailure::Closed || error.kind == RequestFailure::SendFailed ||
                        leavesUnanswered(error.kind);
  if (!noAnswer) return error;
  if (auto closed = connection.closedWords()) error.message = std::move(*closed);
  return error;
}

PropertiesRefusal refusalOf(RequestError error) {
  return PropertiesRefusal{std::move(error.message), std::move(error.property)};
}

}

std::string notOpenedText(std::string_view driverDeviceId) {
  return std::format("no driver \"{}\" was opened by this host", driverDeviceId);
}

ConnectionLink::ConnectionLink(std::shared_ptr<PluginConnection> connection, OpenedDevice opened,
                               std::chrono::milliseconds requestTimeout)
    : connection_(std::move(connection)), opened_(std::move(opened)), requestTimeout_(requestTimeout) {}

std::optional<std::string> ConnectionLink::closedReason() const { return connection_->closedWords(); }

std::optional<std::string> ConnectionLink::deviceLostReason() const { return connection_->deviceLostReason(); }

RequestError ConnectionLink::failureOf(std::string_view facet, RequestError error) {
  const bool may_be_writing_firmware = facet == ipc::firmware::kFacetName;
  if (leavesUnanswered(error.kind) && !may_be_writing_firmware) {
    connection_->endUnanswering(requestTimeout_, error.kind);
  }
  return inWords(*connection_, std::move(error));
}

std::expected<std::string, std::string> ConnectionLink::sendCommand(std::string_view, std::string_view facet,
                                                                    std::string_view payload) {
  const auto bytes = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
  auto reply = connection_->command(facet, bytes, requestTimeout_);
  if (!reply) return std::unexpected(failureOf(facet, std::move(reply.error())).message);
  return std::string(reply->begin(), reply->end());
}

std::expected<void, PropertiesRefusal> ConnectionLink::setProperties(std::string_view, std::string_view facet,
                                                                     std::span<const ipc::props::PropertyValue> values) {
  auto result = connection_->setProperties(facet, std::vector<ipc::props::PropertyValue>(values.begin(), values.end()),
                                           requestTimeout_);
  if (!result) return std::unexpected(refusalOf(failureOf(facet, std::move(result.error()))));
  return {};
}

uint64_t ConnectionLink::postProperties(std::string_view facet, std::span<const ipc::props::PropertyValue> values,
                                        Answered answered) {
  return connection_->postProperties(facet, std::vector<ipc::props::PropertyValue>(values.begin(), values.end()),
                                     [answered = std::move(answered), connection = connection_.get()](
                                         std::expected<void, RequestError> answer) {
                                       if (answer) {
                                         answered({});
                                       } else {
                                         answered(std::unexpected(refusalOf(inWords(*connection, std::move(answer.error())))));
                                       }
                                     });
}

std::optional<PropertiesRefusal> ConnectionLink::giveUp(uint64_t request) {
  auto error = connection_->giveUp(request, requestTimeout_);
  if (!error) return std::nullopt;
  return refusalOf(std::move(*error));
}

void ConnectionLink::endUnanswering() { connection_->endUnanswering(requestTimeout_); }

void ConnectionLink::endWaits() { connection_->endWaits(); }

void ConnectionLink::close() { connection_->close(); }

}
