// The auth pad: the DualSense on the Teensy's USB host port (USB2). MIT License.
//
// A device-level driver for PJRC's USBHost_t36 (MIT) claims 054C:0CE6 once the library has
// enumerated and configured it, keeps its interrupt IN endpoint polled (the newest input report and
// a count), and runs the control transfers loop() asks for, one at a time. USBHost::begin() also
// switches on the host port's 5 V, which the Teensy 4.1 gates through GPIO_EMC_40.
//
// Two library limits shape the control API. A control transfer that fails (a STALL, for one) never
// reaches the driver: the library hands it to its enumeration error path and restores the pipe, so a
// request ends in a timeout instead. And the library does not report how many bytes an IN data stage
// moved, so callers ask for exact lengths: a descriptor's own length, a report's size from the
// report descriptor.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace auth_pad {

constexpr size_t   kInputSize = 64;
constexpr size_t   kMaxControl = 512;  // the longest control transfer the driver buffers
constexpr uint32_t kControlTimeoutMs = 500;

struct Setup {
    uint8_t  bmRequestType = 0;
    uint8_t  bRequest = 0;
    uint16_t wValue = 0;
    uint16_t wIndex = 0;
    uint16_t wLength = 0;
};

enum class Status : uint8_t { Idle, Pending, Done, Failed };

// Powers the host port and starts USB2.
void begin();

// From loop(): the library's tasks, timeouts, and log lines when the pad comes or goes.
void poll();

// Halts the host controller and switches the host port's 5 V off: for a reset, with interrupts off.
void stop();

bool present();     // enumerated, configured and claimed
bool high_speed();  // at 480 Mbit/s

// Starts a control transfer; false while another runs or its result was not yet taken, without a
// pad, or past kMaxControl. `out` holds wLength bytes for a host-to-device request.
bool start_control(const Setup& setup, const uint8_t* out = nullptr);

// Pending while it runs; Done or Failed once it ended, after which the status is Idle again. For a
// device-to-host request that is Done, `data` holds wLength bytes.
Status control_status(const uint8_t*& data, uint16_t& length);

uint32_t input_count();   // input reports since the pad appeared
uint32_t input_age_us();  // since the newest one
// The newest input report; false while there is none.
bool latest_input(uint8_t report[kInputSize], size_t& length);
// The newest input report if it is not the one `last` counts (an input_count() value; 0 for none
// yet): `last` then counts it, and `skipped` holds the reports that came in between. False while
// there is no newer one.
bool newer_input(uint32_t& last, uint8_t report[kInputSize], size_t& length, uint32_t& skipped);
// Called in the USB2 interrupt each time an input report arrived; nullptr for none.
void set_input_listener(void (*listener)());

// Sends an output report on the pad's interrupt OUT endpoint; false without a pad, while the one
// before is still on its way, or longer than kInputSize.
bool send_output(const uint8_t* report, size_t length);
uint32_t output_count();  // output reports the pad took since it appeared

}  // namespace auth_pad
