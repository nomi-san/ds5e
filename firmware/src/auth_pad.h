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

uint32_t claims();  // how often a pad was claimed: a new count means a pad at its default settings

// The pad's speaker stream: the isochronous OUT endpoint of its audio interface 1, 4 channels of
// 16-bit samples at 48 kHz, one packet a 1 ms frame (the pad runs at full speed). USBHost_t36 has no
// isochronous transfers, so the driver adds them: one split-isochronous transfer descriptor (siTD)
// per entry of the periodic frame list, put ahead of the library's interrupt queue heads once the
// pad is claimed and taken out again before the library deletes its pipes. Selecting the
// interface's alternate setting is the caller's job (start_control).
constexpr size_t kSpeakerPacketMax = 512;  // the largest packet the driver buffers

// The interface that holds the endpoint, 0xFF without one.
uint8_t speaker_interface();
// Packets can be queued: a pad with the endpoint is claimed and the descriptors are linked.
bool speaker_ready();
// The USB2 frame number (11 bits) and the microframe within it.
uint32_t frame_now(uint32_t* microframe = nullptr);
// Puts one packet into the descriptor of `frame`, which must lie 2 to 31 frames ahead of
// frame_now(). False if not ready, too close or too far, or longer than the endpoint's packets. From
// the USB1 interrupt, or from loop() with both USB interrupts masked.
bool speaker_submit(uint32_t frame, const uint8_t* data, size_t length);
// From loop(): counts the packets whose frames are over.
void speaker_sweep();

// How the descriptors address the pad. Split: start-split masks and transaction positions, as for a
// full-speed device behind a transaction translator. Plain: no masks, as NXP's own host stack does
// for a full-speed device on the root port. Auto starts with Split and moves to Plain if none of
// the first 16 packets ran.
enum class SplitMode : uint8_t { Auto = 0, Split = 1, Plain = 2 };
void set_split_mode(SplitMode mode);

struct SpeakerStats {
    uint32_t submitted;   // packets handed to the controller
    uint32_t done;        // ... that it sent without an error
    uint32_t errors;      // ... that ended with an error bit set
    uint32_t not_run;     // ... still active after their frame: the controller skipped them
    uint32_t refused;     // speaker_submit() calls that queued nothing
    uint8_t  last_error;  // status byte of the last packet with an error
    uint8_t  mode;        // SplitMode in use (Split or Plain)
    uint8_t  endpoint;    // 0 without one
    uint8_t  mode_changes;
    uint16_t max_packet;
    uint16_t list_size;   // entries in the periodic frame list
};
void speaker_stats(SpeakerStats& stats);

}  // namespace auth_pad
