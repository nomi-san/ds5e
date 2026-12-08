// HID devices, as far as the USB setup mode needs them: finding them and their feature reports.
// No extra libraries: SetupAPI and hid.dll on Windows, hidraw on Linux. MIT License.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ds5e {

struct HidDeviceInfo {
    std::string path;            // what HidDevice opens
    uint16_t    vendor_id = 0;
    uint16_t    product_id = 0;
    uint16_t    usage_page = 0;  // of the top-level collection
    uint16_t    usage = 0;
    std::string serial;          // UTF-8
    std::string product;         // UTF-8
};

// HID devices present now with this vendor id (0: any). Empty where HID is not supported here.
std::vector<HidDeviceInfo> hid_devices(uint16_t vendor_id);

// Feature reports, report ID first, wherever they travel: a HID device, or a board in a test.
class FeatureReports {
public:
    virtual ~FeatureReports() = default;
    virtual bool set_feature(const uint8_t* report, size_t length) = 0;
    // report[0]: the report ID. Fills report and returns the bytes it holds now, 0 on failure.
    virtual size_t get_feature(uint8_t* report, size_t length) = 0;
};

class HidDevice : public FeatureReports {
public:
    explicit HidDevice(const std::string& path);  // throws std::system_error
    ~HidDevice() override;
    HidDevice(const HidDevice&) = delete;
    HidDevice& operator=(const HidDevice&) = delete;

    bool set_feature(const uint8_t* report, size_t length) override;
    size_t get_feature(uint8_t* report, size_t length) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ds5e
