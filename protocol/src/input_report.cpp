// The host's controller state written into a DualSense USB input report. MIT License.
// See input_report.hpp.
#include "ds5e/input_report.hpp"

namespace ds5e {
namespace {

constexpr int32_t kNominalGyroRawPerDps = 16;
constexpr int32_t kNominalAccelRawPerG = 8192;

int32_t le16(const uint8_t* p) { return static_cast<int16_t>(static_cast<uint16_t>(p[0] | p[1] << 8)); }

void put16(uint8_t* p, int16_t v)
{
    const uint16_t u = static_cast<uint16_t>(v);
    p[0] = static_cast<uint8_t>(u & 0xFF);
    p[1] = static_cast<uint8_t>(u >> 8);
}

int32_t magnitude(int32_t v) { return v < 0 ? -v : v; }

// n / d rounded to the nearest, halves away from zero; d > 0.
int64_t divide_rounded(int64_t n, int64_t d) { return n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d); }

int16_t saturate(int64_t v) { return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

uint8_t bit_if(bool set, uint8_t bit) { return set ? bit : 0; }

}  // namespace

ImuCalibration::ImuCalibration()
{
    for (int i = 0; i < 3; ++i) {
        gyro_[i] = {DS5E_GYRO_UNITS_PER_DPS, kNominalGyroRawPerDps, 0};
        accel_[i] = {DS5E_ACCEL_UNITS_PER_G, kNominalAccelRawPerG, 0};
    }
}

// Feature report 0x05, by byte offset with the ID at 0: 1-6 gyro offsets x y z; 7-18 for each gyro
// axis the raw readings at a positive and a negative reference rate (x+, x-, y+, y-, z+, z-);
// 19-22 that rate, positive and negative, in °/s; 23-34 for each accel axis the raw readings at
// +1 g and -1 g (x+, x-, y+, y-, z+, z-). The gyro offsets are not applied: how the console uses
// them is not known, and a DualSense's amount to a few raw units, under 0.2 °/s.
bool ImuCalibration::parse(const uint8_t* report, size_t length)
{
    if (!report || length < 35 || report[0] != kCalibrationReportId) return false;
    Axis gyro[3];
    Axis accel[3];
    const int32_t rate_span = le16(report + 19) + le16(report + 21);  // °/s between the references
    if (rate_span <= 0) return false;
    for (int i = 0; i < 3; ++i) {
        const int32_t offset = le16(report + 1 + 2 * i);
        const int32_t raw_span = magnitude(le16(report + 7 + 4 * i) - offset) + magnitude(le16(report + 9 + 4 * i) - offset);
        if (raw_span <= 0) return false;
        gyro[i] = {DS5E_GYRO_UNITS_PER_DPS * rate_span, raw_span, 0};
    }
    for (int i = 0; i < 3; ++i) {
        const int32_t plus = le16(report + 23 + 4 * i);
        const int32_t minus = le16(report + 25 + 4 * i);
        const int32_t raw_span = plus - minus;  // across 2 g
        if (raw_span <= 0) return false;
        // Zero g halfway between the references: (plus + minus) / 2 raw, kept exact so that ±1 g
        // gives the references themselves.
        accel[i] = {2 * DS5E_ACCEL_UNITS_PER_G, raw_span, (plus + minus) * DS5E_ACCEL_UNITS_PER_G};
    }
    for (int i = 0; i < 3; ++i) {
        gyro_[i] = gyro[i];
        accel_[i] = accel[i];
    }
    from_pad_ = true;
    return true;
}

int16_t ImuCalibration::gyro_raw(int axis, int16_t units) const
{
    const Axis& a = gyro_[axis];
    return saturate(divide_rounded(static_cast<int64_t>(units) * a.raw_span + a.offset, a.unit_span));
}

int16_t ImuCalibration::accel_raw(int axis, int16_t units) const
{
    const Axis& a = accel_[axis];
    return saturate(divide_rounded(static_cast<int64_t>(units) * a.raw_span + a.offset, a.unit_span));
}

void InputComposer::apply(const ds5e_state& state, uint8_t* report)
{
    // Copies: the wire struct is packed, so no references into it.
    const uint32_t buttons = state.buttons;
    const uint8_t  flags = state.flags;
    const uint8_t  l2 = state.l2;
    const uint8_t  r2 = state.r2;
    const uint8_t  hat = state.hat > DS5E_HAT_RELEASED ? DS5E_HAT_RELEASED : state.hat;

    report[1] = state.lx;
    report[2] = state.ly;
    report[3] = state.rx;
    report[4] = state.ry;
    report[5] = l2;
    report[6] = r2;
    report[8] = static_cast<uint8_t>(hat | bit_if(buttons & DS5E_BTN_SQUARE, 0x10) | bit_if(buttons & DS5E_BTN_CROSS, 0x20) |
                                     bit_if(buttons & DS5E_BTN_CIRCLE, 0x40) | bit_if(buttons & DS5E_BTN_TRIANGLE, 0x80));
    report[9] = static_cast<uint8_t>(bit_if(buttons & DS5E_BTN_L1, 0x01) | bit_if(buttons & DS5E_BTN_R1, 0x02) |
                                     bit_if(l2 != 0, 0x04) | bit_if(r2 != 0, 0x08) | bit_if(buttons & DS5E_BTN_CREATE, 0x10) |
                                     bit_if(buttons & DS5E_BTN_OPTIONS, 0x20) | bit_if(buttons & DS5E_BTN_L3, 0x40) |
                                     bit_if(buttons & DS5E_BTN_R3, 0x80));
    report[10] = static_cast<uint8_t>((report[10] & 0xF8) | bit_if(buttons & DS5E_BTN_PS, 0x01) |
                                      bit_if(buttons & DS5E_BTN_TOUCHPAD, 0x02) | bit_if(buttons & DS5E_BTN_MUTE, 0x04));

    const unsigned imu = (flags & DS5E_STATE_IMU_MASK) >> DS5E_STATE_IMU_SHIFT;
    if (imu != DS5E_IMU_PAD) {
        int16_t gyro[3] = {0, 0, 0};
        int16_t accel[3] = {0, DS5E_ACCEL_UNITS_PER_G, 0};  // at rest and level (§7.6)
        if (imu == DS5E_IMU_HOST) {
            for (int i = 0; i < 3; ++i) {
                gyro[i] = state.gyro[i];
                accel[i] = state.accel[i];
            }
        }
        for (int i = 0; i < 3; ++i) {
            put16(report + 16 + 2 * i, calibration_.gyro_raw(i, gyro[i]));
            put16(report + 22 + 2 * i, calibration_.accel_raw(i, accel[i]));
        }
    }

    const bool active[2] = {(flags & DS5E_STATE_TOUCH0_ACTIVE) != 0, (flags & DS5E_STATE_TOUCH1_ACTIVE) != 0};
    const uint16_t x[2] = {state.touch0_x, state.touch1_x};
    const uint16_t y[2] = {state.touch0_y, state.touch1_y};
    for (int p = 0; p < 2; ++p) {
        Touch& t = touch_[p];
        if (active[p]) {
            if (!t.active) {
                t.id = next_id_;
                next_id_ = static_cast<uint8_t>((next_id_ + 1) & 0x7F);
            }
            t.x = x[p] < DS5E_TOUCH_WIDTH ? x[p] : DS5E_TOUCH_WIDTH - 1;
            t.y = y[p] < DS5E_TOUCH_HEIGHT ? y[p] : DS5E_TOUCH_HEIGHT - 1;
        }
        t.active = active[p];  // a point that ends keeps its identifier and last position
        uint8_t* q = report + 33 + 4 * p;
        q[0] = static_cast<uint8_t>((t.active ? 0x00 : 0x80) | (t.id & 0x7F));
        q[1] = static_cast<uint8_t>(t.x & 0xFF);
        q[2] = static_cast<uint8_t>(((t.x >> 8) & 0x0F) | ((t.y & 0x0F) << 4));
        q[3] = static_cast<uint8_t>((t.y >> 4) & 0xFF);
    }
}

}  // namespace ds5e
