// What a console has set on a DualSense (spec §8.5). MIT License.
#include "ds5e/output_state.hpp"

#include <cstring>

namespace ds5e {
namespace {

// The report's flag bytes ("valid flags"), the report ID at byte 0.
constexpr size_t kFlagBytes[3] = {1, 2, 39};

// A part of the report: the flag bits that name it, the flag bits that go with it, its bytes.
struct Part {
    uint8_t named_by[3];
    uint8_t flags[3];
    uint8_t first;
    uint8_t count;
};

// The table in spec §8.5. The motors are named by compatible vibration (byte 1 bit 0) or its newer
// form (byte 39 bit 2), and the haptics select bit (byte 1 bit 1) goes with them.
constexpr Part kParts[] = {
    {{0x01, 0x00, 0x04}, {0x03, 0x00, 0x04}, 3, 2},    // motors: right, left
    {{0x04, 0x00, 0x00}, {0x04, 0x00, 0x00}, 11, 11},  // right trigger effect
    {{0x08, 0x00, 0x00}, {0x08, 0x00, 0x00}, 22, 11},  // left trigger effect
    {{0x00, 0x01, 0x00}, {0x00, 0x01, 0x00}, 9, 1},    // mute LED
    {{0x00, 0x02, 0x00}, {0x00, 0x02, 0x00}, 10, 1},   // power save control (microphone mute)
    {{0x00, 0x04, 0x00}, {0x00, 0x04, 0x00}, 45, 3},   // lightbar colour
    {{0x00, 0x10, 0x00}, {0x00, 0x10, 0x00}, 44, 1},   // player LEDs
    {{0x00, 0x00, 0x02}, {0x00, 0x00, 0x02}, 42, 1},   // lightbar setup
};
constexpr size_t kPartCount = sizeof kParts / sizeof kParts[0];

bool names(const Part& part, const uint8_t* report)
{
    for (size_t i = 0; i < 3; ++i) {
        if (report[kFlagBytes[i]] & part.named_by[i]) return true;
    }
    return false;
}

}  // namespace

bool OutputState::merge(const uint8_t* report, size_t length)
{
    if (length != kReportSize || report[0] != kReportId) return false;
    uint8_t next[kReportSize];
    std::memcpy(next, report, kReportSize);
    for (size_t p = 0; p < kPartCount; ++p) {
        const Part&    part = kParts[p];
        const uint32_t bit = 1u << p;
        if (names(part, report)) {
            named_ |= bit;
        } else if (named_ & bit) {
            // Kept from before: the part's bytes, and exactly its flags.
            std::memcpy(next + part.first, bytes_ + part.first, part.count);
            for (size_t i = 0; i < 3; ++i) {
                const size_t at = kFlagBytes[i];
                next[at] = static_cast<uint8_t>((next[at] & ~part.flags[i]) | (bytes_[at] & part.flags[i]));
            }
        }
    }
    const bool changed = !have_ || std::memcmp(next, bytes_, kReportSize) != 0;
    std::memcpy(bytes_, next, kReportSize);
    have_ = true;
    return changed;
}

void OutputState::clear()
{
    std::memset(bytes_, 0, sizeof bytes_);
    named_ = 0;
    have_ = false;
}

}  // namespace ds5e
