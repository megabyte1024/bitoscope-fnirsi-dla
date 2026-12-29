/*
 * SPDX-License-Identifier: MIT
 */

#include "dla_session.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <format>
#include <utility>

#include "cli_drivers.h"
#include "ipc_messages.h"
#include "pipe_driver_host.h"

namespace fnirsi::tools {

namespace host = bitoscope::host;
namespace ipc = bitoscope::ipc;

namespace {

void printErrLine(std::string_view line) {
  std::fprintf(stderr, "%.*s\n", static_cast<int>(line.size()), line.data());
}

const ipc::FacetInfo* findFacet(const ipc::DeviceInfo& device, std::string_view name) {
  for (const ipc::FacetInfo& facet : device.facets) {
    if (facet.name == name) return &facet;
  }
  return nullptr;
}

}

std::expected<std::unique_ptr<DlaSession>, std::string> DlaSession::open(const DlaSessionOptions& options) {
  std::unique_ptr<DlaSession> session(new DlaSession());

  host::PipeDriverHostOptions host_options;
  host_options.driverDirectory = options.driver_dir;
  host_options.requestTimeout = options.request_timeout;
  host_options.startTimeout = options.start_timeout;
  host_options.onStderrLine = [](std::string_view line) { printErrLine(line); };
  host_options.onLog = [](std::string_view driver_device_id, const ipc::LogEvent& event) {
    printErrLine(bitoscope::cli::formatLogLine(driver_device_id, event));
  };
  host_options.onClosed = [closing = session->closing_](std::string_view driver_device_id,
                                                         [[maybe_unused]] std::uint64_t opening,
                                                         std::string_view reason) {
    if (!closing->load()) printErrLine(std::format("driver '{}' ended: {}", driver_device_id, reason));
  };
  const host::PipeDriverHost driver_host(std::move(host_options));

  auto opened = bitoscope::cli::openDevice(driver_host, kDlaDriver, options.device_id, options.driver_dir);
  if (!opened) return std::unexpected(opened.error());
  session->device_ = std::move(opened->session);
  session->link_ = std::move(opened->link);
  const std::string& id = session->device_.driver_device_id;

  const ipc::FacetInfo* la = findFacet(session->device_.device, host::pipe::kLaAcquisitionFacetName);
  const ipc::FacetInfo* siggen = findFacet(session->device_.device, host::pipe::kSiggenFacetName);
  if (la == nullptr || siggen == nullptr) {
    return std::unexpected(std::format("driver '{}' does not report both '{}' and '{}'", id,
                                       host::pipe::kSiggenFacetName, host::pipe::kLaAcquisitionFacetName));
  }
  for (const ipc::FacetInfo* facet : {la, siggen}) {
    if (!facet->unusable.empty()) {
      return std::unexpected(std::format("driver '{}': its {} cannot be used: {}", id, facet->name, facet->unusable));
    }
  }
  auto la_caps = host::pipe::LaAcquisitionClient::parseCapabilities(la->info);
  if (!la_caps) return std::unexpected(std::format("driver '{}': {}", id, la_caps.error()));
  auto siggen_caps = host::pipe::SiggenClient::parseCapabilities(siggen->info);
  if (!siggen_caps) return std::unexpected(std::format("driver '{}': {}", id, siggen_caps.error()));

  session->la_.emplace(host::FacetClient(*session->link_, id, std::string(host::pipe::kLaAcquisitionFacetName)),
                       std::move(*la_caps));
  session->siggen_.emplace(host::FacetClient(*session->link_, id, std::string(host::pipe::kSiggenFacetName)),
                           std::move(*siggen_caps));
  return session;
}

DlaSession::~DlaSession() {
  closing_->store(true);
  siggen_.reset();
  la_.reset();
  link_.reset();
}

std::expected<void, std::string> DlaSession::setProperties(std::string_view facet,
                                                              std::span<const ipc::props::PropertyValue> values) {
  auto set = link_->setProperties(device_.driver_device_id, facet, values);
  if (set) return {};
  const auto& refusal = set.error();
  if (refusal.property.empty()) return std::unexpected(refusal.message);
  return std::unexpected(std::format("{} (property {})", refusal.message, refusal.property));
}

}
