// A gamepad's readings as the controller state (spec §7, §13). MIT License.
//
// No gamepad library here: a host reads its pads with whatever it has (SDL, XInput, a browser) and
// fills a PadReading in SDL's units and layout, which most of them share.
#pragma once

#include <cstdint>

#include "ds5e/protocol.h"

namespace ds5e {

struct PadReading {
    // By position, as SDL names them, not by the labels printed on a pad.
    enum Button : uint32_t {
        South = 1u << 0,          // Cross, A
        East = 1u << 1,           // Circle, B
        West = 1u << 2,           // Square, X
        North = 1u << 3,          // Triangle, Y
        Back = 1u << 4,           // Create, Share on a DualShock 4, View
        Guide = 1u << 5,          // PS, the Xbox button
        Start = 1u << 6,          // Options, Menu
        LeftStick = 1u << 7,      // L3
        RightStick = 1u << 8,     // R3
        LeftShoulder = 1u << 9,   // L1
        RightShoulder = 1u << 10, // R1
        DpadUp = 1u << 11,
        DpadDown = 1u << 12,
        DpadLeft = 1u << 13,
        DpadRight = 1u << 14,
        Misc1 = 1u << 15,         // a DualSense's mute button, an Xbox Series pad's Share
        Touchpad = 1u << 16,      // the touchpad's click
    };

    struct Finger {
        bool  down = false;
        float x = 0;  // 0 left .. 1 right
        float y = 0;  // 0 top .. 1 bottom
    };

    uint32_t buttons = 0;
    int16_t  left_x = 0;  // -32768 left or up .. 32767 right or down
    int16_t  left_y = 0;
    int16_t  right_x = 0;
    int16_t  right_y = 0;
    int16_t  left_trigger = 0;  // 0 .. 32767
    int16_t  right_trigger = 0;
    Finger   touch[2];
    bool     has_motion = false;
    // The pad's frame: x right, y up out of its face, z toward the player; rotation right-handed.
    float gyro[3] = {};   // rad/s
    float accel[3] = {};  // m/s², gravity included
};

struct PadMapping {
    enum class Misc1 : uint8_t { Mute, Touchpad, Nothing };
    Misc1 misc1 = Misc1::Mute;  // a DualSense's own mute; an Xbox pad's Share is a touchpad click
    float stick_deadzone = 0;   // radial, a share of full deflection (0 .. 1), for a worn stick's noise
    bool  motion = true;        // pass the pad's motion on, when it has any
};

ds5e_state map_pad(const PadReading& reading, const PadMapping& mapping);

// The d-pad's four buttons as a hat (spec §7.3); opposite directions cancel each other.
uint8_t hat_from_dpad(bool up, bool down, bool left, bool right);

// A stick axis, SDL's -32768 .. 32767, as 0 .. 255 with 128 at rest.
uint8_t stick_byte(int16_t v);

// A trigger, SDL's 0 .. 32767, as 0 .. 255.
uint8_t trigger_byte(int16_t v);

}  // namespace ds5e
