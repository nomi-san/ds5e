// ds5e wire codec. MIT License.
#include "ds5e/wire.hpp"

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "ds5e wire structs mirror the little-endian wire format; big-endian targets need conversions"
#endif

namespace ds5e {
namespace wire {
namespace {

constexpr TypeInfo kTypes[] = {
    {DS5E_MSG_HELLO, Direction::HostToBoard, false, sizeof(ds5e_hello)},
    {DS5E_MSG_OPEN, Direction::HostToBoard, true, sizeof(ds5e_open)},
    {DS5E_MSG_STATE, Direction::HostToBoard, true, sizeof(ds5e_state)},
    {DS5E_MSG_CLOSE, Direction::HostToBoard, true, 0},
    {DS5E_MSG_CHALLENGE, Direction::BoardToHost, false, sizeof(ds5e_challenge)},
    {DS5E_MSG_OPENED, Direction::BoardToHost, true, sizeof(ds5e_opened)},
    {DS5E_MSG_STATUS, Direction::BoardToHost, true, sizeof(ds5e_status)},
    {DS5E_MSG_FEEDBACK, Direction::BoardToHost, true, sizeof(ds5e_feedback)},
    {DS5E_MSG_RESYNC, Direction::BoardToHost, false, 0},
};

}  // namespace

const char* to_string(Result r)
{
    switch (r) {
    case Result::Ok: return "ok";
    case Result::TooShort: return "too short";
    case Result::BadLength: return "bad length";
    case Result::BadMagic: return "bad magic";
    case Result::BadVersion: return "bad version";
    case Result::UnknownType: return "unknown type";
    case Result::WrongDirection: return "wrong direction";
    case Result::BodyTooShort: return "body too short";
    case Result::BadTag: return "bad tag";
    }
    return "?";
}

const TypeInfo* type_info(uint8_t type)
{
    for (const TypeInfo& t : kTypes) {
        if (t.type == type) return &t;
    }
    return nullptr;
}

void Signer::set_key(const uint8_t key[DS5E_KEY_SIZE])
{
    hmac_.set_key(key, DS5E_KEY_SIZE);
    development_ = false;
}

void Signer::set_development()
{
    static const uint8_t kNoKey[DS5E_KEY_SIZE] = {};
    hmac_.set_key(kNoKey, sizeof kNoKey);
    development_ = true;
}

void Signer::sign(uint8_t* datagram, size_t length) const
{
    uint8_t* tag = datagram + length - DS5E_TAG_SIZE;
    if (development_) {
        memset(tag, 0, DS5E_TAG_SIZE);
        return;
    }
    uint8_t mac[Sha256::kDigestSize];
    hmac_.compute(datagram, length - DS5E_TAG_SIZE, mac);
    memcpy(tag, mac, DS5E_TAG_SIZE);
}

bool Signer::verify(const uint8_t* datagram, size_t length) const
{
    if (development_) return true;
    uint8_t mac[Sha256::kDigestSize];
    hmac_.compute(datagram, length - DS5E_TAG_SIZE, mac);
    return equal_constant_time(mac, datagram + length - DS5E_TAG_SIZE, DS5E_TAG_SIZE);
}

size_t encode(uint8_t* out, size_t capacity, uint8_t type, uint32_t session_id, uint32_t seq,
              const void* body, size_t body_size, const Signer* signer)
{
    const size_t length = DS5E_DATAGRAM_SIZE(body_size);
    if (length > capacity || length > DS5E_MAX_DATAGRAM) return 0;
    ds5e_header h{};
    memcpy(h.magic, DS5E_MAGIC, sizeof h.magic);
    h.version = DS5E_PROTOCOL_VERSION;
    h.type = type;
    h.length = static_cast<uint16_t>(length);
    h.session_id = session_id;
    h.seq = seq;
    memcpy(out, &h, sizeof h);
    if (body_size) memcpy(out + DS5E_HEADER_SIZE, body, body_size);
    const TypeInfo* info = type_info(type);
    if (info && info->tagged && signer) {
        signer->sign(out, length);
    } else {
        memset(out + length - DS5E_TAG_SIZE, 0, DS5E_TAG_SIZE);
    }
    return length;
}

Result decode(const uint8_t* data, size_t length, Direction expected, const Signer& signer,
              Header& header, const uint8_t*& body, size_t& body_size)
{
    if (length < DS5E_HEADER_SIZE + DS5E_TAG_SIZE) return Result::TooShort;
    ds5e_header h;
    memcpy(&h, data, sizeof h);
    if (h.length != length) return Result::BadLength;
    if (memcmp(h.magic, DS5E_MAGIC, sizeof h.magic) != 0) return Result::BadMagic;
    if (h.version != DS5E_PROTOCOL_VERSION) return Result::BadVersion;
    const TypeInfo* info = type_info(h.type);
    if (!info) return Result::UnknownType;
    if (info->direction != expected) return Result::WrongDirection;
    const size_t size = length - DS5E_HEADER_SIZE - DS5E_TAG_SIZE;
    if (size < info->body_size) return Result::BodyTooShort;
    if (info->tagged && !signer.verify(data, length)) return Result::BadTag;
    header.type = h.type;
    header.length = h.length;
    header.session_id = h.session_id;
    header.seq = h.seq;
    body = data + DS5E_HEADER_SIZE;
    body_size = size;
    return Result::Ok;
}

}  // namespace wire
}  // namespace ds5e
