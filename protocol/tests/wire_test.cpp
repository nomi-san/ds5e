// Wire codec: framing, validation (spec §4) and tags, checked against vectors.py. MIT License.
#include <cstring>
#include <vector>

#include "ds5e/wire.hpp"
#include "test.hpp"

using namespace ds5e;
using wire::Direction;
using wire::Result;

namespace {

uint8_t kKey[DS5E_KEY_SIZE];

wire::Signer keyed()
{
    for (size_t i = 0; i < sizeof kKey; ++i) kKey[i] = static_cast<uint8_t>(i);
    wire::Signer s;
    s.set_key(kKey);
    return s;
}

// From vectors.py, which builds them with Python's struct and hmac.
const uint8_t kHello[] = {
    0x44, 0x53, 0x35, 0x45, 0x01, 0x01, 0x48, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
const uint8_t kOpen[] = {
    0x44, 0x53, 0x35, 0x45, 0x01, 0x02, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
    0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0xee, 0xa3, 0x9d, 0x65, 0xc5, 0x83, 0x5c, 0xc3,
    0x34, 0x87, 0xaf, 0xba, 0x2c, 0x10, 0xe6, 0x95,
};
const uint8_t kOpened[] = {
    0x44, 0x53, 0x35, 0x45, 0x01, 0x82, 0x38, 0x00, 0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0x00, 0x00,
    0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01, 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
    0x07, 0x00, 0x00, 0x00, 0x64, 0x00, 0x32, 0x00, 0x67, 0x95, 0x5b, 0x8d, 0x76, 0x4a, 0x8b, 0x29,
    0x31, 0xed, 0xb2, 0xc6, 0xb5, 0x06, 0x0e, 0x3d,
};
const uint8_t kState[] = {
    0x44, 0x53, 0x35, 0x45, 0x01, 0x03, 0x48, 0x00, 0x44, 0x33, 0x22, 0x11, 0x07, 0x00, 0x00, 0x00,
    0xd4, 0xc3, 0xb2, 0xa1, 0x02, 0x10, 0x00, 0x00, 0x80, 0x40, 0xc8, 0x80, 0x00, 0xff, 0x02, 0x05,
    0xc0, 0x03, 0x1c, 0x02, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0xe0, 0xff, 0x30, 0x00, 0x00, 0x00,
    0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc2, 0xa1, 0x78, 0xcb, 0x1e, 0x93, 0xa3, 0x03,
    0xe3, 0x94, 0xca, 0x1d, 0x79, 0x23, 0x6e, 0xf0,
};
const uint8_t kResync[] = {
    0x44, 0x53, 0x35, 0x45, 0x01, 0x85, 0x20, 0x00, 0xef, 0xbe, 0xad, 0xde, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

ds5e_state vector_state()
{
    ds5e_state s{};
    s.host_time_us = 0xA1B2C3D4u;
    s.buttons = DS5E_BTN_CROSS | DS5E_BTN_PS;
    s.lx = 128;
    s.ly = 64;
    s.rx = 200;
    s.ry = 128;
    s.l2 = 0;
    s.r2 = 255;
    s.hat = DS5E_HAT_RIGHT;
    s.flags = DS5E_STATE_TOUCH0_ACTIVE | (DS5E_IMU_HOST << DS5E_STATE_IMU_SHIFT);
    s.touch0_x = 960;
    s.touch0_y = 540;
    s.gyro[0] = 16;
    s.gyro[1] = -32;
    s.gyro[2] = 48;
    s.accel[1] = 4096;
    return s;
}

ds5e_open vector_open()
{
    ds5e_open o{};
    o.board_nonce = 0x0123456789ABCDEFull;
    o.host_nonce = 0xFEDCBA9876543210ull;
    o.subscribe = DS5E_SUB_STATUS | DS5E_SUB_FEEDBACK_REPORT | DS5E_SUB_FEEDBACK_HAPTICS;
    o.failsafe_ms = 100;
    return o;
}

struct Decoded {
    Result         result;
    wire::Header   header;
    const uint8_t* body = nullptr;
    size_t         body_size = 0;
};

Decoded decode(const uint8_t* data, size_t length, Direction d, const wire::Signer& s)
{
    Decoded out{};
    out.result = wire::decode(data, length, d, s, out.header, out.body, out.body_size);
    return out;
}

Decoded decode(const std::vector<uint8_t>& v, Direction d, const wire::Signer& s)
{
    return decode(v.data(), v.size(), d, s);
}

}  // namespace

TEST(wire_encode_matches_vectors)
{
    const wire::Signer s = keyed();
    uint8_t out[DS5E_MAX_DATAGRAM];

    ds5e_hello hello{};
    hello.min_version = 1;
    hello.max_version = 1;
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_HELLO, 0, 0, &hello, sizeof hello, &s), sizeof kHello);
    CHECK_BYTES(out, kHello, sizeof kHello);

    const ds5e_open open = vector_open();
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_OPEN, 0, 0, &open, sizeof open, &s), sizeof kOpen);
    CHECK_BYTES(out, kOpen, sizeof kOpen);

    ds5e_opened opened{};
    opened.board_nonce = open.board_nonce;
    opened.host_nonce = open.host_nonce;
    opened.subscribe = open.subscribe;
    opened.failsafe_ms = 100;
    opened.status_interval_ms = DS5E_STATUS_INTERVAL_MS;
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_OPENED, 0x11223344u, 0, &opened, sizeof opened, &s),
             sizeof kOpened);
    CHECK_BYTES(out, kOpened, sizeof kOpened);

    const ds5e_state state = vector_state();
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_STATE, 0x11223344u, 7, &state, sizeof state, &s), sizeof kState);
    CHECK_BYTES(out, kState, sizeof kState);

    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_RESYNC, 0xDEADBEEFu, 0, nullptr, 0, &s), sizeof kResync);
    CHECK_BYTES(out, kResync, sizeof kResync);
}

TEST(wire_decode_reads_vectors)
{
    const wire::Signer s = keyed();
    Decoded d = decode(kState, sizeof kState, Direction::HostToBoard, s);
    CHECK_EQ(d.result, Result::Ok);
    CHECK_EQ(d.header.type, DS5E_MSG_STATE);
    CHECK_EQ(d.header.length, 72u);
    CHECK_EQ(d.header.session_id, 0x11223344u);
    CHECK_EQ(d.header.seq, 7u);
    CHECK_EQ(d.body_size, sizeof(ds5e_state));
    ds5e_state state;
    CHECK(wire::read_body(d.body, d.body_size, state));
    const ds5e_state expected = vector_state();
    CHECK_BYTES(&state, &expected, sizeof state);

    d = decode(kOpened, sizeof kOpened, Direction::BoardToHost, s);
    CHECK_EQ(d.result, Result::Ok);
    CHECK_EQ(d.header.session_id, 0x11223344u);

    d = decode(kResync, sizeof kResync, Direction::BoardToHost, s);
    CHECK_EQ(d.result, Result::Ok);
    CHECK_EQ(d.header.session_id, 0xDEADBEEFu);
    CHECK_EQ(d.body_size, 0u);
}

TEST(wire_type_table_matches_spec)
{
    struct Row {
        uint8_t   type;
        Direction direction;
        bool      tagged;
        uint16_t  body;
    };
    const Row rows[] = {
        {0x01, Direction::HostToBoard, false, 40}, {0x02, Direction::HostToBoard, true, 24},
        {0x03, Direction::HostToBoard, true, 40},  {0x04, Direction::HostToBoard, true, 0},
        {0x81, Direction::BoardToHost, false, 40}, {0x82, Direction::BoardToHost, true, 24},
        {0x83, Direction::BoardToHost, true, 36},  {0x84, Direction::BoardToHost, true, 56},
        {0x85, Direction::BoardToHost, false, 0},
    };
    for (const Row& r : rows) {
        const wire::TypeInfo* info = wire::type_info(r.type);
        CHECK(info != nullptr);
        if (!info) continue;
        CHECK_EQ(info->direction, r.direction);
        CHECK_EQ(info->tagged, r.tagged);
        CHECK_EQ(info->body_size, r.body);
    }
    CHECK(wire::type_info(0x00) == nullptr);
    CHECK(wire::type_info(0x05) == nullptr);
    CHECK(wire::type_info(0x80) == nullptr);
    CHECK(wire::type_info(0x86) == nullptr);
}

TEST(wire_encode_rejects_small_buffers)
{
    const wire::Signer s = keyed();
    uint8_t out[DS5E_MAX_DATAGRAM];
    const ds5e_state state = vector_state();
    CHECK_EQ(wire::encode(out, 71, DS5E_MSG_STATE, 1, 1, &state, sizeof state, &s), 0u);
    CHECK_EQ(wire::encode(out, 72, DS5E_MSG_STATE, 1, 1, &state, sizeof state, &s), 72u);
    uint8_t big[DS5E_MAX_DATAGRAM] = {};
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, big, DS5E_MAX_DATAGRAM - 31, &s), 0u);
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, big, DS5E_MAX_DATAGRAM - 32, &s),
             size_t{DS5E_MAX_DATAGRAM});
}

TEST(wire_rejects_malformed_datagrams)
{
    const wire::Signer s = keyed();
    const std::vector<uint8_t> good(kState, kState + sizeof kState);
    CHECK_EQ(decode(good, Direction::HostToBoard, s).result, Result::Ok);

    CHECK_EQ(decode(good.data(), 31, Direction::HostToBoard, s).result, Result::TooShort);
    CHECK_EQ(decode(good.data(), 0, Direction::HostToBoard, s).result, Result::TooShort);

    std::vector<uint8_t> v = good;
    v.push_back(0);  // one byte more than the header says
    CHECK_EQ(decode(v, Direction::HostToBoard, s).result, Result::BadLength);
    CHECK_EQ(decode(good.data(), good.size() - 1, Direction::HostToBoard, s).result, Result::BadLength);

    v = good;
    v[3] = 'F';
    CHECK_EQ(decode(v, Direction::HostToBoard, s).result, Result::BadMagic);

    v = good;
    v[4] = 2;
    CHECK_EQ(decode(v, Direction::HostToBoard, s).result, Result::BadVersion);

    v = good;
    v[5] = 0x7F;
    CHECK_EQ(decode(v, Direction::HostToBoard, s).result, Result::UnknownType);

    CHECK_EQ(decode(good, Direction::BoardToHost, s).result, Result::WrongDirection);

    for (size_t i : {size_t{16}, size_t{40}, size_t{56}, size_t{71}}) {  // body and tag bytes
        v = good;
        v[i] ^= 0x01;
        CHECK_EQ(decode(v, Direction::HostToBoard, s).result, Result::BadTag);
    }

    // A STATE body one byte short, correctly tagged.
    uint8_t out[DS5E_MAX_DATAGRAM];
    const size_t n = wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, good.data() + 16, 39, &s);
    CHECK_EQ(n, 71u);
    CHECK_EQ(decode(out, n, Direction::HostToBoard, s).result, Result::BodyTooShort);
}

TEST(wire_accepts_longer_bodies)
{
    // Spec §11: fields appended in a later minor revision are ignored, and the tag still covers them.
    const wire::Signer s = keyed();
    uint8_t body[sizeof(ds5e_state) + 4];
    const ds5e_state state = vector_state();
    memcpy(body, &state, sizeof state);
    memset(body + sizeof state, 0xAB, 4);
    uint8_t out[DS5E_MAX_DATAGRAM];
    const size_t n = wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, body, sizeof body, &s);
    const Decoded d = decode(out, n, Direction::HostToBoard, s);
    CHECK_EQ(d.result, Result::Ok);
    CHECK_EQ(d.body_size, sizeof body);
    out[n - 20] ^= 0x01;  // inside the extra bytes
    CHECK_EQ(decode(out, n, Direction::HostToBoard, s).result, Result::BadTag);
}

TEST(wire_untagged_messages_carry_zero_tags)
{
    const wire::Signer s = keyed();
    uint8_t out[DS5E_MAX_DATAGRAM];
    ds5e_challenge c{};
    c.board_nonce = 42;
    const size_t n = wire::encode(out, sizeof out, DS5E_MSG_CHALLENGE, 0, 0, &c, sizeof c, &s);
    const uint8_t zeros[DS5E_TAG_SIZE] = {};
    CHECK_BYTES(out + n - DS5E_TAG_SIZE, zeros, DS5E_TAG_SIZE);
    // Receivers do not check the tag of an untagged type.
    out[n - 1] = 0x55;
    CHECK_EQ(decode(out, n, Direction::BoardToHost, s).result, Result::Ok);
}

TEST(wire_development_signer)
{
    wire::Signer dev;  // development mode by default
    CHECK(dev.development());
    uint8_t out[DS5E_MAX_DATAGRAM];
    const ds5e_state state = vector_state();
    const size_t n = wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, &state, sizeof state, &dev);
    const uint8_t zeros[DS5E_TAG_SIZE] = {};
    CHECK_BYTES(out + n - DS5E_TAG_SIZE, zeros, DS5E_TAG_SIZE);
    // Development mode ignores tags, including real ones.
    CHECK_EQ(decode(kState, sizeof kState, Direction::HostToBoard, dev).result, Result::Ok);
    // A keyed receiver rejects zero tags.
    CHECK_EQ(decode(out, n, Direction::HostToBoard, keyed()).result, Result::BadTag);
    // A null signer also writes zero tags.
    CHECK_EQ(wire::encode(out, sizeof out, DS5E_MSG_STATE, 1, 1, &state, sizeof state, nullptr), n);
    CHECK_BYTES(out + n - DS5E_TAG_SIZE, zeros, DS5E_TAG_SIZE);
}

TEST(wire_result_names)
{
    const Result all[] = {Result::Ok,          Result::TooShort,       Result::BadLength,
                          Result::BadMagic,    Result::BadVersion,     Result::UnknownType,
                          Result::WrongDirection, Result::BodyTooShort, Result::BadTag};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
        for (size_t j = i + 1; j < sizeof all / sizeof all[0]; ++j)
            CHECK(std::strcmp(wire::to_string(all[i]), wire::to_string(all[j])) != 0);
    }
}
