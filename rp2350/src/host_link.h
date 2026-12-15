// Host link: board side of the ds5e input protocol (UDP 9555) via ds5e::BoardSession. MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <ds5e/setup.hpp>
#include <ds5e/types.hpp>

namespace host_link {

// Starts BoardSession with stored key or in development mode; returns UDP port or 0 if disabled.
uint16_t begin(const ds5e::BoardSetup& setup);

// Handles one incoming datagram on the host link UDP port.
void handle(const ds5e::Endpoint& from, const uint8_t* data, size_t length, uint32_t now_us);

// Polls timers, USB feedback, haptic envelope, and health updates.
void poll(uint32_t now_us);

// Pops the next outgoing datagram, oldest first.
bool poll_transmit(ds5e::Transmit& out);

}  // namespace host_link
