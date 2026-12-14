// The console's speaker stream, relayed to the auth pad. MIT License.
//
// Over USB the console sends the pad's speaker and haptics as one isochronous stream: 4 channels of
// 16-bit samples at 48 kHz, a packet every 1 ms, 8 bytes a sample. The DualSense plays channels 1-2
// on its speaker or headphone jack (as its output reports select) and channels 3-4 on its haptic
// actuators. The board receives the stream on USB1 and sends it on to the pad on USB2
// (auth_pad::speaker_submit), whose frames run on the board's own clock: a small FIFO sits between
// the two clocks, and a pad packet now and then carries one sample more or less to keep its level,
// as the pad's adaptive endpoint allows. Samples are never dropped or repeated while both streams
// run.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace audio_relay {

void begin();

// From the USB1 interrupt: one packet of the console's stream.
void push(const uint8_t* data, size_t length);

// Whether the pad takes the stream (its speaker interface is at alternate setting 1). From loop();
// true when this changed it.
bool set_output(bool on);

// A test tone wants the pad's stream even when the console sends none.
bool wants_stream();

// From loop(): runs a test tone without the console's stream, counts finished pad packets, logs.
void poll();

// The haptic channels' (3 and 4) largest magnitude since the last call, scaled to 0 … 255: the
// envelope the input protocol's FEEDBACK carries. From loop().
void haptic_peaks(uint8_t& left, uint8_t& right);

// Development: adds a sine of `hz` at `amplitude` (of 32767) to the channels in `channels` (bit 0
// for channel 1) for `ms`.
void tone(uint8_t channels, uint16_t hz, uint16_t amplitude, uint16_t ms);

}  // namespace audio_relay
