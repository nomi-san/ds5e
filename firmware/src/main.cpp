// ds5e firmware for the Teensy 4.1. MIT License.
//
// M1: USB1 presents the DualSense mirror (see ds5_mirror.cpp). Debug console on Serial1
// (pin 1 TX, pin 0 RX, 115200 baud).
#include <Arduino.h>
#include <ds5e/protocol.h>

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

}  // namespace

void setup()
{
    pinMode(LED_BUILTIN, OUTPUT);
    Serial1.begin(kConsoleBaud);
    Serial1.printf("ds5e firmware, protocol v%u\r\n", DS5E_PROTOCOL_VERSION);
    if (!ds5::begin()) Serial1.println("no descriptor source compiled in: USB1 stays off");
}

void loop()
{
    usbdev::Event e;
    while (usbdev::pop_event(e)) print_event(e);
    ds5::poll();
}
