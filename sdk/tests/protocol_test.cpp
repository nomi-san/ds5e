// Checks protocol.h against the byte layout in docs/input-protocol.md. MIT License.
#include <ds5e/protocol.h>

#include <cstdio>
#include <cstring>

extern "C" {
size_t ds5e_c_sizeof_state(void);
size_t ds5e_c_sizeof_status(void);
size_t ds5e_c_sizeof_feedback(void);
size_t ds5e_c_sizeof_challenge(void);
}

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

}  // namespace

int main()
{
    // The C and the C++ compiler agree on every layout.
    check(ds5e_c_sizeof_state() == sizeof(ds5e_state), "C/C++ ds5e_state size");
    check(ds5e_c_sizeof_status() == sizeof(ds5e_status), "C/C++ ds5e_status size");
    check(ds5e_c_sizeof_feedback() == sizeof(ds5e_feedback), "C/C++ ds5e_feedback size");
    check(ds5e_c_sizeof_challenge() == sizeof(ds5e_challenge), "C/C++ ds5e_challenge size");

    // A STATE datagram, byte for byte (spec sections 3 and 7).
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

    check(h.length == 72, "STATE datagram is 72 bytes");
    check(std::memcmp(d, "DS5E", 4) == 0, "magic at 0");
    check(d[4] == 1 && d[5] == 0x03, "version and type at 4, 5");
    check(d[6] == 72 && d[7] == 0, "length little-endian at 6");
    check(d[8] == 0x44 && d[11] == 0x11, "session_id little-endian at 8");
    check(d[12] == 7, "seq at 12");
    check(d[16] == 0xD4 && d[19] == 0xA1, "host_time_us little-endian at body 0");
    check(d[20] == 0x02 && d[21] == 0x10, "buttons: Cross is bit 1, PS bit 12");
    check(d[24] == 128 && d[27] == 128, "sticks centered at body 8..11");
    check(d[28] == 0 && d[29] == 0, "triggers released at body 12, 13");
    check(d[30] == DS5E_HAT_RELEASED, "hat released at body 14");
    check(d[31] == 0, "no touch, neutral IMU at body 15");

    if (failures == 0)
        std::printf("protocol layout: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
