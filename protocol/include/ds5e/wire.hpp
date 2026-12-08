// ds5e wire codec: framing, validation and tags (spec §3–§5). MIT License.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "ds5e/protocol.h"
#include "ds5e/sha256.hpp"

namespace ds5e {
namespace wire {

enum class Direction : uint8_t { HostToBoard, BoardToHost };

enum class Result : uint8_t {
    Ok,
    TooShort,        // under header + tag
    BadLength,       // header length differs from the datagram size
    BadMagic,
    BadVersion,
    UnknownType,
    WrongDirection,
    BodyTooShort,
    BadTag,
};
const char* to_string(Result r);

struct TypeInfo {
    uint8_t   type;
    Direction direction;
    bool      tagged;
    uint16_t  body_size;  // minimum body size in this version
};
const TypeInfo* type_info(uint8_t type);  // null for unknown types

// Tags: HMAC-SHA256 truncated to 16 bytes with the board key, or zeros in development mode.
class Signer {
public:
    void set_key(const uint8_t key[DS5E_KEY_SIZE]);
    void set_development();
    bool development() const { return development_; }
    void sign(uint8_t* datagram, size_t length) const;          // fills the trailing tag
    bool verify(const uint8_t* datagram, size_t length) const;  // always true in development mode

private:
    HmacSha256 hmac_;
    bool       development_ = true;
};

struct Header {
    uint8_t  type = 0;
    uint16_t length = 0;
    uint32_t session_id = 0;
    uint32_t seq = 0;
};

// Writes one datagram: header, body, then the tag (signed when the type is tagged and signer is
// given; zero otherwise). Returns the datagram length, or 0 when capacity is too small.
size_t encode(uint8_t* out, size_t capacity, uint8_t type, uint32_t session_id, uint32_t seq,
              const void* body, size_t body_size, const Signer* signer);

// Validates framing (spec §4) and, for tagged types, the tag. On Ok, header, body and body_size
// describe the datagram. Bodies longer than this version's size are accepted (spec §11).
Result decode(const uint8_t* data, size_t length, Direction expected, const Signer& signer,
              Header& header, const uint8_t*& body, size_t& body_size);

// Copies a body into its struct (bodies inside datagrams are not aligned).
template <typename T>
bool read_body(const uint8_t* body, size_t size, T& out)
{
    if (size < sizeof(T)) return false;
    memcpy(&out, body, sizeof(T));
    return true;
}

}  // namespace wire
}  // namespace ds5e
