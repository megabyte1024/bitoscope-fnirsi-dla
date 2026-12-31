/*
 * SPDX-License-Identifier: MIT
 */

#include "ipc_firmware_update.h"

#include <format>
#include <optional>
#include <string>
#include <utility>

#include <capnp/message.h>

#include "firmware_update.capnp.h"
#include "ipc_capnp_boundary.h"
#include "ipc_capnp_values.h"

namespace bitoscope::ipc::firmware {

namespace {

namespace w = bitoscope::ipc::wire::firmware;
using detail::asData;
using detail::asText;

template <typename List>
void setTexts(List list, const std::vector<std::string>& texts) {
  for (unsigned i = 0; i < list.size(); ++i) list.set(i, asText(texts[i]));
}

void build(w::FirmwareUpdateProgress::Builder out, const Progress& in) {
  out.setPhase(static_cast<w::FirmwareUpdateProgress::Phase>(in.phase));
  if (!in.imageName.empty()) out.setImageName(asText(in.imageName));
  out.setBytesSent(in.bytesSent);
  out.setBytesTotal(in.bytesTotal);
  out.setAttempt(in.attempt);
  out.setAttempts(in.attempts);
  out.setResends(in.resends);
}

void build(w::FirmwareUpdateFinished::Builder out, const Finished& in) {
  out.setOutcome(static_cast<w::FirmwareUpdateFinished::Outcome>(in.outcome));
  if (!in.message.empty()) out.setMessage(asText(in.message));
  out.setCanCapture(in.canCapture);
  out.setAttempts(in.attempts);
  if (!in.deviceId.empty()) out.setDeviceId(asText(in.deviceId));
  out.setReplugBeforeCapture(in.replugBeforeCapture);
}

void build(w::FirmwareUpdateEvent::Builder out, const FirmwareUpdateEvent& in) {
  if (const auto* progress = std::get_if<Progress>(&in)) {
    build(out.initProgress(), *progress);
  } else {
    build(out.initFinished(), std::get<Finished>(in));
  }
}

}

std::expected<Bytes, std::string> encodeInfo(const FirmwareUpdateInfo& info) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::FirmwareUpdateInfo>();
    root.setRunning(static_cast<w::FirmwareUpdateInfo::Running>(info.running));
    if (!info.model.empty()) root.setModel(asText(info.model));
    if (!info.modelChoices.empty()) {
      setTexts(root.initModelChoices(static_cast<unsigned>(info.modelChoices.size())), info.modelChoices);
    }
    if (!info.fileDescription.empty()) root.setFileDescription(asText(info.fileDescription));
    root.setEstimatedSeconds(info.estimatedSeconds);
  });
}

std::expected<Bytes, std::string> encodeUploadReply(const UploadReply& reply) {
  return detail::buildMessage(
      [&](capnp::MessageBuilder& message) { message.initRoot<w::UploadReply>().setUploadId(reply.uploadId); });
}

std::expected<Bytes, std::string> encodeCheckReply(const CheckReply& reply) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::CheckReply>();
    root.setVerdict(static_cast<w::CheckReply::Verdict>(reply.verdict));
    if (!reply.fileModel.empty()) root.setFileModel(asText(reply.fileModel));
    if (!reply.sha256.empty()) root.setSha256(asData(reply.sha256));
    if (!reply.message.empty()) root.setMessage(asText(reply.message));
  });
}

std::expected<Bytes, std::string> encodeCancelReply(const CancelReply& reply) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    message.initRoot<w::CancelReply>().setAnswer(static_cast<w::CancelReply::Answer>(reply.answer));
  });
}

std::expected<Bytes, std::string> encodeEvent(const FirmwareUpdateEvent& event) {
  return detail::buildMessage(
      [&](capnp::MessageBuilder& message) { build(message.initRoot<w::FirmwareUpdateEvent>(), event); });
}

std::expected<Bytes, std::string> encodeStatusReply(const StatusReply& reply) {
  return detail::buildMessage([&](capnp::MessageBuilder& message) {
    auto root = message.initRoot<w::StatusReply>();
    root.setRunning(reply.running);
    if (reply.last) build(root.initLast(), *reply.last);
  });
}

std::expected<FirmwareUpdateCommand, DecodeError> decodeCommand(std::span<const uint8_t> bytes) {
  FirmwareUpdateCommand out;
  auto error = detail::readMessage(bytes, [&](capnp::MessageReader& reader) -> std::optional<DecodeError> {
    auto root = reader.getRoot<w::FirmwareUpdateCommand>();
    switch (root.which()) {
      case w::FirmwareUpdateCommand::NONE:
        return emptyUnion("firmware update command holds nothing");
      case w::FirmwareUpdateCommand::BEGIN_UPLOAD: {
        const auto in = root.getBeginUpload();
        if (in.getTotalBytes() == 0) return missingField("upload names no size");
        out = BeginUpload{in.getTotalBytes(), detail::toString(in.getFileName())};
        return std::nullopt;
      }
      case w::FirmwareUpdateCommand::UPLOAD_PIECE: {
        const auto in = root.getUploadPiece();
        out = UploadPiece{in.getUploadId(), in.getOffset(), detail::toBytes(in.getBytes())};
        return std::nullopt;
      }
      case w::FirmwareUpdateCommand::CHECK: {
        const auto in = root.getCheck();
        out = Check{in.getUploadId(), detail::toString(in.getModel()), in.getConfirmUnknownFile(),
                    in.getConfirmOtherModel()};
        return std::nullopt;
      }
      case w::FirmwareUpdateCommand::START: {
        const auto in = root.getStart();
        out = Start{in.getUploadId(), detail::toString(in.getModel()), in.getConfirmUnknownFile(),
                    in.getConfirmOtherModel()};
        return std::nullopt;
      }
      case w::FirmwareUpdateCommand::CANCEL:
        out = Cancel{root.getCancel().getConfirmCannotCapture()};
        return std::nullopt;
      case w::FirmwareUpdateCommand::START_PROGRAM:
        out = StartProgram{};
        return std::nullopt;
      case w::FirmwareUpdateCommand::STATUS:
        out = Status{};
        return std::nullopt;
    }
    return unknownMember("firmware update command", static_cast<uint16_t>(root.which()));
  });
  if (error) return std::unexpected(std::move(*error));
  return out;
}

}
