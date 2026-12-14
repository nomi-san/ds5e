// The host link: the board side of the input protocol (docs/input-protocol.md) on the board's UDP
// port. MIT License.
//
// Runs the protocol core's BoardSession and connects it to the USB side. The session's controller
// state goes to the mirror (ds5_mirror), which writes it into the pad's input reports; the console's
// output reports, the haptic envelope and the board's health go to the session, which reports them
// to its host in FEEDBACK and STATUS. A board in development mode (auth mode 0) passes the pad's own
// input through while no session is open, so that the pad in hand still plays; with a session, or
// with a key, the console sees only the host's state (neutral without one, spec §7.6).
// Exception: DS5E_RIGHT_LED leaves USB input in pass-through even with a session or a key.
// Only the onboard LED follows the host's D-pad Right.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <ds5e/setup.hpp>
#include <ds5e/types.hpp>

namespace host_link {

// Starts the session with the setup's key, or in development mode; returns its port (the setup's,
// 9555 when it names none), or 0 when it cannot start. From setup(), in normal mode.
uint16_t begin(const ds5e::BoardSetup& setup);

// A datagram that arrived on the port.
void handle(const ds5e::Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us);

// From loop(): timers and what changed on the USB side.
void poll(uint32_t now_us);

// The next datagram to send from the port, oldest first.
bool poll_transmit(ds5e::Transmit& out);

}  // namespace host_link
