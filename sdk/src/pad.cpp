// A gamepad's readings as the controller state. MIT License.
#include "ds5e/pad.hpp"

#include <cmath>

namespace ds5e {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kStandardGravity = 9.80665f;

int16_t clamp16(float v)
{
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    return static_cast<int16_t>(std::lround(v));
}

uint16_t touch_coordinate(float v, uint16_t size)
{
    const float scaled = v * static_cast<float>(size - 1);
    if (scaled <= 0) return 0;
    if (scaled >= static_cast<float>(size - 1)) return static_cast<uint16_t>(size - 1);
    return static_cast<uint16_t>(std::lround(scaled));
}

// A radial deadzone that keeps the full range: inside it the stick rests, outside it the distance
// past its edge is stretched back to the whole travel.
void apply_deadzone(int16_t& x, int16_t& y, float deadzone)
{
    if (deadzone <= 0) return;
    const float fx = static_cast<float>(x) / 32767.0f;
    const float fy = static_cast<float>(y) / 32767.0f;
    const float distance = std::sqrt(fx * fx + fy * fy);
    if (distance <= deadzone) {
        x = 0;
        y = 0;
        return;
    }
    // Each axis saturates on its own, so a stick pushed into a corner of a square gate stays there.
    const float scale = (distance - deadzone) / (1.0f - deadzone) / distance;
    x = clamp16(fx * scale * 32767.0f);
    y = clamp16(fy * scale * 32767.0f);
}

}  // namespace

uint8_t stick_byte(int16_t v) { return static_cast<uint8_t>((static_cast<int32_t>(v) + 32768) >> 8); }

uint8_t trigger_byte(int16_t v)
{
    if (v <= 0) return 0;
    return static_cast<uint8_t>((static_cast<int32_t>(v) * 255 + 16383) / 32767);
}

uint8_t hat_from_dpad(bool up, bool down, bool left, bool right)
{
    if (up && down) up = down = false;
    if (left && right) left = right = false;
    if (up) return right ? DS5E_HAT_UP_RIGHT : left ? DS5E_HAT_UP_LEFT : DS5E_HAT_UP;
    if (down) return right ? DS5E_HAT_DOWN_RIGHT : left ? DS5E_HAT_DOWN_LEFT : DS5E_HAT_DOWN;
    if (right) return DS5E_HAT_RIGHT;
    if (left) return DS5E_HAT_LEFT;
    return DS5E_HAT_RELEASED;
}

ds5e_state map_pad(const PadReading& r, const PadMapping& m)
{
    ds5e_state s;
    ds5e_state_set_neutral(&s);

    static constexpr struct {
        uint32_t from;
        uint32_t to;
    } kButtons[] = {
        {PadReading::South, DS5E_BTN_CROSS},        {PadReading::East, DS5E_BTN_CIRCLE},
        {PadReading::West, DS5E_BTN_SQUARE},        {PadReading::North, DS5E_BTN_TRIANGLE},
        {PadReading::Back, DS5E_BTN_CREATE},        {PadReading::Guide, DS5E_BTN_PS},
        {PadReading::Start, DS5E_BTN_OPTIONS},      {PadReading::LeftStick, DS5E_BTN_L3},
        {PadReading::RightStick, DS5E_BTN_R3},      {PadReading::LeftShoulder, DS5E_BTN_L1},
        {PadReading::RightShoulder, DS5E_BTN_R1},   {PadReading::Touchpad, DS5E_BTN_TOUCHPAD},
    };
    for (const auto& b : kButtons) {
        if (r.buttons & b.from) s.buttons |= b.to;
    }
    if (r.buttons & PadReading::Misc1) {
        if (m.misc1 == PadMapping::Misc1::Mute) s.buttons |= DS5E_BTN_MUTE;
        if (m.misc1 == PadMapping::Misc1::Touchpad) s.buttons |= DS5E_BTN_TOUCHPAD;
    }
    s.hat = hat_from_dpad(r.buttons & PadReading::DpadUp, r.buttons & PadReading::DpadDown,
                          r.buttons & PadReading::DpadLeft, r.buttons & PadReading::DpadRight);

    int16_t lx = r.left_x;
    int16_t ly = r.left_y;
    int16_t rx = r.right_x;
    int16_t ry = r.right_y;
    apply_deadzone(lx, ly, m.stick_deadzone);
    apply_deadzone(rx, ry, m.stick_deadzone);
    s.lx = stick_byte(lx);
    s.ly = stick_byte(ly);
    s.rx = stick_byte(rx);
    s.ry = stick_byte(ry);
    // The board sets the L2 and R2 bits itself from these (spec §7.2).
    s.l2 = trigger_byte(r.left_trigger);
    s.r2 = trigger_byte(r.right_trigger);

    if (r.touch[0].down) {
        s.flags |= DS5E_STATE_TOUCH0_ACTIVE;
        s.touch0_x = touch_coordinate(r.touch[0].x, DS5E_TOUCH_WIDTH);
        s.touch0_y = touch_coordinate(r.touch[0].y, DS5E_TOUCH_HEIGHT);
    }
    if (r.touch[1].down) {
        s.flags |= DS5E_STATE_TOUCH1_ACTIVE;
        s.touch1_x = touch_coordinate(r.touch[1].x, DS5E_TOUCH_WIDTH);
        s.touch1_y = touch_coordinate(r.touch[1].y, DS5E_TOUCH_HEIGHT);
    }

    if (m.motion && r.has_motion) {
        constexpr float kGyroUnits = 180.0f / kPi * DS5E_GYRO_UNITS_PER_DPS;
        constexpr float kAccelUnits = static_cast<float>(DS5E_ACCEL_UNITS_PER_G) / kStandardGravity;
        for (int i = 0; i < 3; ++i) {
            s.gyro[i] = clamp16(r.gyro[i] * kGyroUnits);
            s.accel[i] = clamp16(r.accel[i] * kAccelUnits);
        }
        s.flags |= static_cast<uint8_t>(DS5E_IMU_HOST << DS5E_STATE_IMU_SHIFT);
    }
    return s;
}

}  // namespace ds5e
