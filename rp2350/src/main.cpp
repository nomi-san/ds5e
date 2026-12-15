// ds5e RP2350 bring-up firmware (R0): 120 MHz system clock, UART0 console,
// protocol SHA-256 self-test, W5500 MACRAW + ds5e::net IPv4/ARP/ICMP/UDP, and USB BOOTSEL reboot.
// MIT License.
#include <ds5e/protocol.h>
#include <ds5e/setup.hpp>
#include <ds5e/sha256.hpp>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "console.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "identity.h"
#include "network.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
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
    // FIPS 180-4 SHA-256("abc") check + HMAC-SHA256 timing on a 64-byte STATE frame.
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

    stdio_usb_init();
    console::begin();

    gpio_init(pins::kLedPin);
    gpio_set_dir(pins::kLedPin, GPIO_OUT);
    gpio_put(pins::kLedPin, 1);

    uint8_t mac[6] = {};
    identity::mac(mac);
    const uint64_t bid = identity::board_id();

    console::log("ds5e rp2350 R0 bring-up | sys_clk=%lu kHz | board=%08lx%08lx",
                 static_cast<unsigned long>(clock_get_hz(clk_sys) / 1000u),
                 static_cast<unsigned long>(bid >> 32),
                 static_cast<unsigned long>(bid & 0xFFFFFFFFu));
    run_protocol_selftest();

    const ds5e::BoardSetup setup = load_bringup_setup();
    network::begin(setup, mac);

    uint32_t last_blink_us = time_us_32();
    bool     led_on = true;

    while (true) {
        network::poll();
        console::poll();

        // Allow 'B' over USB CDC to trigger BOOTSEL in addition to 1200-baud touch.
        const int ch = getchar_timeout_us(0);
        if (ch == 'B') {
            console::log("boot: entering USB BOOTSEL");
            console::flush();
            w5500::stop();
            reset_usb_boot(0, 0);
        }

        const uint32_t now_us = time_us_32();
        const uint32_t period_us = w5500::link().up ? 1'000'000u : 200'000u;
        if (static_cast<uint32_t>(now_us - last_blink_us) >= period_us) {
            last_blink_us = now_us;
            led_on = !led_on;
            gpio_put(pins::kLedPin, led_on ? 1 : 0);
        }
    }
}
