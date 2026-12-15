// ds5e RP2350 firmware (R2): Full-Speed DualSense transparent proxy on native USB (Core 0)
// + Pico-PIO-USB host (Core 1) + W5500 MACRAW Ethernet. MIT License.
#include <ds5e/protocol.h>
#include <ds5e/setup.hpp>
#include <ds5e/sha256.hpp>
#include <stdio.h>
#include <string.h>

#include "auth_pad.h"
#include "board_pins.h"
#include "console.h"
#include "ds5_mirror.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "identity.h"
#include "network.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "usb_device.h"
#include "w5500.h"

namespace {

bool parse_ipv4(const char* text, uint8_t out[4])
{
    if (!text || !text[0]) return false;
    unsigned a = 0, b = 0, c = 0, d = 0;
    char     extra = 0;
    if (sscanf(text, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    out[0] = static_cast<uint8_t>(a);
    out[1] = static_cast<uint8_t>(b);
    out[2] = static_cast<uint8_t>(c);
    out[3] = static_cast<uint8_t>(d);
    return true;
}

ds5e::BoardSetup load_bringup_setup()
{
    ds5e::BoardSetup setup = {};
#if defined(DS5E_DEV_IP_STR)
    if (parse_ipv4(DS5E_DEV_IP_STR, setup.config.address)) {
        if (!parse_ipv4(DS5E_DEV_MASK_STR, setup.config.netmask)) {
            setup.config.netmask[0] = 255;
            setup.config.netmask[1] = 255;
            setup.config.netmask[2] = 255;
            setup.config.netmask[3] = 0;
        }
        parse_ipv4(DS5E_DEV_GW_STR, setup.config.gateway);
        setup.config.port = DS5E_DEFAULT_PORT;
        setup.config.auth_mode = DS5E_AUTH_NONE;
    }
#endif
    return setup;
}

void run_protocol_selftest()
{
    static constexpr uint8_t kExpected[32] = {
        0xBA, 0x78, 0x16, 0xBF, 0x8F, 0x01, 0xCF, 0xEA, 0x41, 0x41, 0x40, 0xDE, 0x5D, 0xAE, 0x22, 0x23,
        0xB0, 0x03, 0x61, 0xA3, 0x96, 0x17, 0x7A, 0x9C, 0xB4, 0x10, 0xFF, 0x61, 0xF2, 0x00, 0x15, 0xAD,
    };
    uint8_t      digest[32] = {};
    ds5e::Sha256 sha;
    sha.update("abc", 3);
    sha.finish(digest);
    const bool sha_ok = memcmp(digest, kExpected, sizeof(kExpected)) == 0;

    uint8_t          key[32] = {};
    uint8_t          msg[64] = {};
    uint8_t          mac[32] = {};
    ds5e::HmacSha256 hmac;
    hmac.set_key(key, sizeof(key));
    const uint32_t t0 = time_us_32();
    for (int i = 0; i < 100; ++i) {
        hmac.compute(msg, sizeof(msg), mac);
    }
    const uint32_t dt = time_us_32() - t0;
    console::log("protocol: sha256=%s, hmac(64B)=%lu.%lu us",
                 sha_ok ? "ok" : "FAIL",
                 static_cast<unsigned long>(dt / 100u),
                 static_cast<unsigned long>((dt % 100u) / 10u));
}

}  // namespace

int main()
{
    // 120 MHz system clock: exact 12 MHz multiple required for PIO-USB Full Speed.
    set_sys_clock_khz(pins::kSysClockKhz, true);
    sleep_ms(10);

    console::begin();

    gpio_init(pins::kLedPin);
    gpio_set_dir(pins::kLedPin, GPIO_OUT);
    gpio_put(pins::kLedPin, 1);

    uint8_t mac[6] = {};
    identity::mac(mac);
    const uint64_t bid = identity::board_id();

    console::log("ds5e rp2350 R2 proxy | sys_clk=%lu kHz | board=%08lx%08lx",
                 static_cast<unsigned long>(clock_get_hz(clk_sys) / 1000u),
                 static_cast<unsigned long>(bid >> 32),
                 static_cast<unsigned long>(bid & 0xFFFFFFFFu));
    run_protocol_selftest();

    // Start Core 1 PIO-USB host, Core 0 native USB device mirror (stayed detached until pad descriptors arrive),
    // and W5500 MACRAW Ethernet.
    auth_pad::begin();
    ds5::begin();

    const ds5e::BoardSetup setup = load_bringup_setup();
    network::begin(setup, mac);

    uint32_t last_blink_us = time_us_32();
    bool     led_on = true;

    while (true) {
        auth_pad::poll();
        ds5::poll();
        network::poll();
        console::poll();

        if (ds5::reboot_requested()) {
            console::log("boot: entering USB BOOTSEL (0xDB)");
            console::flush();
            auth_pad::stop();
            usbdev::detach();
            w5500::stop();
            reset_usb_boot(0, 0);
        }

        const uint32_t now_us = time_us_32();
        const uint32_t period_us = (usbdev::configuration() != 0) ? 1'000'000u
                                                                  : (auth_pad::present() ? 400'000u : 150'000u);
        if (static_cast<uint32_t>(now_us - last_blink_us) >= period_us) {
            last_blink_us = now_us;
            led_on = !led_on;
            gpio_put(pins::kLedPin, led_on ? 1 : 0);
        }
    }
}
