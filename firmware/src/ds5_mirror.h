// The DualSense the board presents on USB1. MIT License.
#pragma once

#include <stdint.h>

namespace ds5 {

// Starts USB1. False when no descriptor source is compiled in (USB1 then stays off).
bool begin();

// From loop(): status LED and the deferred reboot into the bootloader.
void poll();

uint32_t input_reports_sent();
// Development: the relay sends the pad's next input report twice ('D') or leaves it out ('K').
void inject_input(char kind);
// Development: the relay puts this left stick position into the pad's input reports for `ms`.
void overlay_stick(uint8_t x, uint8_t y, uint16_t ms);

}  // namespace ds5
