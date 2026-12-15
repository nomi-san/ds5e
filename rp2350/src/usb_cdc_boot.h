// Minimal TinyUSB CDC device on native USB (port 0) for R1 bring-up.
// Supports 1200-baud touch and 'B' command to enter USB BOOTSEL cleanly. MIT License.
#pragma once

namespace usb_cdc_boot {

void begin();
void poll();
bool reboot_requested();

}  // namespace usb_cdc_boot
