// Nonces and session ids derived from a caller-supplied seed. MIT License.
#include "ds5e/nonce.hpp"

#include <cstring>

namespace ds5e {

void NonceSource::seed(const uint8_t seed[kSeedSize])
{
    prf_.set_key(seed, kSeedSize);
    counter_ = 0;
}

uint64_t NonceSource::next()
{
    static constexpr char kLabel[] = "ds5e nonce";
    uint8_t message[sizeof kLabel - 1 + 8];
    memcpy(message, kLabel, sizeof kLabel - 1);
    for (size_t i = 0; i < 8; ++i) message[sizeof kLabel - 1 + i] = static_cast<uint8_t>(counter_ >> (8 * i));
    ++counter_;
    uint8_t mac[Sha256::kDigestSize];
    prf_.compute(message, sizeof message, mac);
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value |= static_cast<uint64_t>(mac[i]) << (8 * i);
    return value;
}

}  // namespace ds5e
