// protocol.h and setup.h against the byte layouts in docs/, in C and C++. MIT License.
#include <cstring>

#include "ds5e/protocol.h"
#include "ds5e/setup.h"
#include "test.hpp"

extern "C" {
size_t ds5e_c_sizeof_header(void);
size_t ds5e_c_sizeof_state(void);
size_t ds5e_c_sizeof_status(void);
size_t ds5e_c_sizeof_feedback(void);
size_t ds5e_c_sizeof_challenge(void);
size_t ds5e_c_sizeof_open(void);
size_t ds5e_c_sizeof_setup_info(void);
size_t ds5e_c_sizeof_setup_config(void);
size_t ds5e_c_sizeof_setup_command(void);
}

TEST(layout_c_and_cpp_agree)
{
    CHECK_EQ(ds5e_c_sizeof_header(), sizeof(ds5e_header));
    CHECK_EQ(ds5e_c_sizeof_state(), sizeof(ds5e_state));
    CHECK_EQ(ds5e_c_sizeof_status(), sizeof(ds5e_status));
    CHECK_EQ(ds5e_c_sizeof_feedback(), sizeof(ds5e_feedback));
    CHECK_EQ(ds5e_c_sizeof_challenge(), sizeof(ds5e_challenge));
    CHECK_EQ(ds5e_c_sizeof_open(), sizeof(ds5e_open));
    CHECK_EQ(ds5e_c_sizeof_setup_info(), sizeof(ds5e_setup_info));
    CHECK_EQ(ds5e_c_sizeof_setup_config(), sizeof(ds5e_setup_config));
    CHECK_EQ(ds5e_c_sizeof_setup_command(), sizeof(ds5e_setup_command));
}

TEST(layout_state_datagram_bytes)
{
    ds5e_header h{};
    std::memcpy(h.magic, DS5E_MAGIC, 4);
    h.version = DS5E_PROTOCOL_VERSION;
    h.type = DS5E_MSG_STATE;
    h.length = DS5E_DATAGRAM_SIZE(sizeof(ds5e_state));
    h.session_id = 0x11223344u;
    h.seq = 7;

    ds5e_state s;
    ds5e_state_set_neutral(&s);
    s.host_time_us = 0xA1B2C3D4u;
    s.buttons = DS5E_BTN_CROSS | DS5E_BTN_PS;

    unsigned char d[DS5E_MAX_DATAGRAM] = {};
    std::memcpy(d, &h, sizeof h);
    std::memcpy(d + DS5E_HEADER_SIZE, &s, sizeof s);

    CHECK_EQ(h.length, 72u);
    CHECK(std::memcmp(d, "DS5E", 4) == 0);
    CHECK(d[4] == 1 && d[5] == 0x03);      // version, type
    CHECK(d[6] == 72 && d[7] == 0);        // length, little-endian
    CHECK(d[8] == 0x44 && d[11] == 0x11);  // session_id, little-endian
    CHECK_EQ(d[12], 7u);                   // seq
    CHECK(d[16] == 0xD4 && d[19] == 0xA1); // host_time_us
    CHECK(d[20] == 0x02 && d[21] == 0x10); // buttons: Cross is bit 1, PS bit 12
    CHECK(d[24] == 128 && d[27] == 128);   // sticks centered
    CHECK(d[28] == 0 && d[29] == 0);       // triggers released
    CHECK_EQ(d[30], DS5E_HAT_RELEASED);
    CHECK_EQ(d[31], 0u);                   // no touch, neutral IMU source
}

TEST(layout_neutral_state)
{
    ds5e_state s;
    std::memset(&s, 0xEE, sizeof s);
    ds5e_state_set_neutral(&s);
    CHECK_EQ(s.host_time_us, 0u);
    CHECK_EQ(s.buttons, 0u);
    CHECK(s.lx == 128 && s.ly == 128 && s.rx == 128 && s.ry == 128);
    CHECK(s.l2 == 0 && s.r2 == 0);
    CHECK_EQ(s.hat, DS5E_HAT_RELEASED);
    CHECK_EQ(s.flags, 0u);
    CHECK(s.touch0_x == 0 && s.touch1_y == 0);
    CHECK(s.gyro[0] == 0 && s.accel[2] == 0);
}
