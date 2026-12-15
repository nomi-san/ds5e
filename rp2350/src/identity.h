// Board identity derived from the RP2350's 64-bit QSPI flash unique ID. MIT License.
#pragma once

#include <stdint.h>

namespace identity {

uint64_t board_id();
void     mac(uint8_t out[6]);

}  // namespace identity
