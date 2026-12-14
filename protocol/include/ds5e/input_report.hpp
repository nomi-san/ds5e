// The host's controller state written into a DualSense USB input report (spec §7). MIT License.
//
// The board presents the attached DualSense's own input reports with their input fields replaced:
// sticks, triggers and the L2/R2 button bits, the other buttons, the D-pad, the touch points and,
// unless the state takes the pad's own sensors, the motion data. The report counter, the
// timestamps, the battery byte and everything else stay the pad's.
//
// USB input report 0x01, 64 bytes with its ID, by byte offset:
//   1-4 sticks LX LY RX RY, 5-6 triggers L2 R2, 7 report counter,
//   8 D-pad (bits 0-3) and Square, Cross, Circle, Triangle (bits 4-7),
//   9 L1, R1, L2, R2, Create, Options, L3, R3 (bits 0-7),
//   10 PS (bit 0), touchpad click (bit 1), mute (bit 2),
//   16-21 gyro x y z and 22-27 accel x y z (int16, the sensors' raw scale), 28-31 sensor timestamp,
//   33-36 and 37-40 the touch points: a contact byte (bit 7 set while not touching, bits 0-6 the
//   contact identifier), then x (12 bits) and y (12 bits) in three bytes, low bits first,
//   53 battery and charging state.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/protocol.h"

namespace ds5e {

constexpr uint8_t kInputReportId = 0x01;
constexpr size_t  kInputReportSize = 64;
constexpr uint8_t kCalibrationReportId = 0x05;
constexpr size_t  kCalibrationReportSize = 41;  // the feature report with its ID

// Converts the spec's motion units (§7.5) into a DualSense's raw sensor values: the inverse of the
// calibration in the controller's feature report 0x05, which the console applies to them.
class ImuCalibration {
public:
    ImuCalibration();  // nominal: 16 raw units per °/s, 8192 per g, no offsets

    // Takes a feature report 0x05, its ID first. False, keeping the calibration as it was, for a
    // report that is too short or whose ranges cannot be inverted.
    bool parse(const uint8_t* report, size_t length);
    bool from_pad() const { return from_pad_; }

    int16_t gyro_raw(int axis, int16_t units) const;   // units: 1/16 °/s; axis 0 x, 1 y, 2 z
    int16_t accel_raw(int axis, int16_t units) const;  // units: 1/4096 g

private:
    struct Axis {  // raw = (units × raw_span + offset) / unit_span, rounded
        int32_t unit_span;
        int32_t raw_span;
        int32_t offset;  // the raw zero point times unit_span
    };
    Axis gyro_[3];
    Axis accel_[3];
    bool from_pad_ = false;
};

// Writes controller states into input reports. A touch point that becomes active gets a new contact
// identifier, as a DualSense gives each new touch its own.
class InputComposer {
public:
    void set_calibration(const ImuCalibration& calibration) { calibration_ = calibration; }
    const ImuCalibration& calibration() const { return calibration_; }

    // report: a whole input report (kInputReportSize bytes, ID 0x01), changed in place.
    void apply(const ds5e_state& state, uint8_t* report);

private:
    struct Touch {
        bool     active = false;
        uint8_t  id = 0;
        uint16_t x = 0;
        uint16_t y = 0;
    };
    ImuCalibration calibration_;
    Touch          touch_[2];
    uint8_t        next_id_ = 0;
};

}  // namespace ds5e
