// Nonces and session ids derived from a caller-supplied seed. MIT License.
//
// The session logic generates no random numbers: values are derived with HMAC-SHA256 from a seed
// and a counter, which keeps simulations reproducible. Seed it with fresh entropy at every start
// (the TRNG on the board, the operating system on a host): a repeated seed repeats the nonces.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/sha256.hpp"

namespace ds5e {

class NonceSource {
public:
    static constexpr size_t kSeedSize = 32;

    void     seed(const uint8_t seed[kSeedSize]);
    uint64_t next();

private:
    HmacSha256 prf_;
    uint64_t   counter_ = 0;
};

}  // namespace ds5e
