// Board setup record persisted in the last 4 KB sector of the 4 MB flash window. MIT License.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace storage {

// Loads the stored setup record and write counter; returns false (with empty setup and 0 saves)
// when flash holds no intact record.
bool load(ds5e::BoardSetup& setup, uint32_t& saves);

// Erases and programs the setup sector and verifies readback.
// Caller must ensure Core 1 is halted (not executing from XIP flash) before calling.
bool store(const uint8_t record[ds5e::SetupRecord::kSize]);

}  // namespace storage
