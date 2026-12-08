// What tells this board apart: its id, its Ethernet MAC address, the firmware version. MIT License.
#pragma once

#include <stdint.h>

namespace identity {

// major × 65536 + minor × 256 + patch, as CHALLENGE and the setup mode's INFO carry it.
constexpr uint32_t kFirmwareVersion = 0x000100;  // 0.1.0

uint64_t board_id();               // the i.MX RT1062's unique id, from its fuses
void     mac_address(uint8_t mac[6]);  // the address PJRC programs into the fuses

}  // namespace identity
