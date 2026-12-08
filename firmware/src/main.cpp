// ds5e firmware for the Teensy 4.1. MIT License.
//
// M1: USB1 presents the DualSense mirror (see ds5_mirror.cpp). Debug console on Serial1
// (pin 1 TX, pin 0 RX, 115200 baud).
#include <Arduino.h>
#include <ds5e/protocol.h>
#include <ds5e/sha256.hpp>
#include <ds5e/wire.hpp>
#include <string.h>

#include "ds5_mirror.h"
#include "usb_device.h"

namespace {

constexpr uint32_t kConsoleBaud = 115200;

void print_event(const usbdev::Event& e)
{
    switch (e.kind) {
    case usbdev::EvReset:
        Serial1.println("usb: bus reset");
        break;
    case usbdev::EvAddress:
        Serial1.printf("usb: address %u\r\n", e.a);
        break;
    case usbdev::EvConfigured:
        Serial1.printf("usb: configuration %u, %s speed\r\n", e.a, usbdev::high_speed() ? "high" : "full");
        break;
    case usbdev::EvAlternate:
        Serial1.printf("usb: interface %u alt %u\r\n", e.a, e.b);
        break;
    case usbdev::EvStall:
        Serial1.printf("usb: stall %02X %02X wValue %04lX wIndex %04lX\r\n", e.a, e.b,
                       static_cast<unsigned long>(e.c >> 16), static_cast<unsigned long>(e.c & 0xFFFF));
        break;
    case usbdev::EvSuspend:
        Serial1.println("usb: suspend");
        break;
    case usbdev::EvControlOut:
        Serial1.printf("usb: control out req %02X wValue %04X data %08lX\r\n", e.a, e.b,
                       static_cast<unsigned long>(e.c));
        break;
    case usbdev::EvOutputReport:
        Serial1.printf("usb: output report %02X, %u bytes, %08lX\r\n", e.a, e.b,
                       static_cast<unsigned long>(e.c));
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
    Serial1.printf("protocol self-test: %s, STATE verify %lu ns\r\n", ok && verified == kRounds ? "ok" : "FAILED",
                   static_cast<unsigned long>(elapsed * 1000ul / kRounds));
}

}  // namespace

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
    Serial1.begin(kConsoleBaud);
    Serial1.printf("ds5e firmware, protocol v%u\r\n", DS5E_PROTOCOL_VERSION);
    protocol_self_test();
    if (!ds5::begin()) Serial1.println("no descriptor source compiled in: USB1 stays off");
}

void loop()
{
    usbdev::Event e;
    while (usbdev::pop_event(e)) print_event(e);
    ds5::poll();
}
