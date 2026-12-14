// The host's controller state written into a DualSense USB input report (spec §7). MIT License.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "ds5e/input_report.hpp"
#include "test.hpp"

using ds5e::ImuCalibration;
using ds5e::InputComposer;

namespace {

// A real DualSense input report (USB, report 0x01) as a base: the pad at rest, untouched.
const uint8_t kPadReport[ds5e::kInputReportSize] = {
    0x01, 0x7f, 0x7c, 0x80, 0x7d, 0x00, 0x00, 0x7f, 0x08, 0x00, 0x00, 0x00, 0x38, 0xcb, 0x88, 0xc6,
    0xff, 0xff, 0xfc, 0xff, 0xfe, 0xff, 0xcd, 0xff, 0xab, 0x1f, 0x73, 0x04, 0x73, 0x49, 0xbe, 0x17,
    0x2d, 0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x09, 0x09, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x24, 0x5e, 0xbe, 0x17, 0x12, 0x08, 0x00, 0x9c, 0x46, 0xc8, 0x94, 0x88, 0x7f, 0xf6, 0xe7,
};

// The same controller's calibration, feature report 0x05.
const uint8_t kCalibration[ds5e::kCalibrationReportSize] = {
    0x05, 0xfe, 0xff, 0x01, 0x00, 0x00, 0x00, 0x7b, 0x22, 0x82, 0xdd, 0xc0, 0x22, 0x44, 0xdd, 0xfc,
    0x22, 0x05, 0xdd, 0x1c, 0x02, 0x1c, 0x02, 0x48, 0x20, 0x72, 0xe0, 0x8a, 0x1f, 0xf8, 0xdf, 0xf5,
    0x1f, 0x0a, 0xe0, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00,
};

struct Report {
    uint8_t b[ds5e::kInputReportSize];
    Report() { memcpy(b, kPadReport, sizeof b); }
    int16_t s16(size_t at) const { return static_cast<int16_t>(static_cast<uint16_t>(b[at] | b[at + 1] << 8)); }
};

ds5e_state neutral()
{
    ds5e_state s;
    ds5e_state_set_neutral(&s);
    return s;
}

// The bytes the composer leaves alone: counter, reserved and counter bytes 11-15, the sensor
// timestamp, 32, 41-63 (battery among them).
void check_pad_bytes_kept(const Report& r)
{
    CHECK_EQ(r.b[0], 0x01);
    CHECK_EQ(r.b[7], kPadReport[7]);
    CHECK_BYTES(r.b + 11, kPadReport + 11, 5);
    CHECK_BYTES(r.b + 28, kPadReport + 28, 5);
    CHECK_BYTES(r.b + 41, kPadReport + 41, 23);
}

}  // namespace

TEST(input_report_neutral_state_replaces_only_the_input_fields)
{
    InputComposer c;
    Report r;
    c.apply(neutral(), r.b);
    const uint8_t sticks_and_triggers[6] = {0x80, 0x80, 0x80, 0x80, 0x00, 0x00};
    CHECK_BYTES(r.b + 1, sticks_and_triggers, 6);
    CHECK_EQ(r.b[8], 0x08);  // D-pad released, no face buttons
    CHECK_EQ(r.b[9], 0x00);
    CHECK_EQ(r.b[10], 0x00);
    // Neutral motion through the nominal calibration: no rotation, +1 g on y.
    CHECK_EQ(r.s16(16), 0);
    CHECK_EQ(r.s16(18), 0);
    CHECK_EQ(r.s16(20), 0);
    CHECK_EQ(r.s16(22), 0);
    CHECK_EQ(r.s16(24), 8192);
    CHECK_EQ(r.s16(26), 0);
    const uint8_t no_touch[8] = {0x80, 0, 0, 0, 0x80, 0, 0, 0};
    CHECK_BYTES(r.b + 33, no_touch, 8);
    check_pad_bytes_kept(r);
}

TEST(input_report_buttons_land_on_the_controllers_bits)
{
    struct Case {
        uint32_t button;
        size_t   byte;
        uint8_t  bit;
    };
    const Case cases[] = {
        {DS5E_BTN_SQUARE, 8, 0x10}, {DS5E_BTN_CROSS, 8, 0x20},   {DS5E_BTN_CIRCLE, 8, 0x40},
        {DS5E_BTN_TRIANGLE, 8, 0x80}, {DS5E_BTN_L1, 9, 0x01},    {DS5E_BTN_R1, 9, 0x02},
        {DS5E_BTN_CREATE, 9, 0x10}, {DS5E_BTN_OPTIONS, 9, 0x20}, {DS5E_BTN_L3, 9, 0x40},
        {DS5E_BTN_R3, 9, 0x80},     {DS5E_BTN_PS, 10, 0x01},     {DS5E_BTN_TOUCHPAD, 10, 0x02},
        {DS5E_BTN_MUTE, 10, 0x04},
    };
    for (const Case& k : cases) {
        InputComposer c;
        Report r;
        ds5e_state s = neutral();
        s.buttons = k.button;
        c.apply(s, r.b);
        const uint8_t expect8 = static_cast<uint8_t>(0x08 | (k.byte == 8 ? k.bit : 0));
        CHECK_EQ(r.b[8], expect8);
        CHECK_EQ(r.b[9], k.byte == 9 ? k.bit : 0);
        CHECK_EQ(r.b[10], k.byte == 10 ? k.bit : 0);
    }

    // Reserved state bits do nothing; the triggers set their own button bits; byte 10's upper bits
    // stay the pad's.
    InputComposer c;
    Report r;
    r.b[10] = 0xF0;
    ds5e_state s = neutral();
    s.buttons = 0xFFFF8000u | (1u << 6) | (1u << 7);
    s.l2 = 1;
    s.r2 = 255;
    s.hat = DS5E_HAT_DOWN_LEFT;
    c.apply(s, r.b);
    CHECK_EQ(r.b[5], 1);
    CHECK_EQ(r.b[6], 255);
    CHECK_EQ(r.b[8], DS5E_HAT_DOWN_LEFT);
    CHECK_EQ(r.b[9], 0x0C);
    CHECK_EQ(r.b[10], 0xF0);

    s.hat = 9;  // above 8 counts as released
    c.apply(s, r.b);
    CHECK_EQ(r.b[8], DS5E_HAT_RELEASED);
}

TEST(input_report_touch_points_get_new_contacts_and_packed_positions)
{
    InputComposer c;
    Report r;
    ds5e_state s = neutral();
    s.flags = DS5E_STATE_TOUCH0_ACTIVE;
    s.touch0_x = 1919;
    s.touch0_y = 1079;
    c.apply(s, r.b);
    const uint8_t first[4] = {0x00, 0x7F, 0x77, 0x43};  // id 0, x 0x77F, y 0x437
    CHECK_BYTES(r.b + 33, first, 4);
    CHECK_EQ(r.b[37], 0x80);

    s.touch0_x = 2000;  // beyond the pad: the last column and row
    s.touch0_y = 5000;
    c.apply(s, r.b);
    CHECK_BYTES(r.b + 33, first, 4);  // same contact while it lasts

    s.flags = DS5E_STATE_TOUCH1_ACTIVE;  // point 0 lifts, point 1 lands
    s.touch1_x = 0x123;
    s.touch1_y = 0x345;
    c.apply(s, r.b);
    const uint8_t lifted[4] = {0x80, 0x7F, 0x77, 0x43};  // bit 7 set, the last position kept
    const uint8_t second[4] = {0x01, 0x23, 0x51, 0x34};
    CHECK_BYTES(r.b + 33, lifted, 4);
    CHECK_BYTES(r.b + 37, second, 4);

    s.flags = DS5E_STATE_TOUCH0_ACTIVE | DS5E_STATE_TOUCH1_ACTIVE;  // point 0 again: a new contact
    c.apply(s, r.b);
    CHECK_EQ(r.b[33], 0x02);
    CHECK_EQ(r.b[37], 0x01);
}

TEST(input_report_calibration_from_the_pad_inverts_its_ranges)
{
    ImuCalibration cal;
    CHECK(!cal.from_pad());
    CHECK(cal.parse(kCalibration, sizeof kCalibration));
    CHECK(cal.from_pad());

    // +1 g on each axis gives that axis's +1 g reference reading; 0 g its midpoint.
    CHECK_EQ(cal.accel_raw(0, DS5E_ACCEL_UNITS_PER_G), 0x2048);
    CHECK_EQ(cal.accel_raw(1, DS5E_ACCEL_UNITS_PER_G), 0x1f8a);
    CHECK_EQ(cal.accel_raw(2, DS5E_ACCEL_UNITS_PER_G), 0x1ff5);
    CHECK_EQ(cal.accel_raw(1, -DS5E_ACCEL_UNITS_PER_G), static_cast<int16_t>(0xdff8));
    CHECK_EQ(cal.accel_raw(0, 0), 93);  // (8264 + -8078) / 2
    CHECK_EQ(cal.accel_raw(2, -DS5E_ACCEL_UNITS_PER_G), static_cast<int16_t>(0xe00a));  // odd span: still exact

    // The reference rate (540 °/s each way) gives the reference readings less the offset; 100 °/s
    // about x: 1600 units × 17657 raw / (16 × 1080) = 1634.9.
    CHECK_EQ(cal.gyro_raw(0, 16 * 100), 1635);
    CHECK_EQ(cal.gyro_raw(0, -16 * 100), -1635);
    CHECK_EQ(cal.gyro_raw(1, 0), 0);
    CHECK_EQ(cal.gyro_raw(2, 32767), 32767);  // saturates instead of wrapping

    InputComposer c;
    c.set_calibration(cal);
    Report r;
    c.apply(neutral(), r.b);
    CHECK_EQ(r.s16(22), 93);
    CHECK_EQ(r.s16(24), 0x1f8a);
    CHECK_EQ(r.s16(26), cal.accel_raw(2, 0));  // (8181 + -8182) / 2, rounded

    ds5e_state s = neutral();
    s.flags = DS5E_IMU_HOST << DS5E_STATE_IMU_SHIFT;
    s.gyro[0] = 16 * 100;
    s.accel[0] = 0;
    s.accel[1] = 0;
    s.accel[2] = DS5E_ACCEL_UNITS_PER_G;  // lying on its back: +1 g on z
    c.apply(s, r.b);
    CHECK_EQ(r.s16(16), 1635);
    CHECK_EQ(r.s16(24), cal.accel_raw(1, 0));
    CHECK_EQ(r.s16(26), 0x1ff5);
}

TEST(input_report_rejects_calibrations_it_cannot_invert)
{
    ImuCalibration cal;
    uint8_t bad[sizeof kCalibration];
    memcpy(bad, kCalibration, sizeof bad);
    bad[0] = 0x09;
    CHECK(!cal.parse(bad, sizeof bad));
    CHECK(!cal.parse(kCalibration, 34));  // one byte short of the last accel reference
    memcpy(bad, kCalibration, sizeof bad);
    bad[19] = bad[20] = bad[21] = bad[22] = 0;  // no reference rate
    CHECK(!cal.parse(bad, sizeof bad));
    memcpy(bad, kCalibration, sizeof bad);
    bad[27] = bad[29];  // y's +1 g reading no larger than its -1 g one
    bad[28] = bad[30];
    CHECK(!cal.parse(bad, sizeof bad));
    CHECK(!cal.from_pad());
    CHECK_EQ(cal.accel_raw(1, DS5E_ACCEL_UNITS_PER_G), 8192);  // still nominal
}

TEST(input_report_keeps_the_pads_motion_when_asked)
{
    InputComposer c;
    Report r;
    ds5e_state s = neutral();
    s.flags = DS5E_IMU_PAD << DS5E_STATE_IMU_SHIFT;
    s.gyro[0] = 1000;
    c.apply(s, r.b);
    CHECK_BYTES(r.b + 16, kPadReport + 16, 12);

    s.flags = 3u << DS5E_STATE_IMU_SHIFT;  // reserved: neutral
    c.apply(s, r.b);
    CHECK_EQ(r.s16(16), 0);
    CHECK_EQ(r.s16(24), 8192);
}
