// Hardware entropy from the i.MX RT1062's true random number generator (TRNG). MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace entropy {

// Fills `out` with fresh entropy from the TRNG, waiting for it (milliseconds after power-up). False
// when the generator reports an error or gives nothing within half a second: `out` then holds the
// cycle counter's jitter over the wait mixed with the board id, a weak stand-in the caller should
// report.
bool fill(uint8_t* out, size_t length);

}  // namespace entropy
