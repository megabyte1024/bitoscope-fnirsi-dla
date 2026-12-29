/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>

#include "usb_stream_transport.h"

namespace bitoscope::plugin_c_sdk {

TransferStatus transferStatusOf(int libusbTransferStatus);

UsbError usbErrorOf(int libusbError);

std::optional<uint64_t> usbMemoryLimitIn(const std::filesystem::path& file);

std::expected<uint64_t, UsbError> bulkReadAnswer(int libusbResult, int transferred);

TransferDone transferDoneOf(uint32_t transfer, int libusbTransferStatus, int actualLength, uint64_t completedAtMs);

std::unique_ptr<UsbStreamTransport> makeLibusbStreamTransport(void* context, void* handle, uint8_t endpoint);

}
