// What a console has set on a DualSense, merged from its USB output reports (spec §8.5).
// MIT License.
//
// An output report updates only the parts its valid flags name, and the controller keeps the rest.
// OutputState keeps them the same way, so that one report says everything the console has set: for
// each part the spec lists, the bytes and flags of the newest report that named it; every other
// byte and flag bit as in the newest report.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ds5e/protocol.h"

namespace ds5e {

class OutputState {
public:
    static constexpr uint8_t kReportId = 0x02;
    static constexpr size_t  kReportSize = DS5E_OUTPUT_REPORT_SIZE;

    // Merges a USB output report (ID 0x02, 48 bytes) and says whether the state changed. Anything
    // else changes nothing.
    bool merge(const uint8_t* report, size_t length);
    // Forgets everything, as a DualSense does when the console resets or detaches it.
    void clear();

    bool           empty() const { return !have_; }
    const uint8_t* bytes() const { return bytes_; }  // one USB output report; all 0 while empty

private:
    uint8_t  bytes_[kReportSize] = {};
    uint32_t named_ = 0;  // a bit per part: named by a report since the last clear
    bool     have_ = false;
};

}  // namespace ds5e
