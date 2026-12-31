/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "ipc_decode_error.h"
#include "ipc_properties.h"
#include "properties.capnp.h"

namespace bitoscope::ipc::props::detail {

inline std::string describedId(const std::string& id) { return id.empty() ? std::string("property") : id; }

void build(capnp::List<wire::props::PropertyNode>::Builder out, const std::vector<PropertyNode>& in);

std::optional<DecodeError> read(wire::props::SetProperties::Reader in, SetProperties& out);

}
