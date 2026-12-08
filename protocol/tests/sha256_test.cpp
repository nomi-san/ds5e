// SHA-256 (FIPS 180-4 examples) and HMAC-SHA256 (RFC 4231) vectors. MIT License.
#include <cstring>
#include <string>
#include <vector>

#include "ds5e/sha256.hpp"
#include "test.hpp"

using ds5e::HmacSha256;
using ds5e::Sha256;

namespace {

std::vector<uint8_t> from_hex(const char* hex)
{
    std::vector<uint8_t> out;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        auto nibble = [](char c) { return static_cast<uint8_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); };
        out.push_back(static_cast<uint8_t>(nibble(hex[i]) << 4 | nibble(hex[i + 1])));
    }
    return out;
}

std::vector<uint8_t> sha256(const std::string& message)
{
    std::vector<uint8_t> digest(Sha256::kDigestSize);
    Sha256 h;
    h.update(message.data(), message.size());
    h.finish(digest.data());
    return digest;
}

std::vector<uint8_t> hmac(const std::string& key, const std::string& message)
{
    std::vector<uint8_t> mac(Sha256::kDigestSize);
    ds5e::hmac_sha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(), message.data(), message.size(),
                      mac.data());
    return mac;
}

}  // namespace

TEST(sha256_fips_examples)
{
    CHECK(sha256("") == from_hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK(sha256("abc") == from_hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
          == from_hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    CHECK(sha256("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrs"
                 "mnopqrstnopqrstu")
          == from_hex("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"));
    CHECK(sha256(std::string(1000000, 'a'))
          == from_hex("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

TEST(sha256_padding_boundaries)
{
    // 55 bytes fit one block with the length; 56 need a second; 64 fill a block exactly.
    CHECK(sha256(std::string(55, 'a')) == from_hex("9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"));
    CHECK(sha256(std::string(56, 'a')) == from_hex("b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"));
    CHECK(sha256(std::string(64, 'a')) == from_hex("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
}

TEST(sha256_incremental_matches_one_shot)
{
    std::string message;
    for (int i = 0; i < 1000; ++i) message.push_back(static_cast<char>(i * 7 + 3));
    const std::vector<uint8_t> whole = sha256(message);
    for (size_t chunk : {1u, 3u, 63u, 64u, 65u, 127u, 500u}) {
        Sha256 h;
        for (size_t at = 0; at < message.size(); at += chunk) {
            const size_t n = message.size() - at < chunk ? message.size() - at : chunk;
            h.update(message.data() + at, n);
        }
        std::vector<uint8_t> digest(Sha256::kDigestSize);
        h.finish(digest.data());
        CHECK(digest == whole);
    }
}

TEST(sha256_reset_reuses_the_object)
{
    Sha256 h;
    uint8_t digest[Sha256::kDigestSize];
    h.update("junk", 4);
    h.finish(digest);
    h.reset();
    h.update("abc", 3);
    h.finish(digest);
    const std::vector<uint8_t> expected = from_hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_BYTES(digest, expected.data(), sizeof digest);
}

TEST(hmac_rfc4231)
{
    CHECK(hmac(std::string(20, '\x0b'), "Hi There")
          == from_hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    CHECK(hmac("Jefe", "what do ya want for nothing?")
          == from_hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    CHECK(hmac(std::string(20, '\xaa'), std::string(50, '\xdd'))
          == from_hex("773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
    std::string key4;
    for (char c = 1; c <= 25; ++c) key4.push_back(c);
    CHECK(hmac(key4, std::string(50, '\xcd'))
          == from_hex("82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"));
    // Test case 5 is truncated to 128 bits, as the protocol's tags are.
    const std::vector<uint8_t> tc5 = hmac(std::string(20, '\x0c'), "Test With Truncation");
    CHECK(std::vector<uint8_t>(tc5.begin(), tc5.begin() + 16) == from_hex("a3b6167473100ee06e0c796c2955552b"));
    CHECK(hmac(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First")
          == from_hex("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
    CHECK(hmac(std::string(131, '\xaa'),
               "This is a test using a larger than block-size key and a larger than block-size data. The key needs "
               "to be hashed before being used by the HMAC algorithm.")
          == from_hex("9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));
}

TEST(hmac_precomputed_key_is_reusable)
{
    HmacSha256 h;
    h.set_key(reinterpret_cast<const uint8_t*>("Jefe"), 4);
    const char* message = "what do ya want for nothing?";
    const std::vector<uint8_t> expected = from_hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    for (int i = 0; i < 3; ++i) {
        uint8_t mac[Sha256::kDigestSize];
        h.compute(message, std::strlen(message), mac);
        CHECK_BYTES(mac, expected.data(), sizeof mac);
    }
}

TEST(equal_constant_time)
{
    const uint8_t a[4] = {1, 2, 3, 4};
    const uint8_t b[4] = {1, 2, 3, 4};
    const uint8_t c[4] = {1, 2, 3, 5};
    const uint8_t d[4] = {0, 2, 3, 4};
    CHECK(ds5e::equal_constant_time(a, b, 4));
    CHECK(!ds5e::equal_constant_time(a, c, 4));
    CHECK(!ds5e::equal_constant_time(a, d, 4));
    CHECK(ds5e::equal_constant_time(a, c, 0));
}
