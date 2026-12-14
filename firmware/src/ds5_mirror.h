// The DualSense the board presents on USB1. MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <ds5e/protocol.h>

namespace ds5 {

// The LED experiment must not replace a pad report, even via a development command.
#if defined(DS5E_RIGHT_LED)
constexpr bool kPassthroughOnly = true;
#else
constexpr bool kPassthroughOnly = false;
#endif

// Starts USB1. False when no descriptor source is compiled in (USB1 then stays off).
bool begin();

// From loop(): status LED and the deferred reboot into the bootloader.
void poll();

uint32_t input_reports_sent();

// What the console reads as controller input: the pad's own input reports as they come
// (passthrough), or with `state` written into them (input_report.hpp). From loop(); returns the
// version it gave the state.
uint32_t set_input(bool passthrough, const ds5e_state& state);
// The newest version a report carried to the console and when its first report went out; false
// before any.
bool input_sent(uint32_t& version, uint32_t& at_us);

// The console's output reports, oldest first, for the host session. From loop().
bool pop_output_report(uint8_t* report, size_t& length);

uint16_t poll_interval_us();     // between the console's input reads, smoothed; 0 before two
uint32_t requests_forwarded();   // console requests the pad answered
uint32_t requests_failed();      // console requests that could not be answered
// Development: the relay sends the pad's next input report twice ('D') or leaves it out ('K').
void inject_input(char kind);
// Development: the relay puts this left stick position into the pad's input reports for `ms`.
void overlay_stick(uint8_t x, uint8_t y, uint16_t ms);

}  // namespace ds5
