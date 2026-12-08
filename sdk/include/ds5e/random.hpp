// The operating system's random source, for session seeds. MIT License.
#pragma once

#include <cstddef>

namespace ds5e {

// Fills `out` from the system's cryptographic random source (BCryptGenRandom, getrandom,
// getentropy). Throws std::system_error when it fails, which a seed must never survive.
void random_bytes(void* out, size_t size);

}  // namespace ds5e
