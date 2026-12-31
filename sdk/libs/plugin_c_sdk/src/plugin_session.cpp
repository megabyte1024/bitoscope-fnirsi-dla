/*
 * SPDX-License-Identifier: MIT
 */

#include "plugin_session.h"


#include <algorithm>
#include <cstdio>
#include <exception>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "bitoscope_plugin_common.h"
#include "facet_values.h"
#include "frame_output.h"
#include "ipc_frame.h"
#include "ipc_messages.h"
#include "plugin_model.h"

namespace bitoscope::plugin_c_sdk {

namespace {

constexpr unsigned long kMinNetworkPort = 1;
constexpr unsigned long kMaxNetworkPort = 65535;

using Mode = RunMode;

std::optional<Mode> parseInterfaceParams(std::span<const std::string> args, Mode mode) {
  for (std::size_t i = 0; i < args.size();) {
    if (args[i] == "--network-address" && i + 1 < args.size() && !mode.networkAddress) {
      mode.networkAddress = args[i + 1];
      i += 2;
    } else if (args[i] == "--network-port" && i + 1 < args.size() && !mode.networkPort) {
      const std::string& text = args[i + 1];
      if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
      unsigned long port = 0;
      try {
        port = std::stoul(text);
      } catch (...) {
        return std::nullopt;
      }
      if (port < kMinNetworkPort || port > kMaxNetworkPort) return std::nullopt;
      mode.networkPort = static_cast<uint16_t>(port);
      i += 2;
    } else if (args[i] == "--serial-port" && i + 1 < args.size() && !mode.serialPort) {
      mode.serialPort = args[i + 1];
      i += 2;
    } else {
      return std::nullopt;
    }
  }
  return mode;
}

std::string_view interfaceKindName(InterfaceKind kind) {
  switch (kind) {
    case InterfaceKind::usb:
      return "usb";
    case InterfaceKind::network:
      return "network";
    case InterfaceKind::serial:
      return "serial";
    case InterfaceKind::none:
      return "none";
  }
  return "usb";
}

std::string range(uint32_t low, uint32_t high) {
  auto bound = [](uint32_t v) { return v == 0 ? std::string("any") : std::to_string(v); };
  return std::format("{} to {}", bound(low), bound(high));
}

std::string listed(const std::vector<uint32_t>& values) {
  std::string out;
  for (uint32_t v : values) out += std::format("{}{}", out.empty() ? "" : ", ", v);
  return out;
}

std::vector<std::pair<std::string, std::vector<const FacetRegistration*>>> visibleFacets(const bitoscope_device& device,
                                                                                          uint32_t protocol) {
  std::vector<std::pair<std::string, std::vector<const FacetRegistration*>>> out;
  for (const FacetRegistration& registration : device.facets) {
    if (registration.protocolMajor != 0 && registration.protocolMajor != protocol) continue;
    auto group = std::find_if(out.begin(), out.end(), [&](const auto& g) { return g.first == registration.name; });
    if (group == out.end()) {
      out.emplace_back(registration.name, std::vector<const FacetRegistration*>{});
      group = std::prev(out.end());
    }
    auto same = std::find_if(group->second.begin(), group->second.end(),
                             [&](const FacetRegistration* r) { return r->major == registration.major; });
    if (same == group->second.end()) {
      group->second.push_back(&registration);
    } else if ((*same)->protocolMajor == 0) {
      *same = &registration;
    }
  }
  for (auto& group : out) {
    std::sort(group.second.begin(), group.second.end(),
              [](const FacetRegistration* a, const FacetRegistration* b) { return a->major < b->major; });
  }
  return out;
}

std::vector<uint32_t> majorsOf(const std::vector<const FacetRegistration*>& registrations) {
  std::vector<uint32_t> out;
  for (const FacetRegistration* r : registrations) out.push_back(r->major);
  return out;
}

ipc::FacetInfo usableInfo(const bitoscope_device& device, const FacetRegistration& r, std::vector<uint32_t> majors) {
  return ipc::FacetInfo{r.name, ipc::Version{r.major, r.minor}, r.info, r.capabilities, {}, std::move(majors),
                        device.propertiesOf(r.name)};
}

std::vector<ipc::FacetInfo> listedFacets(const bitoscope_device& device) {
  std::vector<std::pair<std::string, std::vector<const FacetRegistration*>>> groups;
  for (const FacetRegistration& r : device.facets) {
    auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == r.name; });
    if (group == groups.end()) {
      groups.emplace_back(r.name, std::vector<const FacetRegistration*>{});
      group = std::prev(groups.end());
    }
    group->second.push_back(&r);
  }
  std::vector<ipc::FacetInfo> out;
  for (auto& [name, registrations] : groups) {
    std::sort(registrations.begin(), registrations.end(),
              [](const FacetRegistration* a, const FacetRegistration* b) { return a->major < b->major; });
    std::vector<uint32_t> majors = majorsOf(registrations);
    majors.erase(std::unique(majors.begin(), majors.end()), majors.end());
    out.push_back(usableInfo(device, *registrations.back(), std::move(majors)));
  }
  return out;
}

class Session {
 public:
  Session(FrameOutput& out, const ServedDevice& served, const SessionOptions& options)
      : out_(out),
        device_(served.device),
        deviceError_(served.refusal),
        unavailable_(served.unavailable),
        identified_(served.identified),
        options_(options) {
    if (device_ != nullptr) {
      for (const FacetPropertyTree& tree : device_->properties) values_[tree.facet] = defaultValues(tree.tree);
    }
  }

  ~Session() { abandon(); }

  int run(ipc::ByteSource& in) {
    ipc::FrameReader reader(in);
    for (;;) {
      auto frame = reader.next();
      if (!frame) {
        logLine(ipc::LogLevel::error, std::format("host's stream broke: {}", frame.error().message));
        return kExitFailed;
      }
      if (!frame->has_value()) {
        return handshaken_ || deviceError_.empty() ? kExitOk : kExitFailed;
      }
      if (auto exit = handleFrame(**frame)) return *exit;
    }
  }

 private:
  struct SessionFacet {
    const FacetRegistration* registration = nullptr;
    std::string unusable;
  };

  void abandon() {
    for (auto& [name, handler] : handlers_) handler->abandon();
    handlers_.clear();
    out_.setConnected(false);
  }

  FacetHandler& handlerOf(const FacetRegistration& registration) {
    std::unique_ptr<FacetHandler>& handler = handlers_[registration.name];
    if (!handler) handler = registration.makeHandler(values_[registration.name]);
    return *handler;
  }

  std::optional<int> send(const ipc::PluginMessage& message) {
    auto sent = out_.send(message);
    if (sent) return std::nullopt;
    if (sent.error().broken) {
      logLine(ipc::LogLevel::error, std::format("host cannot be written to: {}", sent.error().message));
      return kExitFailed;
    }
    if (message.requestId != 0 && !std::holds_alternative<ipc::Refusal>(message.body)) {
      return refuse(message.requestId, std::format("answer could not be sent: {}", sent.error().message));
    }
    return std::nullopt;
  }

  std::optional<int> refuse(uint64_t requestId, std::string message) {
    return send(ipc::PluginMessage{requestId, ipc::Refusal{std::move(message)}});
  }

  std::optional<int> handleFrame(std::span<const uint8_t> bytes) {
    auto message = ipc::decodeHostMessage(bytes);
    if (!message) {
      const ipc::DecodeError& error = message.error();
      return refuse(error.requestId.value_or(0), std::format("this plugin cannot act on this message: {}",
                                                             error.message));
    }
    const uint64_t id = message->requestId;
    if (auto* handshake = std::get_if<ipc::Handshake>(&message->body)) return onHandshake(id, *handshake);
    if (auto* command = std::get_if<ipc::FacetCommand>(&message->body)) {
      if (!handshaken_) return refuse(id, "no handshake yet: session starts with handshake");
      return onCommand(id, *command);
    }
    if (auto* set = std::get_if<ipc::props::SetProperties>(&message->body)) {
      if (!handshaken_) return refuse(id, "no handshake yet: session starts with handshake");
      return onSetProperties(id, *set);
    }
    const bool nothingWaitsForAnswer = id == 0;
    if (nothingWaitsForAnswer) return std::nullopt;
    return refuse(id, "this plugin lists its devices again only while it watches them (--watch)");
  }

  std::optional<int> onHandshake(uint64_t id, const ipc::Handshake& handshake) {
    if (handshaken_) return refuse(id, "handshake was already made in this session");
    ipc::HandshakeReply reply;
    reply.minor = ipc::kProtocolMinor;
    reply.pluginVersion = options_.pluginVersion;
    if (!deviceError_.empty()) {
      reply.message = deviceError_;
      reply.unavailable = unavailable_;
      return refused(id, std::move(reply));
    }

    std::set<uint32_t> majors;
    for (uint32_t m = options_.minProtocolMajor; m <= options_.maxProtocolMajor && m != 0; ++m) majors.insert(m);
    for (const FacetRegistration& r : device_->facets) {
      if (r.protocolMajor != 0) majors.insert(r.protocolMajor);
    }
    std::optional<uint32_t> chosen;
    for (uint32_t m : majors) {
      if (m >= handshake.minMajor && m <= handshake.maxMajor) chosen = m;
    }
    if (!chosen) {
      const uint32_t low = majors.empty() ? 0 : *majors.begin();
      const uint32_t high = majors.empty() ? 0 : *majors.rbegin();
      reply.message = std::format("no protocol version in common: host speaks versions {} and this plugin {}",
                                  range(handshake.minMajor, handshake.maxMajor), range(low, high));
      if (handshake.minMajor > high) {
        reply.message += "; host is newer - rebuild plugin with newer bitoscope plugin SDK";
      } else if (handshake.maxMajor < low) {
        reply.message += "; host is older - update host";
      }
      return refused(id, std::move(reply));
    }

    reply.accepted = true;
    reply.major = *chosen;
    reply.device = ipc::DeviceInfo{device_->id, device_->name, selectFacets(*chosen, handshake.requestedFacets),
                                   device_->serialNumber};
    reply.device.identified = identified_;
    handshaken_ = true;
    out_.setDeviceId(device_->id);
    out_.setConnected(true);
    return send(ipc::PluginMessage{id, std::move(reply)});
  }

  std::optional<int> refused(uint64_t id, ipc::HandshakeReply reply) {
    if (auto exit = send(ipc::PluginMessage{id, std::move(reply)})) return exit;
    return kExitFailed;
  }

  std::vector<ipc::FacetInfo> selectFacets(uint32_t protocol, const std::vector<ipc::FacetRequest>& requested) {
    const auto groups = visibleFacets(*device_, protocol);
    std::vector<ipc::FacetInfo> out;
    auto use = [&](const FacetRegistration& r, std::vector<uint32_t> majors) {
      facets_[r.name] = SessionFacet{&r, {}};
      out.push_back(usableInfo(*device_, r, std::move(majors)));
    };
    for (const auto& [name, registrations] : groups) {
      const auto named = std::ranges::find(requested, name, &ipc::FacetRequest::name);
      const ipc::FacetRequest request = named != requested.end() ? *named : ipc::FacetRequest{name, 0, 0};
      const FacetRegistration* best = nullptr;
      for (const FacetRegistration* r : registrations) {
        if ((request.minMajor == 0 || r->major >= request.minMajor) &&
            (request.maxMajor == 0 || r->major <= request.maxMajor)) {
          best = r;
        }
      }
      if (best != nullptr) {
        use(*best, majorsOf(registrations));
        continue;
      }
      const FacetRegistration& highest = *registrations.back();
      std::string reason = std::format("this plugin implements {} major versions {}; host asked for {}", request.name,
                                       listed(majorsOf(registrations)), range(request.minMajor, request.maxMajor));
      facets_[request.name] = SessionFacet{&highest, reason};
      out.push_back(ipc::FacetInfo{highest.name, ipc::Version{highest.major, highest.minor}, {}, {}, std::move(reason),
                                   majorsOf(registrations)});
    }
    return out;
  }

  std::optional<int> onCommand(uint64_t id, const ipc::FacetCommand& command) {
    const auto found = facets_.find(command.facet);
    if (found == facets_.end()) {
      std::string names;
      for (const auto& [name, facet] : facets_) names += std::format("{}{}", names.empty() ? "" : ", ", name);
      return refuse(id, std::format("this session has no facet \"{}\" (it has: {})", command.facet,
                                    names.empty() ? std::string("none") : names));
    }
    const SessionFacet& facet = found->second;
    if (!facet.unusable.empty()) {
      return refuse(id, std::format("facet \"{}\" is not usable in this session: {}", command.facet, facet.unusable));
    }
    if (auto why = lockOn(*facet.registration)) {
      return send(ipc::PluginMessage{id, ipc::FacetReply{false, std::move(*why), {}, {}}});
    }
    FacetAnswer answer = handlerOf(*facet.registration).handle(command.payload);
    if (auto* reply = std::get_if<ipc::FacetReply>(&answer)) return send(ipc::PluginMessage{id, std::move(*reply)});
    return send(ipc::PluginMessage{id, std::get<ipc::Refusal>(std::move(answer))});
  }

  bool capturing() const {
    return std::any_of(handlers_.begin(), handlers_.end(), [](const auto& h) { return h.second->capturing(); });
  }

  std::optional<std::string> lockOn(const FacetRegistration& facet) const {
    if (facet.refusedWhileCapturing.empty()) return std::nullopt;
    if (capturing()) return facet.refusedWhileCapturing;
    for (const auto& [name, handler] : handlers_) {
      if (auto unfinished = handler->unfinishedCapture()) return unfinished;
    }
    return std::nullopt;
  }

  std::optional<int> onSetProperties(uint64_t id, const ipc::props::SetProperties& set) {
    const auto answer = [&](bool ok, std::string message, std::string property) {
      return send(ipc::PluginMessage{id, ipc::FacetReply{ok, std::move(message), {}, std::move(property)}});
    };
    const auto found = facets_.find(set.facet);
    if (found == facets_.end()) {
      return answer(false, std::format("setProperties refused: this session has no facet \"{}\"", set.facet), {});
    }
    if (!found->second.unusable.empty()) {
      return answer(false,
                    std::format("setProperties refused: facet \"{}\" is not usable in this session: {}", set.facet,
                                found->second.unusable),
                    {});
    }
    const bool running = capturing();
    if (auto checked = checkValues(set.facet, device_->propertiesOf(set.facet), set.values, running); !checked) {
      return answer(false, std::move(checked.error().message), std::move(checked.error().propertyId));
    }
    if (set.values.empty()) return answer(true, "no properties to set", {});
    if (const auto why = lockOn(*found->second.registration)) {
      return answer(false, std::format("setProperties refused: {}", *why), {});
    }

    if (auto applied = handlerOf(*found->second.registration).apply(set.values, running); !applied) {
      const ApplyRefusal& refusal = applied.error();
      const bool named = std::any_of(set.values.begin(), set.values.end(), [&](const ipc::props::PropertyValue& v) {
        return !refusal.propertyId.empty() && v.id == refusal.propertyId;
      });
      const std::string why =
          refusal.message.empty() ? std::format("facet \"{}\" refused values", set.facet) : refusal.message;
      return answer(false, std::format("setProperties refused by driver: {}", why),
                    named ? refusal.propertyId : set.values.front().id);
    }
    takeValues(values_[set.facet], set.values);
    return answer(true, "properties set", {});
  }

  FrameOutput& out_;
  const bitoscope_device* device_;
  std::string deviceError_;
  ipc::UnavailableReason unavailable_;
  bool identified_;
  SessionOptions options_;
  bool handshaken_ = false;
  std::map<std::string, SessionFacet> facets_;
  std::map<std::string, std::vector<ipc::props::PropertyValue>> values_;
  std::map<std::string, std::unique_ptr<FacetHandler>> handlers_;
};

}

std::vector<ipc::DeviceInfo> describeDevices(const bitoscope_devices& devices) {
  std::vector<ipc::DeviceInfo> out;
  for (const auto& device : devices.devices) {
    out.push_back(ipc::DeviceInfo{device->id, device->name, listedFacets(*device), device->serialNumber});
  }
  return out;
}

std::optional<RunMode> parseRunMode(std::span<const std::string> args) {
  if (args.size() == 1 && args[0] == "--interface") return Mode{Mode::Kind::interface, {}};
  if (!args.empty() && args[0] == "--watch") return parseInterfaceParams(args.subspan(1), Mode{Mode::Kind::watch, {}});
  if (!args.empty() && args[0] == "--list") return parseInterfaceParams(args.subspan(1), Mode{Mode::Kind::list, {}});
  if (args.size() >= 2 && args[0] == "--device" && !args[1].empty()) {
    return parseInterfaceParams(args.subspan(2), Mode{Mode::Kind::device, args[1]});
  }
  return std::nullopt;
}

void printUsage() {
  std::fprintf(
      stderr,
      "usage: <driver> --interface     print which interface this driver's devices connect through\n"
      "       <driver> --list [--network-address <addr>] [--network-port <port>] [--serial-port <name>]\n"
      "                        print devices this driver can drive (for bitoscope host)\n"
      "       <driver> --device <id> [--network-address <addr>] [--network-port <port>] [--serial-port <name>]\n"
      "                        drive that device; bitoscope host starts drivers this way\n"
      "       <driver> --watch [--network-address <addr>] [--network-port <port>] [--serial-port <name>]\n"
      "                        report devices as they are plugged in and unplugged\n");
  std::fflush(stderr);
}

int answerInterface(ipc::ByteSink& out, InterfaceKind kind) {
  const std::string line = std::format("{}\n", interfaceKindName(kind));
  auto sent = out.write(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(line.data()), line.size()));
  if (!sent) {
    logLine(ipc::LogLevel::error, std::format("--interface could not be written: {}", sent.error()));
    return kExitFailed;
  }
  return kExitOk;
}

int serveDevice(ipc::ByteSource& in, FrameOutput& out, const ServedDevice& served, const SessionOptions& options) {
  Session session(out, served, options);
  return session.run(in);
}

}
