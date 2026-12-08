// Pads, keyboards and the console's output report, as a host turns them into input and back.
// MIT License.
#include <cstdio>
#include <cstring>

#include "ds5e/keyboard.hpp"
#include "ds5e/output_report.hpp"
#include "ds5e/pad.hpp"
#include "test.hpp"

using namespace ds5e;

TEST(pad_axes_and_triggers)
{
    CHECK_EQ(stick_byte(-32768), 0u);
    CHECK_EQ(stick_byte(0), 128u);
    CHECK_EQ(stick_byte(32767), 255u);
    CHECK_EQ(stick_byte(-1), 127u);
    CHECK_EQ(trigger_byte(0), 0u);
    CHECK_EQ(trigger_byte(-5), 0u);
    CHECK_EQ(trigger_byte(32767), 255u);
    CHECK_EQ(trigger_byte(16384), 128u);
    CHECK_EQ(trigger_byte(1), 0u);
}

TEST(pad_hat_from_dpad)
{
    CHECK_EQ(hat_from_dpad(false, false, false, false), DS5E_HAT_RELEASED);
    CHECK_EQ(hat_from_dpad(true, false, false, false), DS5E_HAT_UP);
    CHECK_EQ(hat_from_dpad(true, false, false, true), DS5E_HAT_UP_RIGHT);
    CHECK_EQ(hat_from_dpad(false, false, false, true), DS5E_HAT_RIGHT);
    CHECK_EQ(hat_from_dpad(false, true, false, true), DS5E_HAT_DOWN_RIGHT);
    CHECK_EQ(hat_from_dpad(false, true, false, false), DS5E_HAT_DOWN);
    CHECK_EQ(hat_from_dpad(false, true, true, false), DS5E_HAT_DOWN_LEFT);
    CHECK_EQ(hat_from_dpad(false, false, true, false), DS5E_HAT_LEFT);
    CHECK_EQ(hat_from_dpad(true, false, true, false), DS5E_HAT_UP_LEFT);
    CHECK_EQ(hat_from_dpad(true, true, false, false), DS5E_HAT_RELEASED);  // opposites cancel
    CHECK_EQ(hat_from_dpad(true, true, true, false), DS5E_HAT_LEFT);
}

TEST(pad_buttons_by_position)
{
    PadReading r;
    r.buttons = PadReading::South | PadReading::East | PadReading::West | PadReading::North | PadReading::Back
                | PadReading::Guide | PadReading::Start | PadReading::LeftStick | PadReading::RightStick
                | PadReading::LeftShoulder | PadReading::RightShoulder | PadReading::Touchpad;
    const ds5e_state s = map_pad(r, PadMapping());
    CHECK_EQ(s.buttons, DS5E_BTN_CROSS | DS5E_BTN_CIRCLE | DS5E_BTN_SQUARE | DS5E_BTN_TRIANGLE | DS5E_BTN_CREATE
                            | DS5E_BTN_PS | DS5E_BTN_OPTIONS | DS5E_BTN_L3 | DS5E_BTN_R3 | DS5E_BTN_L1 | DS5E_BTN_R1
                            | DS5E_BTN_TOUCHPAD);
    CHECK_EQ(s.hat, DS5E_HAT_RELEASED);
    CHECK(s.lx == 128 && s.ly == 128 && s.rx == 128 && s.ry == 128);

    r.buttons = PadReading::Misc1 | PadReading::DpadDown | PadReading::DpadLeft;
    PadMapping m;
    CHECK_EQ(map_pad(r, m).buttons, DS5E_BTN_MUTE);  // a DualSense's own mute
    CHECK_EQ(map_pad(r, m).hat, DS5E_HAT_DOWN_LEFT);
    m.misc1 = PadMapping::Misc1::Touchpad;  // an Xbox pad's Share
    CHECK_EQ(map_pad(r, m).buttons, DS5E_BTN_TOUCHPAD);
    m.misc1 = PadMapping::Misc1::Nothing;
    CHECK_EQ(map_pad(r, m).buttons, 0u);
}

TEST(pad_sticks_triggers_and_deadzone)
{
    PadReading r;
    r.left_x = -32768;
    r.left_y = 32767;
    r.right_x = 600;  // a worn stick's noise
    r.right_y = -400;
    r.left_trigger = 32767;
    r.right_trigger = 0;
    ds5e_state s = map_pad(r, PadMapping());
    CHECK(s.lx == 0 && s.ly == 255);
    CHECK(s.rx == 130 && s.ry == 126);
    CHECK(s.l2 == 255 && s.r2 == 0);
    CHECK_EQ(s.buttons, 0u);  // the board sets the L2 bit itself

    PadMapping m;
    m.stick_deadzone = 0.1f;
    s = map_pad(r, m);
    CHECK(s.rx == 128 && s.ry == 128);  // inside the deadzone: at rest
    CHECK(s.lx == 0 && s.ly == 255);    // full deflection stays full
    r.right_x = 16384;                  // half way: stretched past the deadzone's edge
    r.right_y = 0;
    s = map_pad(r, m);
    CHECK(s.rx > 128 && s.rx < 192);
    CHECK_EQ(s.ry, 128u);
}

TEST(pad_touch_and_motion)
{
    PadReading r;
    r.touch[0] = {true, 0.0f, 0.0f};
    r.touch[1] = {true, 1.0f, 0.5f};
    r.has_motion = true;
    r.gyro[0] = 3.14159265f;  // half a turn a second about x: 180 deg/s
    r.gyro[1] = -1.0f;
    r.accel[1] = 9.80665f;    // lying flat: one g up out of the face
    ds5e_state s = map_pad(r, PadMapping());
    CHECK_EQ(s.flags & (DS5E_STATE_TOUCH0_ACTIVE | DS5E_STATE_TOUCH1_ACTIVE),
             DS5E_STATE_TOUCH0_ACTIVE | DS5E_STATE_TOUCH1_ACTIVE);
    CHECK(s.touch0_x == 0 && s.touch0_y == 0);
    CHECK(s.touch1_x == 1919 && s.touch1_y == 540);
    CHECK_EQ((s.flags & DS5E_STATE_IMU_MASK) >> DS5E_STATE_IMU_SHIFT, DS5E_IMU_HOST);
    const int16_t gyro0 = s.gyro[0];
    const int16_t gyro1 = s.gyro[1];
    const int16_t accel1 = s.accel[1];
    CHECK_EQ(gyro0, 180 * DS5E_GYRO_UNITS_PER_DPS);
    CHECK_EQ(gyro1, -917);  // -57.3 deg/s
    CHECK_EQ(accel1, DS5E_ACCEL_UNITS_PER_G);

    PadMapping m;
    m.motion = false;
    s = map_pad(r, m);
    CHECK_EQ((s.flags & DS5E_STATE_IMU_MASK) >> DS5E_STATE_IMU_SHIFT, DS5E_IMU_NEUTRAL);
    const int16_t still = s.gyro[0];
    CHECK_EQ(still, 0);

    r.gyro[0] = 1000.0f;  // beyond the wire's range: clamped, not wrapped
    s = map_pad(r, PadMapping());
    const int16_t clamped = s.gyro[0];
    CHECK_EQ(clamped, 32767);
}

namespace {

struct Report {
    uint8_t bytes[DualSenseOutput::kReportSize] = {DualSenseOutput::kReportId};
};

}  // namespace

TEST(output_report_merges_what_each_report_names)
{
    DualSenseOutput out;
    Report rumble;
    rumble.bytes[1] = 0x01 | 0x02;  // compatible vibration, haptics select
    rumble.bytes[3] = 0x40;         // right motor
    rumble.bytes[4] = 0xC0;         // left motor
    rumble.bytes[45] = 0xFF;        // a colour the flags do not name: ignored
    CHECK(out.apply(rumble.bytes, sizeof rumble.bytes));
    CHECK(out.rumble_set && out.motor_left == 0xC0 && out.motor_right == 0x40);
    CHECK(!out.lightbar_set);

    Report light;
    light.bytes[2] = 0x04 | 0x10 | 0x01;  // lightbar, player LEDs, mute LED
    light.bytes[3] = 0x11;                // motors the flags do not name: the last ones stay
    light.bytes[9] = 2;
    light.bytes[44] = 0xE4;               // three bits beyond the five LEDs
    light.bytes[45] = 0x00;
    light.bytes[46] = 0x40;
    light.bytes[47] = 0xFF;
    CHECK(out.apply(light.bytes, sizeof light.bytes));
    CHECK(out.motor_left == 0xC0 && out.motor_right == 0x40);
    CHECK(out.lightbar_set && out.red == 0x00 && out.green == 0x40 && out.blue == 0xFF);
    CHECK(out.player_leds_set && out.player_leds == 0x04);
    CHECK(out.mute_led_set && out.mute_led == 2);

    Report v2;  // newer firmware's vibration flag
    v2.bytes[39] = 0x04;
    v2.bytes[4] = 0x00;
    v2.bytes[3] = 0x00;
    CHECK(out.apply(v2.bytes, sizeof v2.bytes));
    CHECK(out.motor_left == 0 && out.motor_right == 0);

    Report triggers;
    triggers.bytes[1] = 0x04 | 0x08;
    for (int i = 0; i < 11; ++i) {
        triggers.bytes[11 + i] = static_cast<uint8_t>(0x20 + i);
        triggers.bytes[22 + i] = static_cast<uint8_t>(0x40 + i);
    }
    CHECK(out.apply(triggers.bytes, sizeof triggers.bytes));
    CHECK(out.right_trigger_set && out.right_trigger[0] == 0x20 && out.right_trigger[10] == 0x2A);
    CHECK(out.left_trigger_set && out.left_trigger[0] == 0x40 && out.left_trigger[10] == 0x4A);

    // Not an output report: nothing changes.
    Report other;
    other.bytes[0] = 0x31;
    other.bytes[2] = 0x04;
    CHECK(!out.apply(other.bytes, sizeof other.bytes));
    CHECK(!out.apply(light.bytes, 47));
    CHECK_EQ(out.blue, 0xFFu);
}

TEST(output_report_rumble)
{
    DualSenseOutput out;
    Rumble r = rumble_for(out, 0, 0);
    CHECK(r.low == 0 && r.high == 0);
    r = rumble_for(out, 0x80, 0x10);  // the haptic envelope alone
    CHECK(r.low == 0x8080 && r.high == 0x1010);
    Report rumble;
    rumble.bytes[1] = 0x01;
    rumble.bytes[3] = 0x20;
    rumble.bytes[4] = 0xFF;
    out.apply(rumble.bytes, sizeof rumble.bytes);
    r = rumble_for(out, 0x80, 0x30);  // the larger of each pair
    CHECK(r.low == 0xFFFF && r.high == 0x3030);
}

TEST(output_report_from_feedback)
{
    ds5e_feedback f{};
    DualSenseOutput out = DualSenseOutput::from_feedback(f);  // nothing set yet
    CHECK(!out.rumble_set && !out.lightbar_set && !out.player_leds_set);
    f.report_length = DS5E_OUTPUT_REPORT_SIZE;
    f.output_report[0] = 0x02;
    f.output_report[1] = 0x01;
    f.output_report[2] = 0x04;
    f.output_report[4] = 0x80;
    f.output_report[47] = 0x7F;
    out = DualSenseOutput::from_feedback(f);
    CHECK(out.rumble_set && out.motor_left == 0x80);
    CHECK(out.lightbar_set && out.blue == 0x7F);
    f.report_length = 0;  // after a USB reset: nothing from before stays
    std::memset(f.output_report, 0, sizeof f.output_report);
    out = DualSenseOutput::from_feedback(f);
    CHECK(!out.rumble_set && !out.lightbar_set);
    CHECK(rumble_for(out, 0, 0).low == 0);
}

TEST(output_report_player_number)
{
    CHECK_EQ(player_number(0x04), 1);
    CHECK_EQ(player_number(0x0A), 2);
    CHECK_EQ(player_number(0x15), 3);
    CHECK_EQ(player_number(0x1B), 4);
    CHECK_EQ(player_number(0x24), 1);  // bits beyond the five LEDs do not count
    CHECK_EQ(player_number(0x00), 0);
    CHECK_EQ(player_number(0x1F), 0);
    CHECK_EQ(player_number(0x01), 0);
}

namespace {

constexpr uint16_t kReturn = 40;
constexpr uint16_t kBackspace = 42;
constexpr uint16_t kLeft = 80;
constexpr uint16_t kRight = 79;
constexpr uint16_t kUp = 82;
constexpr uint16_t kInsert = 73;
constexpr uint16_t kRightBracket = 48;
constexpr uint16_t kDigit1 = 30;
constexpr uint16_t kZ = 29;
constexpr uint16_t kQ = 20;

ds5e_state neutral()
{
    ds5e_state s;
    ds5e_state_set_neutral(&s);
    return s;
}

ds5e_state keys(const KeyboardPad& pad, uint64_t now)
{
    ds5e_state s = neutral();
    pad.apply(s, now);
    return s;
}

}  // namespace

TEST(keyboard_presets_are_complete)
{
    size_t count = 0;
    const KeyPreset* presets = key_presets(count);
    CHECK_EQ(count, 2u);
    for (size_t p = 0; p < count; ++p) {
        // Every action but None has a key, and no key does two things.
        bool seen[static_cast<size_t>(PadAction::Count)] = {};
        for (size_t i = 0; i < presets[p].count; ++i) {
            seen[static_cast<size_t>(presets[p].bindings[i].action)] = true;
            for (size_t j = i + 1; j < presets[p].count; ++j)
                CHECK(presets[p].bindings[i].usage != presets[p].bindings[j].usage);
        }
        for (size_t a = 1; a < static_cast<size_t>(PadAction::Count); ++a) {
            // chiaki-ng has no default for the mute button.
            if (presets[p].name == "chiaki" && a == static_cast<size_t>(PadAction::Mute)) continue;
            if (!seen[a]) std::printf("  %.*s has no key for %s\n", static_cast<int>(presets[p].name.size()),
                                      presets[p].name.data(), to_string(static_cast<PadAction>(a)));
            CHECK(seen[a]);
        }
    }
    CHECK(find_key_preset("chiaki") != nullptr);
    CHECK(find_key_preset("epsxe") != nullptr);
    CHECK(find_key_preset("nope") == nullptr);
}

TEST(keyboard_chiaki_and_epsxe_defaults)
{
    KeyboardPad chiaki(*find_key_preset("chiaki"));
    CHECK(chiaki.key(kReturn, true, 0));
    CHECK(chiaki.key(kDigit1, true, 0));         // L2
    CHECK(chiaki.key(kInsert, true, 0));         // left stick up
    CHECK(chiaki.key(kRightBracket, true, 0));   // left stick right
    CHECK(!chiaki.key(kZ, true, 0));             // not bound in this preset
    ds5e_state s = keys(chiaki, 1000);
    CHECK_EQ(s.buttons, DS5E_BTN_CROSS);
    CHECK_EQ(s.l2, 255u);
    CHECK(s.lx == 255 && s.ly == 0);
    CHECK(s.rx == 128 && s.ry == 128);

    KeyboardPad epsxe(*find_key_preset("epsxe"));
    CHECK(epsxe.key(kZ, true, 0));  // Cross
    CHECK(epsxe.key(kQ, true, 0));  // L2
    s = keys(epsxe, 1000);
    CHECK_EQ(s.buttons, DS5E_BTN_CROSS);
    CHECK_EQ(s.l2, 255u);
}

TEST(keyboard_short_taps_are_held_60ms)
{
    KeyboardPad pad(*find_key_preset("chiaki"));
    pad.key(kBackspace, true, 1000);
    pad.key(kBackspace, false, 3000);  // a 2 ms tap
    CHECK_EQ(keys(pad, 3000).buttons, DS5E_BTN_CIRCLE);
    CHECK_EQ(keys(pad, 60999).buttons, DS5E_BTN_CIRCLE);
    CHECK_EQ(keys(pad, 61000).buttons, 0u);
    auto next = pad.next_change(3000);
    CHECK(next.has_value() && *next == 61000);
    CHECK(!pad.next_change(61000).has_value());

    // A long press ends when the key does.
    pad.key(kBackspace, true, 100000);
    pad.key(kBackspace, false, 300000);
    CHECK_EQ(keys(pad, 300000).buttons, 0u);
    CHECK(!pad.next_change(300000).has_value());

    // Repeats are not presses.
    pad.key(kReturn, true, 400000);
    pad.key(kReturn, true, 430000);
    pad.key(kReturn, false, 401000);
    CHECK_EQ(keys(pad, 450000).buttons, DS5E_BTN_CROSS);
    CHECK_EQ(keys(pad, 460000).buttons, 0u);
}

TEST(keyboard_dpad_sticks_and_release_all)
{
    KeyboardPad pad(*find_key_preset("chiaki"));
    pad.key(kLeft, true, 0);
    pad.key(kRight, true, 0);  // opposites cancel
    pad.key(kUp, true, 0);
    CHECK_EQ(keys(pad, 0).hat, DS5E_HAT_UP);

    // The pad's own d-pad stands while no d-pad key is held.
    KeyboardPad idle(*find_key_preset("chiaki"));
    ds5e_state s = neutral();
    s.hat = DS5E_HAT_DOWN;
    s.lx = 40;
    idle.apply(s, 0);
    CHECK_EQ(s.hat, DS5E_HAT_DOWN);
    CHECK_EQ(s.lx, 40u);

    pad.release_all(500000);  // long after the presses: nothing left held
    s = keys(pad, 500000);
    CHECK_EQ(s.hat, DS5E_HAT_RELEASED);
    CHECK_EQ(s.buttons, 0u);
}
