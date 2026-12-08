// Derived nonces: reproducible from the seed, distinct across the stream. MIT License.
#include <set>

#include "ds5e/nonce.hpp"
#include "test.hpp"

using ds5e::NonceSource;

namespace {

void fill_seed(uint8_t (&seed)[NonceSource::kSeedSize], uint8_t first)
{
    for (size_t i = 0; i < sizeof seed; ++i) seed[i] = static_cast<uint8_t>(first + i);
}

}  // namespace

TEST(nonce_matches_reference)
{
    // vectors.py: nonce(SEED, counter) with SEED = 0x40 .. 0x5f.
    uint8_t seed[NonceSource::kSeedSize];
    fill_seed(seed, 0x40);
    NonceSource n;
    n.seed(seed);
    CHECK_EQ(n.next(), 0x3f13f8e441dd4979ull);
    CHECK_EQ(n.next(), 0x4524128ddf760bf3ull);
    CHECK_EQ(n.next(), 0xb8717a4e5b5b13c7ull);
}

TEST(nonce_reseed_restarts_the_stream)
{
    uint8_t seed[NonceSource::kSeedSize];
    fill_seed(seed, 0x40);
    NonceSource n;
    n.seed(seed);
    const uint64_t first = n.next();
    n.next();
    n.seed(seed);
    CHECK_EQ(n.next(), first);
}

TEST(nonce_streams_differ_by_seed_and_do_not_repeat)
{
    uint8_t seed_a[NonceSource::kSeedSize];
    uint8_t seed_b[NonceSource::kSeedSize];
    fill_seed(seed_a, 0x00);
    fill_seed(seed_b, 0x01);
    NonceSource a;
    NonceSource b;
    a.seed(seed_a);
    b.seed(seed_b);
    std::set<uint64_t> seen;
    for (int i = 0; i < 2000; ++i) {
        seen.insert(a.next());
        seen.insert(b.next());
    }
    CHECK_EQ(seen.size(), 4000u);
}
