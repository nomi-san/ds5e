// Dynamic DualSense Full-Speed transparent proxy on native RP2350 USB device. MIT License.
//
// Reads all descriptors directly from the attached DualSense on Core 1 (auth_pad) before
// enabling the native USB pull-up, forwards all HID and Audio class control transfers with
// deferred EP0 completion, relays HID interrupt IN/OUT verbatim, and sinks speaker/haptics
// iso OUT locally (mic = silence).
#pragma once

#include <stdint.h>

namespace ds5 {

void begin();
void poll();

bool reboot_requested();
void request_reboot();
bool control_busy();

}  // namespace ds5
