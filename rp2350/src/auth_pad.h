// USB host driver for the attached gamepad on Pico-PIO-USB (Core 1, GP12=D+, GP13=D-).
// Runs TinyUSB host + PIO-USB exclusively on Core 1 and exposes a lock-free interface to Core 0.
// MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace auth_pad {

constexpr size_t   kInputSize = 64;
constexpr size_t   kMaxControl = 512;
constexpr uint32_t kControlTimeoutMs = 500;

struct Setup {
    uint8_t  bmRequestType = 0;
    uint8_t  bRequest = 0;
    uint16_t wValue = 0;
    uint16_t wIndex = 0;
    uint16_t wLength = 0;
};

enum class Status : uint8_t { Idle, Pending, Done, Failed };

void begin();
void poll();
void stop();

bool     present();
uint16_t vid();
uint16_t pid();
uint8_t  hid_interface();
uint8_t  ep_in();
uint8_t  ep_out();
uint32_t claims();

// Starts a raw control transfer on the attached pad; false if busy, absent, or > kMaxControl.
bool   start_control(const Setup& setup, const uint8_t* out = nullptr);
Status control_status(const uint8_t*& data, uint16_t& length);

uint32_t input_count();
uint32_t input_age_us();
bool     latest_input(uint8_t report[kInputSize], size_t& length);
bool     newer_input(uint32_t& last, uint8_t report[kInputSize], size_t& length, uint32_t& skipped);

bool     send_output(const uint8_t* report, size_t length);
uint32_t output_count();

}  // namespace auth_pad
