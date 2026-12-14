// USB device driver for the Teensy 4.1's USB1 port (i.MX RT1062, ChipIdea controller). MIT License.
//
// The core's own USB stack is compiled out (USB_DISABLED), so this driver owns USB1. It answers the
// chapter 9 requests itself and hands everything else (descriptors, class requests) to callbacks.
// Modeled on cores/teensy4/usb.c (PJRC, MIT) and the i.MX RT1060 reference manual, USB chapter.
//
// Every buffer handed to the controller must live in DTCM (ordinary globals do), which the USB DMA
// reads and writes without cache maintenance.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace usbdev {

struct Setup {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
};

// Device transfer descriptor (dTD).
struct alignas(32) Transfer {
    volatile uint32_t next;
    volatile uint32_t token;
    volatile uint32_t pointer[5];
    uint32_t          param;  // free for the owner
};

using TransferCallback = void (*)(Transfer* done);

// A callback's answer to a control request the driver does not handle itself. Defer leaves the
// request open (the controller NAKs the host meanwhile) until complete_in(), complete_status() or
// stall_control() ends it; an Out with defer_status receives the data stage at once but holds the
// status stage the same way, so a forwarded write is acknowledged only once its target took it.
struct ControlReply {
    enum Kind : uint8_t { Stall, In, Out, Ack, Defer };
    Kind        kind = Stall;
    const void* data = nullptr;  // In: bytes to send, copied before the callback's caller returns
    uint16_t    length = 0;      // In: bytes to send. Out: bytes to receive
    bool        defer_status = false;
};

struct Callbacks {
    void (*control)(const Setup& s, ControlReply& reply);                       // required
    void (*control_out)(const Setup& s, const uint8_t* data, uint16_t length);  // OUT data received
    void (*configured)(uint8_t configuration);                                 // 0 = deconfigured
    void (*alternate)(uint8_t interface, uint8_t alt);
};

enum class Type : uint8_t { Isochronous = 1, Bulk = 2, Interrupt = 3 };

// Brings up the PHY and the controller and connects to the host.
void begin(const Callbacks& callbacks);
bool high_speed();
uint8_t configuration();

// Takes the device off the bus: the pull-up goes off, so the host sees it unplugged, and every
// endpoint and open request ends as at a bus reset. attach() puts it back on, and the host
// enumerates it as a newly plugged device. From loop().
void detach();
void attach();

// Where the device stands with its host, as the input protocol's STATUS reports it.
enum class BusState : uint8_t { Detached, Attached, Addressed, Configured, Suspended };
BusState bus_state();

// Endpoint setup; call from the configured() callback. A null callback means no completion events.
void configure_in(uint8_t ep, Type type, uint16_t max_packet, TransferCallback callback);
void configure_out(uint8_t ep, Type type, uint16_t max_packet, TransferCallback callback);
void flush_in(uint8_t ep);
void flush_out(uint8_t ep);

void prepare(Transfer* t, const void* data, uint32_t length, uint32_t param = 0);
void transmit(uint8_t ep, Transfer* t);  // device to host
void receive(uint8_t ep, Transfer* t);   // host to device
uint32_t remaining(const Transfer* t);   // bytes a completed transfer did not move

// The number of the control request being answered: each SETUP from the host (which ends the one
// before) and each bus reset start a new one. A deferred answer names the request it belongs to; read
// it in the control or control_out callback.
uint32_t control_token();
// End a deferred request: with the data stage of a device-to-host request, with the status stage of
// a host-to-device one, or with a stall. From loop(). False when the host has moved on.
bool complete_in(uint32_t token, const void* data, uint16_t length);
bool complete_status(uint32_t token);
bool stall_control(uint32_t token);

[[noreturn]] void reboot_to_bootloader();
// Called with interrupts off right before the board resets itself (into the bootloader or not), so
// that what writes to memory on its own (Ethernet and USB host DMA) has stopped when the next program
// starts. Empty unless the program defines it.
void before_reset();

// Events recorded in interrupt context, drained from loop() for the debug console.
enum EventKind : uint8_t {
    EvReset = 1,
    EvAddress,
    EvConfigured,
    EvAlternate,
    EvStall,
    EvSuspend,
    EvControlOut,
    EvOutputReport,
};
struct Event {
    uint8_t  kind;
    uint8_t  a;
    uint16_t b;
    uint32_t c;
};
void log_event(uint8_t kind, uint8_t a = 0, uint16_t b = 0, uint32_t c = 0);
bool pop_event(Event& e);

}  // namespace usbdev
