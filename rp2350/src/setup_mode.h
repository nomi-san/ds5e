// USB setup mode: vendor HID device (1209:0001) implementing docs/setup-protocol.md. MIT License.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace setup_mode {

enum class Reboot : uint8_t { None, Normal, Bootloader };

// Starts native USB device in setup mode (caller must have stopped PIO-USB Core 1 first).
void begin(const ds5e::SetupBoard::Identity& identity, const ds5e::BoardSetup& stored, uint32_t saves);

// Polls flash writes, status LED, and delayed restart timer.
void poll();

// Non-None once a requested restart/bootloader has waited long enough for the USB status stage to finish.
Reboot reboot_action();

// External trigger (e.g., dev UDP reboot command) to enter USB BOOTSEL.
void request_bootloader();

}  // namespace setup_mode
