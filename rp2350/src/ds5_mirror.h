// Dynamic DualSense Full-Speed proxy on native RP2350 USB device. MIT License.
//
// Fetches all descriptors and IMU calibration live from the DualSense attached on the PIO-USB
// host port, presents the exact Full-Speed DualSense composite device on native USB, forwards
// HID & Audio class control transfers verbatim, applies host controller states via InputComposer
// when active, relays HID output reports to both the pad and host_link, and computes the haptic
// envelope from the console's 4-channel 48 kHz speaker/haptics isochronous OUT stream.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <ds5e/protocol.h>

namespace ds5 {

#if defined(DS5E_RIGHT_LED)
constexpr bool kPassthroughOnly = true;
#else
constexpr bool kPassthroughOnly = false;
#endif

void begin();
void poll();

uint32_t input_reports_sent();

// Sets what the console sees as controller input: pad pass-through, or `state` written into
// the pad's input reports via InputComposer. Returns the version number assigned to this state.
uint32_t set_input(bool passthrough, const ds5e_state& state);

// Reports the newest state version transmitted on USB and its timestamp (us); false before any.
bool input_sent(uint32_t& version, uint32_t& at_us);

// Pops the oldest console HID output report for host_link FEEDBACK.
bool pop_output_report(uint8_t* report, size_t& length);

// Reads and clears peak haptic amplitudes (0..255) from the speaker/haptics ISO OUT stream.
void haptic_peaks(uint8_t& left, uint8_t& right);

uint16_t poll_interval_us();
uint32_t requests_forwarded();
uint32_t requests_failed();

// Development test hooks (no-ops when kPassthroughOnly is true).
void inject_input(char kind);
void overlay_stick(uint8_t x, uint8_t y, uint16_t ms);

// True when a 0xDB debug USB request or dev UDP reboot asked to enter USB BOOTSEL.
bool reboot_requested();
void request_reboot();

// True while the proxy owns a control transfer on auth_pad (so dev UDP 9557 won't collide).
bool control_busy();

}  // namespace ds5
