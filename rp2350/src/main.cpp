// ds5e RP2350 firmware: Full-Speed DualSense Ethernet bridge on Pico 2 + W5500 + PIO-USB. MIT License.
//
// Boot flow matches the Teensy 4.1 firmware:
// 1. Load stored BoardSetup from flash (last 4 KB sector of the 4 MB flash window).
// 2. Bring up W5500 MACRAW Ethernet if configured (wait up to 4 s for link).
// 3. Start PIO-USB host on Core 1 and wait up to 3 s for a DualSense on GP12(D+)/GP13(D-).
// 4. With a DualSense attached -> Normal mode (DualSense USB mirror + UDP 9555 BoardSession).
//    Without a DualSense       -> Setup mode  (stop Core 1, vendor HID 1209:0001 for `ds5e setup`).
#include <ds5e/protocol.h>
#include <ds5e/setup.hpp>
#include <ds5e/sha256.hpp>
#include <ds5e/wire.hpp>
#include <stdio.h>
#include <string.h>

#include "auth_pad.h"
#include "board_pins.h"
#include "console.h"
#include "ds5_mirror.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "host_link.h"
#include "identity.h"
#include "network.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "setup_mode.h"
#include "storage.h"
#include "usb_device.h"
#include "w5500.h"

namespace {

#if !defined(DS5E_FORCE_SETUP_MODE)
constexpr uint16_t kSonyVid = 0x054Cu;
constexpr uint16_t kDs5Pid = 0x0CE6u;
constexpr uint16_t kDs5EdgePid = 0x0DF2u;
constexpr uint32_t kAuthPadWaitMs = 3000u;
#endif
constexpr uint32_t kLinkWaitMs = 4000u;

#if defined(DS5E_DEV_IP_STR)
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

bool apply_bringup_setup(ds5e::BoardSetup& setup)
{
    if (!parse_ipv4(DS5E_DEV_IP_STR, setup.config.address)) return false;
    if (!parse_ipv4(DS5E_DEV_MASK_STR, setup.config.netmask)) {
        setup.config.netmask[0] = 255;
        setup.config.netmask[1] = 255;
        setup.config.netmask[2] = 255;
        setup.config.netmask[3] = 0;
    }
    parse_ipv4(DS5E_DEV_GW_STR, setup.config.gateway);
    setup.config.port = DS5E_DEFAULT_PORT;
    setup.config.auth_mode = DS5E_AUTH_NONE;
    return true;
}
#endif

void print_stored(const ds5e::BoardSetup& s, uint32_t saves, bool intact, bool using_bringup)
{
    if (!intact) {
        console::log("setup: none stored%s", using_bringup ? " (using build-time bring-up IP)" : "");
        return;
    }
    const ds5e_setup_config& c = s.config;
    if (!s.set_up()) {
        console::log("setup: not set up, %lu writes", static_cast<unsigned long>(saves));
        return;
    }
    const uint16_t port = c.port ? c.port : DS5E_DEFAULT_PORT;
    console::log("setup: %u.%u.%u.%u mask %u.%u.%u.%u gw %u.%u.%u.%u port %u, %s, %lu writes",
                 c.address[0], c.address[1], c.address[2], c.address[3],
                 c.netmask[0], c.netmask[1], c.netmask[2], c.netmask[3],
                 c.gateway[0], c.gateway[1], c.gateway[2], c.gateway[3],
                 port,
                 c.auth_mode == DS5E_AUTH_HMAC_SHA256 ? "HMAC" : "development mode",
                 static_cast<unsigned long>(saves));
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

    uint8_t            key[DS5E_KEY_SIZE] = {};
    ds5e::wire::Signer signer;
    signer.set_key(key);
    ds5e_state state;
    ds5e_state_set_neutral(&state);
    uint8_t      datagram[DS5E_MAX_DATAGRAM];
    const size_t n = ds5e::wire::encode(datagram, sizeof(datagram), DS5E_MSG_STATE, 1, 1, &state, sizeof(state), &signer);
    constexpr int kRounds = 200;
    int           verified = 0;
    const uint32_t t0 = time_us_32();
    for (int i = 0; i < kRounds; ++i) {
        verified += signer.verify(datagram, n) ? 1 : 0;
    }
    const uint32_t dt = static_cast<uint32_t>(time_us_32() - t0);
    console::log("protocol: %s, STATE verify %lu us",
                 (sha_ok && verified == kRounds) ? "ok" : "FAILED",
                 static_cast<unsigned long>(dt / kRounds));
}

void wait_for_link(bool networked)
{
    if (!networked || w5500::state() != w5500::State::Running) return;
    const uint32_t start_ms = to_ms_since_boot(get_absolute_time());
    while (!w5500::link().up && (to_ms_since_boot(get_absolute_time()) - start_ms) < kLinkWaitMs) {
        network::poll();
        console::poll();
    }
    console::log("net: %s after %lu ms",
                 w5500::link().up ? "link up" : "no link yet",
                 static_cast<unsigned long>(to_ms_since_boot(get_absolute_time()) - start_ms));
}

#if !defined(DS5E_FORCE_SETUP_MODE)
bool dualsense_present()
{
    return auth_pad::present() && auth_pad::vid() == kSonyVid &&
           (auth_pad::pid() == kDs5Pid || auth_pad::pid() == kDs5EdgePid);
}
#endif

bool auth_pad_attached()
{
#if defined(DS5E_FORCE_SETUP_MODE)
    return false;
#else
    auth_pad::begin();
    const uint32_t start_ms = to_ms_since_boot(get_absolute_time());
    while (!dualsense_present() && (to_ms_since_boot(get_absolute_time()) - start_ms) < kAuthPadWaitMs) {
        auth_pad::poll();
        network::poll();
        console::poll();
    }
    auth_pad::poll();
#if defined(DS5E_ASSUME_AUTH_PAD)
    return true;
#else
    return dualsense_present();
#endif
#endif
}

void drain_usb_events()
{
    usbdev::Event ev;
    while (usbdev::pop_event(ev)) {
        switch (ev.kind) {
        case usbdev::EvReset:      console::log("usb: reset"); break;
        case usbdev::EvAddress:    console::log("usb: address %u", ev.a); break;
        case usbdev::EvConfigured: console::log("usb: configured %u", ev.a); break;
        case usbdev::EvAlternate:  console::log("usb: if %u alt %u", ev.a, ev.b); break;
        case usbdev::EvSuspend:    console::log("usb: suspend"); break;
        case usbdev::EvResume:     console::log("usb: resume"); break;
        case usbdev::EvStall:
            console::log("usb: stall bm=%02x b=%02lx v=%04x i=%04lx",
                         ev.a, static_cast<unsigned long>(ev.c & 0xFFu),
                         ev.b, static_cast<unsigned long>((ev.c >> 8) & 0xFFFFu));
            break;
        default:
            break;
        }
    }
}

[[noreturn]] void reboot_to_bootloader()
{
    console::log("boot: entering USB BOOTSEL");
    console::flush();
    auth_pad::stop();
    usbdev::detach();
    w5500::stop();
    reset_usb_boot(0, 0);
}

[[noreturn]] void reboot_normal()
{
    console::log("setup: restart");
    console::flush();
    auth_pad::stop();
    usbdev::detach();
    w5500::stop();
    watchdog_reboot(0, 0, 0);
    while (true) {}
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
    gpio_put(pins::kLedPin, 0);

    uint8_t mac[6] = {};
    identity::mac(mac);
    const uint64_t bid = identity::board_id();

    console::log("ds5e rp2350 firmware %lu.%lu.%lu, protocol v%u | sys_clk=%lu kHz | board=%08lx%08lx",
                 static_cast<unsigned long>(identity::kFirmwareVersion >> 16),
                 static_cast<unsigned long>((identity::kFirmwareVersion >> 8) & 0xFFu),
                 static_cast<unsigned long>(identity::kFirmwareVersion & 0xFFu),
                 DS5E_PROTOCOL_VERSION,
                 static_cast<unsigned long>(clock_get_hz(clk_sys) / 1000u),
                 static_cast<unsigned long>(bid >> 32),
                 static_cast<unsigned long>(bid & 0xFFFFFFFFu));
    run_protocol_selftest();

    ds5e::BoardSetup stored_in_flash;
    uint32_t         saves = 0;
    const bool       intact = storage::load(stored_in_flash, saves);

    ds5e::BoardSetup effective_setup = stored_in_flash;
    bool             using_bringup = false;
#if defined(DS5E_DEV_IP_STR)
    if (!intact) {
        using_bringup = apply_bringup_setup(effective_setup);
    }
#endif
    print_stored(effective_setup, saves, intact, using_bringup);

    network::begin(effective_setup, mac);
    wait_for_link(effective_setup.set_up());

    bool in_setup_mode = false;
    if (auth_pad_attached()) {
        console::log("mode: normal");
#if defined(DS5E_RIGHT_LED)
        console::log("mode: USB pass-through, remote D-pad Right drives GP%u LED only", pins::kLedPin);
#endif
        ds5::begin();
        if (effective_setup.set_up()) {
            network::open_link(host_link::begin(effective_setup));
        }
    } else {
        auth_pad::stop();
        console::log("mode: setup, no DualSense on the host port");
        ds5e::SetupBoard::Identity id = {};
        id.board_id = bid;
        id.firmware_version = identity::kFirmwareVersion;
        memcpy(id.mac, mac, sizeof(mac));
        setup_mode::begin(id, stored_in_flash, saves);
        in_setup_mode = true;
    }

    while (true) {
        drain_usb_events();

        if (in_setup_mode) {
            setup_mode::poll();
            network::poll();
            console::poll();
            const setup_mode::Reboot r = setup_mode::reboot_action();
            if (r == setup_mode::Reboot::Normal) reboot_normal();
            if (r == setup_mode::Reboot::Bootloader) reboot_to_bootloader();
        } else {
            auth_pad::poll();
            ds5::poll();
            network::poll();
            console::poll();
            if (ds5::reboot_requested()) reboot_to_bootloader();
        }
    }
}
