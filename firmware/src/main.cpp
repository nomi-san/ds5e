// ds5e firmware for the Teensy 4.1. MIT License.
//
// Ethernet comes up first when the stored setup gives the board an address (network.cpp). Then the
// board powers its USB host port and gives the DualSense there (the auth pad, auth_pad.cpp) about 3 s
// to appear. Without it the board starts in setup mode (setup_mode.cpp, docs/setup-protocol.md); with
// it, in normal mode, where USB1 presents the DualSense mirror (ds5_mirror.cpp). Debug console on
// Serial1 (pin 1 TX, pin 0 RX, 115200 baud) and, in development mode, on UDP (console.cpp, network.cpp).
#include <Arduino.h>
#include <ds5e/protocol.h>
#include <ds5e/setup.hpp>
#include <ds5e/sha256.hpp>
#include <ds5e/wire.hpp>
#include <string.h>

#include "auth_pad.h"
#include "console.h"
#include "ds5_mirror.h"
#include "enet.h"
#include "host_link.h"
#include "identity.h"
#include "network.h"
#include "setup_mode.h"
#include "storage.h"
#include "usb_device.h"

namespace {

// A DualSense on the host port was claimed 1.7 s after its 5 V came on (2026-12-13), so 2 s left too
// little margin.
constexpr uint32_t kAuthPadWaitMs = 3000;

bool in_setup_mode;

// The pad's 5 V waits for the Ethernet link: a DualSense running on the host port dropped off it
// within 0.2 s of the PHY starting on its line (negotiation, link pulses) every time (2026-12-13), so
// that start is over before the pad powers up. Without a cable the wait ends after kLinkWaitMs.
constexpr uint32_t kLinkWaitMs = 4000;

void wait_for_link(bool networked)
{
    const uint32_t start = millis();
    while (networked && !enet::link().up && enet::state() != enet::State::NoPhy && millis() - start < kLinkWaitMs)
        network::poll();
    if (networked) console::log("net: %s after %lu ms", enet::link().up ? "link up" : "no link yet",
                                static_cast<unsigned long>(millis() - start));
}

// Normal mode needs the DualSense on USB2: it gets kAuthPadWaitMs to power up from the host port and
// enumerate. Development builds can override the choice: DS5E_ASSUME_AUTH_PAD (the teensy41_mirror
// environment) goes to normal mode regardless, DS5E_FORCE_SETUP_MODE to setup mode regardless, which
// sets up a board without unplugging its pad.
bool auth_pad_attached()
{
    const uint32_t start = millis();
    while (!auth_pad::present() && millis() - start < kAuthPadWaitMs) {
        auth_pad::poll();
        network::poll();
    }
    auth_pad::poll();  // its log line
#if defined(DS5E_FORCE_SETUP_MODE)
    return false;
#elif defined(DS5E_ASSUME_AUTH_PAD)
    return true;
#else
    return auth_pad::present();
#endif
}

void print_stored(const ds5e::BoardSetup& s, uint32_t saves, bool intact)
{
    if (!intact) {
        console::log("setup: none stored");
        return;
    }
    const ds5e_setup_config& c = s.config;
    if (!s.set_up()) {
        console::log("setup: not set up, %lu writes", static_cast<unsigned long>(saves));
        return;
    }
    const uint16_t port = c.port;
    console::log("setup: %u.%u.%u.%u mask %u.%u.%u.%u gateway %u.%u.%u.%u port %u, %s, %lu writes", c.address[0],
                 c.address[1], c.address[2], c.address[3], c.netmask[0], c.netmask[1], c.netmask[2], c.netmask[3],
                 c.gateway[0], c.gateway[1], c.gateway[2], c.gateway[3], port ? port : DS5E_DEFAULT_PORT,
                 c.auth_mode == DS5E_AUTH_HMAC_SHA256 ? "HMAC" : "development mode", static_cast<unsigned long>(saves));
}

void print_event(const usbdev::Event& e)
{
    switch (e.kind) {
    case usbdev::EvReset:
        console::log("usb: bus reset");
        break;
    case usbdev::EvAddress:
        console::log("usb: address %u", e.a);
        break;
    case usbdev::EvConfigured:
        console::log("usb: configuration %u, %s speed", e.a, usbdev::high_speed() ? "high" : "full");
        break;
    case usbdev::EvAlternate:
        console::log("usb: interface %u alt %u", e.a, e.b);
        break;
    case usbdev::EvStall:
        console::log("usb: stall %02X %02X wValue %04lX wIndex %04lX", e.a, e.b, static_cast<unsigned long>(e.c >> 16),
                     static_cast<unsigned long>(e.c & 0xFFFF));
        break;
    case usbdev::EvSuspend:
        console::log("usb: suspend");
        break;
    case usbdev::EvControlOut:
        console::log("usb: control out req %02X wValue %04X data %08lX", e.a, e.b, static_cast<unsigned long>(e.c));
        break;
    case usbdev::EvOutputReport:
        console::log("usb: output report %02X, %u bytes, %08lX", e.a, e.b, static_cast<unsigned long>(e.c));
        break;
    }
}

// The protocol core on this target: SHA-256("abc") from FIPS 180-4, and the time one STATE
// datagram takes to verify.
void protocol_self_test()
{
    static const uint8_t kAbc[ds5e::Sha256::kDigestSize] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    uint8_t digest[ds5e::Sha256::kDigestSize];
    ds5e::Sha256 h;
    h.update("abc", 3);
    h.finish(digest);
    const bool ok = memcmp(digest, kAbc, sizeof digest) == 0;

    uint8_t key[DS5E_KEY_SIZE] = {};
    ds5e::wire::Signer signer;
    signer.set_key(key);
    ds5e_state state;
    ds5e_state_set_neutral(&state);
    uint8_t datagram[DS5E_MAX_DATAGRAM];
    const size_t n = ds5e::wire::encode(datagram, sizeof datagram, DS5E_MSG_STATE, 1, 1, &state, sizeof state, &signer);
    constexpr int kRounds = 1000;
    int verified = 0;
    const uint32_t start = micros();
    for (int i = 0; i < kRounds; ++i) verified += signer.verify(datagram, n) ? 1 : 0;
    const uint32_t elapsed = micros() - start;
    console::log("protocol self-test: %s, STATE verify %lu ns", ok && verified == kRounds ? "ok" : "FAILED",
                 static_cast<unsigned long>(elapsed * 1000ul / kRounds));
}

}  // namespace

void usbdev::before_reset()
{
    enet::stop();
    auth_pad::stop();
}

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
#if defined(DS5E_RIGHT_LED)
    digitalWriteFast(LED_BUILTIN, LOW);
#endif
    console::begin();
    console::log("ds5e firmware %lu.%lu.%lu, protocol v%u", identity::kFirmwareVersion >> 16,
                 identity::kFirmwareVersion >> 8 & 0xFF, identity::kFirmwareVersion & 0xFF, DS5E_PROTOCOL_VERSION);
    protocol_self_test();

    ds5e::BoardSetup stored;
    uint32_t saves = 0;
    const bool intact = storage::load(stored, saves);
    print_stored(stored, saves, intact);

    uint8_t mac[6];
    identity::mac_address(mac);
    network::begin(stored, mac);
    wait_for_link(intact && stored.set_up());
    auth_pad::begin();
    if (auth_pad_attached()) {
        console::log("mode: normal");
#if defined(DS5E_RIGHT_LED)
        console::log("mode: USB pass-through, remote D-pad Right drives the onboard LED only");
#endif
        if (!ds5::begin()) console::log("no descriptor source compiled in: USB1 stays off");
        if (intact && stored.set_up()) network::open_link(host_link::begin(stored));
    } else {
        console::log("mode: setup, no DualSense on the host port");
        ds5e::SetupBoard::Identity id;
        id.board_id = identity::board_id();
        id.firmware_version = identity::kFirmwareVersion;
        memcpy(id.mac, mac, sizeof mac);
        setup_mode::begin(id, stored, saves);
        in_setup_mode = true;
    }
}

void loop()
{
    usbdev::Event e;
    while (usbdev::pop_event(e)) print_event(e);
    if (in_setup_mode) {
        setup_mode::poll();
    } else {
        ds5::poll();
    }
    auth_pad::poll();
    network::poll();
}
