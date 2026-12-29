/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "fnirsi_protocol.h"

namespace fnirsi {

using VersionQuery = std::function<std::expected<std::vector<uint8_t>, std::string>()>;

[[nodiscard]] bool isAnswerTo(std::span<const uint8_t> reply, uint8_t command);

[[nodiscard]] std::optional<McuVersion> lateVersion(const VersionQuery& askVersion);

}
