// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104). MIT License.
// Small, allocation-free and exception-free: the same code runs in the firmware and the SDK.
#pragma once

#include <cstddef>
#include <cstdint>

namespace ds5e {

class Sha256 {
public:
    static constexpr size_t kDigestSize = 32;
    static constexpr size_t kBlockSize = 64;

    Sha256() { reset(); }
    void reset();
    void update(const void* data, size_t length);
    void finish(uint8_t digest[kDigestSize]);  // call reset() before reusing the object

private:
    void compress(const uint8_t* block);

    uint32_t state_[8];
    uint64_t total_;  // bytes absorbed
    uint8_t  buffer_[kBlockSize];
    size_t   buffered_;
};

// HMAC-SHA256 with the key schedule computed once (the board checks every packet).
class HmacSha256 {
public:
    void set_key(const uint8_t* key, size_t length);
    void compute(const void* message, size_t length, uint8_t mac[Sha256::kDigestSize]) const;

private:
    Sha256 inner_;  // after absorbing key ^ ipad
    Sha256 outer_;  // after absorbing key ^ opad
};

void hmac_sha256(const uint8_t* key, size_t key_length, const void* message, size_t length,
                 uint8_t mac[Sha256::kDigestSize]);

// Comparison whose time does not depend on where the inputs differ.
bool equal_constant_time(const uint8_t* a, const uint8_t* b, size_t length);

}  // namespace ds5e
