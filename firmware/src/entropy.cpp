// Hardware entropy from the i.MX RT1062's TRNG. MIT License. See entropy.h.
//
// The generator fills sixteen 32-bit entropy registers (ENT0..ENT15) and sets MCTL[ENT_VAL]; reading
// ENT15 starts the next batch. i.MX RT1060 reference manual, chapter "True Random Number Generator".
#include "entropy.h"

#include <Arduino.h>
#include <string.h>

#include "identity.h"

namespace entropy {
namespace {

constexpr uint32_t kTimeoutUs = 500'000;

bool started;

void start()
{
    CCM_CCGR6 |= CCM_CCGR6_TRNG(CCM_CCGR_ON);
    TRNG_MCTL = TRNG_MCTL_RST_DEF | TRNG_MCTL_PRGM;  // default settings, in programming mode
    TRNG_MCTL = TRNG_MCTL_SAMP_MODE(2);              // leave it: generation starts
    started = true;
}

// One batch of 64 bytes; false on an error or a timeout.
bool batch(uint8_t out[64], uint32_t& jitter)
{
    const uint32_t start_us = micros();
    while (!(TRNG_MCTL & TRNG_MCTL_ENT_VAL)) {
        jitter = jitter * 31 + ARM_DWT_CYCCNT;
        if (TRNG_MCTL & TRNG_MCTL_ERR) return false;
        if (micros() - start_us > kTimeoutUs) return false;
    }
    for (int i = 0; i < 16; ++i) {  // ENT15 last: it starts the next batch
        const uint32_t word = (&TRNG_ENT0)[i];
        memcpy(out + 4 * i, &word, 4);
    }
    return true;
}

}  // namespace

bool fill(uint8_t* out, size_t length)
{
    if (!started) start();
    uint32_t jitter = ARM_DWT_CYCCNT;
    size_t done = 0;
    while (done < length) {
        uint8_t block[64];
        if (!batch(block, jitter)) {
            // A weak stand-in: what the cycle counter did meanwhile, and the board id.
            const uint64_t id = identity::board_id();
            for (size_t i = done; i < length; ++i) {
                jitter = jitter * 1103515245u + 12345u + ARM_DWT_CYCCNT;
                out[i] = static_cast<uint8_t>((jitter >> 16) ^ (id >> (8 * (i % 8))));
            }
            return false;
        }
        const size_t n = length - done < sizeof block ? length - done : sizeof block;
        memcpy(out + done, block, n);
        done += n;
    }
    return true;
}

}  // namespace entropy
