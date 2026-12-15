// Board identity derived from the RP2350's 64-bit QSPI flash unique ID. MIT License.
#pragma once

#include <stdint.h>

namespace identity {

// major * 65536 + minor * 256 + patch, carried by CHALLENGE and setup mode INFO.
constexpr uint32_t kFirmwareVersion = 0x000100;  // 0.1.0

uint64_t board_id();
void     mac(uint8_t out[6]);

}  // namespace identity
