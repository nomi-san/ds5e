// Native RP2350 USB Full-Speed device driver with deferred EP0 control replies. MIT License.
//
// Owns USBCTRL_IRQ on Core 0 directly so DualSense descriptors, isochronous audio endpoints,
// and deferred EP0 IN / deferred EP0 OUT status stages can be forwarded transparently to the
// attached pad on Core 1 without premature ZLP ACKs.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace usbdev {

constexpr size_t kMaxControl = 512;

struct Setup {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
};

struct ControlReply {
    enum Kind : uint8_t { Stall, In, Out, Ack, Defer };
    Kind        kind = Stall;
    const void* data = nullptr;
    uint16_t    length = 0;
    bool        defer_status = false;
};

using InDoneCallback = void (*)(uint8_t ep);
using OutDoneCallback = void (*)(uint8_t ep, const uint8_t* data, uint16_t length);

struct Callbacks {
    void (*control)(const Setup& s, ControlReply& reply);
    void (*control_out)(const Setup& s, const uint8_t* data, uint16_t length);
    void (*configured)(uint8_t configuration);
    void (*alternate)(uint8_t interface, uint8_t alt);
};

enum class Type : uint8_t { Isochronous = 1, Bulk = 2, Interrupt = 3 };
enum class BusState : uint8_t { Detached, Attached, Addressed, Configured, Suspended };

void begin(const Callbacks& callbacks);
void attach();
void detach();

BusState bus_state();
uint8_t  configuration();

// Endpoint setup (call from configured() callback).
void configure_in(uint8_t ep, Type type, uint16_t max_packet, InDoneCallback cb);
void configure_out(uint8_t ep, Type type, uint16_t max_packet, OutDoneCallback cb);
void flush_in(uint8_t ep);
void flush_out(uint8_t ep);

// Non-blocking transfers on EP 1..15 (single-buffered, max 1023 B).
bool transmit(uint8_t ep, const void* data, uint16_t length);
bool receive(uint8_t ep, uint16_t max_length);
bool in_busy(uint8_t ep);

// Deferred EP0 completion API (callable from Core 0 main loop).
uint32_t control_token();
bool     complete_in(uint32_t token, const void* data, uint16_t length);
bool     complete_status(uint32_t token);
bool     stall_control(uint32_t token);

// Lightweight IRQ-safe event log ring drained from Core 0 loop().
enum EventKind : uint8_t {
    EvReset = 1,
    EvAddress,
    EvConfigured,
    EvAlternate,
    EvSuspend,
    EvResume,
    EvStall,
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
