// The console's DualSense output report (USB report 0x02, 48 bytes) as FEEDBACK carries it: what a
// host shows on its own pad. MIT License.
//
// FEEDBACK's report holds everything the console has set (spec §8.5), so each one is decoded on its
// own (from_feedback). apply() merges by the valid flags as a DualSense does, so it also takes the
// console's own reports one after another. Layout as the Linux hid-playstation driver documents it,
// the report ID at byte 0.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/protocol.h"

namespace ds5e {

struct DualSenseOutput {
    static constexpr uint8_t kReportId = 0x02;
    static constexpr size_t  kReportSize = 48;

    bool    rumble_set = false;  // the motors have been set (compatible vibration)
    uint8_t motor_left = 0;      // low frequency, the heavy motor
    uint8_t motor_right = 0;     // high frequency, the light one
    bool    lightbar_set = false;
    uint8_t red = 0;
    uint8_t green = 0;
    uint8_t blue = 0;
    bool    player_leds_set = false;
    uint8_t player_leds = 0;  // five LEDs, bit 0 the leftmost
    bool    mute_led_set = false;
    uint8_t mute_led = 0;  // 0 off, 1 on, 2 pulsing
    bool    right_trigger_set = false;
    bool    left_trigger_set = false;
    uint8_t right_trigger[11] = {};  // adaptive trigger effects, as sent
    uint8_t left_trigger[11] = {};

    // Merges one report: false, and nothing changed, unless it is a whole USB output report.
    bool apply(const uint8_t* report, size_t length);

    // A FEEDBACK's report on its own: nothing set while its report_length is 0 (before the console's
    // first report, and after a USB reset).
    static DualSenseOutput from_feedback(const ds5e_feedback& feedback);
};

// SDL's rumble, 0 .. 65535 per motor, for what the console asks: the larger of the motors and the
// haptic envelope FEEDBACK carries (provisional), the left side on the low-frequency motor.
struct Rumble {
    uint16_t low = 0;
    uint16_t high = 0;
};
Rumble rumble_for(const DualSenseOutput& output, uint8_t haptic_left, uint8_t haptic_right);

// The player the console shows on the five LEDs, 1 .. 4 (one LED in the middle, two, three, four),
// or 0 for any other pattern.
int player_number(uint8_t player_leds);

}  // namespace ds5e
