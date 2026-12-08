// The board's setup in flash, through the core's EEPROM emulation, which keeps it across firmware
// updates. MIT License.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace storage {

// The stored setup and its write count; false, with an empty setup and 0, when flash holds no intact
// record (a new board, or one whose record was damaged).
bool load(ds5e::BoardSetup& setup, uint32_t& saves);

// Writes an encoded record and reads it back. Interrupts are off while flash is busy.
bool store(const uint8_t record[ds5e::SetupRecord::kSize]);

}  // namespace storage
