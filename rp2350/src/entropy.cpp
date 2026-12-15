// Hardware entropy from the RP2350 TRNG via pico_rand. MIT License.
#include "entropy.h"

#include <string.h>

#include "pico/rand.h"

namespace entropy {

bool fill(uint8_t* out, size_t length)
{
    size_t done = 0;
    while (done < length) {
        const uint64_t word = get_rand_64();
        const size_t   chunk = (length - done < sizeof(word)) ? (length - done) : sizeof(word);
        memcpy(out + done, &word, chunk);
        done += chunk;
    }
    return true;
}

}  // namespace entropy
