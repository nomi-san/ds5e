// Minimal TinyUSB CDC device on native USB (port 0) for R1 bring-up. MIT License.
#include "usb_cdc_boot.h"

#include <stdio.h>
#include <string.h>

#include "identity.h"
#include "tusb.h"

namespace {

constexpr uint16_t kVid = 0x2E8Au;  // Raspberry Pi
constexpr uint16_t kPid = 0x000Au;  // Pico SDK CDC bring-up

enum {
    kItfCdc = 0,
    kItfCdcData = 1,
    kItfTotal = 2,
};

constexpr uint8_t kEpCdcNotif = 0x81u;
constexpr uint8_t kEpCdcOut = 0x02u;
constexpr uint8_t kEpCdcIn = 0x82u;

const tusb_desc_device_t kDescDevice = {
    sizeof(tusb_desc_device_t),
    TUSB_DESC_DEVICE,
    0x0200,
    TUSB_CLASS_MISC,
    MISC_SUBCLASS_COMMON,
    MISC_PROTOCOL_IAD,
    CFG_TUD_ENDPOINT0_SIZE,
    kVid,
    kPid,
    0x0100,
    1,
    2,
    3,
    1,
};

constexpr uint16_t kConfigTotalLen = TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN;

const uint8_t kDescConfig[] = {
    TUD_CONFIG_DESCRIPTOR(1, kItfTotal, 0, kConfigTotalLen, 0x00, 100),
    TUD_CDC_DESCRIPTOR(kItfCdc, 4, kEpCdcNotif, 8, kEpCdcOut, kEpCdcIn, 64),
};

char     serial_str[17] = "0000000000000000";
uint16_t str_buf[32];
volatile bool want_reboot = false;

}  // namespace

extern "C" {

uint8_t const* tud_descriptor_device_cb(void)
{
    return reinterpret_cast<uint8_t const*>(&kDescDevice);
}

uint8_t const* tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return kDescConfig;
}

uint16_t const* tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    size_t count = 0;

    if (index == 0) {
        str_buf[1] = 0x0409u;
        count = 1;
    } else {
        const char* s = nullptr;
        switch (index) {
        case 1: s = "ds5e"; break;
        case 2: s = "ds5e RP2350 R1 host probe"; break;
        case 3: s = serial_str; break;
        case 4: s = "ds5e CDC"; break;
        default: return nullptr;
        }
        count = strlen(s);
        if (count > 31) count = 31;
        for (size_t i = 0; i < count; ++i) {
            str_buf[1 + i] = static_cast<uint16_t>(static_cast<uint8_t>(s[i]));
        }
    }

    str_buf[0] = static_cast<uint16_t>((TUSB_DESC_STRING << 8) | (2u * count + 2u));
    return str_buf;
}

void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const* coding)
{
    (void)itf;
    if (coding && coding->bit_rate == 1200u) {
        want_reboot = true;
    }
}

void tud_cdc_rx_cb(uint8_t itf)
{
    while (tud_cdc_n_available(itf)) {
        const int32_t ch = tud_cdc_n_read_char(itf);
        if (ch == 'B') {
            want_reboot = true;
        }
    }
}

}  // extern "C"

namespace usb_cdc_boot {

void begin()
{
    const uint64_t bid = identity::board_id();
    snprintf(serial_str, sizeof(serial_str), "%08lx%08lx",
             static_cast<unsigned long>(bid >> 32),
             static_cast<unsigned long>(bid & 0xFFFFFFFFu));
    want_reboot = false;
    tud_init(0);
}

void poll()
{
    tud_task();
}

bool reboot_requested()
{
    return want_reboot;
}

}  // namespace usb_cdc_boot
