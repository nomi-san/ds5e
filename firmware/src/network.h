// The board on Ethernet: the ENET driver, the IPv4 stack, and the services on top. MIT License.
//
// The network runs whenever the stored setup gives the board an address, in setup mode as well as
// in normal mode. A board in development mode (auth mode 0) also offers two development services:
// UDP echo on port 7 (RFC 862), for round-trip measurements, and the debug console on UDP port 9556,
// where any datagram subscribes its sender for a minute, starting with the lines still in the
// console's history.
#pragma once

#include <stdint.h>

#include <ds5e/setup.hpp>

namespace network {

constexpr uint16_t kEchoPort = 7;
constexpr uint16_t kLogPort = 9556;

// Starts Ethernet with the stored setup; nothing when the board has no address.
void begin(const ds5e::BoardSetup& setup, const uint8_t mac[6]);

// From loop().
void poll();

}  // namespace network
