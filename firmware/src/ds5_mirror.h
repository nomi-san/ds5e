// The DualSense the board presents on USB1. MIT License.
#pragma once

#include <stdint.h>

namespace ds5 {

// Starts USB1. False when no descriptor source is compiled in (USB1 then stays off).
bool begin();

// From loop(): status LED and the deferred reboot into the bootloader.
void poll();

uint32_t input_reports_sent();

}  // namespace ds5
