// The board on Ethernet: the ENET driver, the IPv4 stack, and the services on top. MIT License.
//
// The network runs whenever the stored setup gives the board an address, in setup mode as well as
// in normal mode. A board in development mode (auth mode 0) also offers development services:
// - UDP echo on port 7 (RFC 862), for round-trip measurements;
// - the debug console on UDP port 9556: any datagram subscribes its sender for a minute, starting
//   with the lines still in the console's history;
// - the auth pad on UDP port 9557. 'C' (0x43), an 8-byte USB setup packet (little-endian, as on the
//   bus) and, for a host-to-device request, its data, runs that control transfer on the pad; the
//   answer is 'C', a status byte (PadStatus) and, for a device-to-host request that succeeded,
//   wLength bytes. 'I' (0x49) answers 'I', a status byte, the input report count and the newest
//   report's age in µs (32-bit little-endian each), and that report.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace network {

constexpr uint16_t kEchoPort = 7;
constexpr uint16_t kLogPort = 9556;
constexpr uint16_t kPadPort = 9557;

enum PadStatus : uint8_t {
    kPadOk = 0,
    kPadBusy = 1,        // another control transfer is running
    kPadAbsent = 2,      // no DualSense on the host port
    kPadFailed = 3,      // stalled or timed out
    kPadBadRequest = 4,  // malformed, or longer than the board buffers
    kPadNoReport = 5,    // no input report yet
};

// Starts Ethernet with the stored setup; nothing when the board has no address.
void begin(const ds5e::BoardSetup& setup, const uint8_t mac[6]);

// From loop().
void poll();

// Serves the input protocol (host_link) on `port`; nothing without a network or with port 0.
void open_link(uint16_t port);

}  // namespace network
