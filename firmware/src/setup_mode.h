// The board in setup mode: on USB1 a vendor HID device with the setup protocol's feature reports
// (docs/setup-protocol.md). MIT License.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace setup_mode {

// Starts USB1 as this board's setup device. stored, saves: what flash holds.
void begin(const ds5e::SetupBoard::Identity& identity, const ds5e::BoardSetup& stored, uint32_t saves);

// From loop(): flash writes, restarts, and the LED (two short blinks a second).
void poll();

}  // namespace setup_mode
