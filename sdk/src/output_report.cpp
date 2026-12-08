// The console's DualSense output report. MIT License.
#include "ds5e/output_report.hpp"

#include <cstring>

namespace ds5e {
namespace {

// Byte offsets in the USB report, the report ID at 0.
constexpr size_t kValid0 = 1;
constexpr size_t kValid1 = 2;
constexpr size_t kMotorRight = 3;
constexpr size_t kMotorLeft = 4;
constexpr size_t kMuteLed = 9;
constexpr size_t kRightTrigger = 11;
constexpr size_t kLeftTrigger = 22;
constexpr size_t kValid2 = 39;
constexpr size_t kPlayerLeds = 44;
constexpr size_t kLightbar = 45;

constexpr uint8_t kValid0Vibration = 0x01;     // the motors' values apply
constexpr uint8_t kValid0RightTrigger = 0x04;
constexpr uint8_t kValid0LeftTrigger = 0x08;
constexpr uint8_t kValid1MuteLed = 0x01;
constexpr uint8_t kValid1Lightbar = 0x04;
constexpr uint8_t kValid1PlayerLeds = 0x10;
constexpr uint8_t kValid2Vibration2 = 0x04;    // the same, in newer firmware's form

uint16_t widen(uint8_t v) { return static_cast<uint16_t>(v << 8 | v); }

uint8_t larger(uint8_t a, uint8_t b) { return a > b ? a : b; }

}  // namespace

bool DualSenseOutput::apply(const uint8_t* r, size_t length)
{
    if (length < kReportSize || r[0] != kReportId) return false;
    if ((r[kValid0] & kValid0Vibration) || (r[kValid2] & kValid2Vibration2)) {
        rumble_set = true;
        motor_left = r[kMotorLeft];
        motor_right = r[kMotorRight];
    }
    if (r[kValid0] & kValid0RightTrigger) {
        right_trigger_set = true;
        std::memcpy(right_trigger, r + kRightTrigger, sizeof right_trigger);
    }
    if (r[kValid0] & kValid0LeftTrigger) {
        left_trigger_set = true;
        std::memcpy(left_trigger, r + kLeftTrigger, sizeof left_trigger);
    }
    if (r[kValid1] & kValid1MuteLed) {
        mute_led_set = true;
        mute_led = r[kMuteLed];
    }
    if (r[kValid1] & kValid1Lightbar) {
        lightbar_set = true;
        red = r[kLightbar];
        green = r[kLightbar + 1];
        blue = r[kLightbar + 2];
    }
    if (r[kValid1] & kValid1PlayerLeds) {
        player_leds_set = true;
        player_leds = r[kPlayerLeds] & 0x1F;
    }
    return true;
}

DualSenseOutput DualSenseOutput::from_feedback(const ds5e_feedback& feedback)
{
    DualSenseOutput out;
    out.apply(feedback.output_report, feedback.report_length);
    return out;
}

Rumble rumble_for(const DualSenseOutput& output, uint8_t haptic_left, uint8_t haptic_right)
{
    const uint8_t left = output.rumble_set ? output.motor_left : 0;
    const uint8_t right = output.rumble_set ? output.motor_right : 0;
    Rumble r;
    r.low = widen(larger(left, haptic_left));
    r.high = widen(larger(right, haptic_right));
    return r;
}

int player_number(uint8_t player_leds)
{
    switch (player_leds & 0x1F) {
    case 0x04: return 1;
    case 0x0A: return 2;
    case 0x15: return 3;
    case 0x1B: return 4;
    default: return 0;
    }
}

}  // namespace ds5e
