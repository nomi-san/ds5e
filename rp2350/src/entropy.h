// Hardware entropy from the RP2350 TRNG via pico_rand. MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace entropy {

// Fills `out` with fresh random bytes from the RP2350 hardware TRNG.
bool fill(uint8_t* out, size_t length);

}  // namespace entropy
