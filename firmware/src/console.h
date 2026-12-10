// The debug console: lines to Serial1 (pin 1 TX, 115200 baud, 8N1) and into a short numbered
// history, which the UDP log sends on to its subscribers. Each line starts with the seconds since
// boot. MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace console {

constexpr size_t kLineSize = 160;  // longer lines are cut
constexpr size_t kHistory = 32;    // lines kept for the UDP log

void begin();

// One line, printf style, without a line ending. From loop() only, never from an interrupt.
void log(const char* format, ...) __attribute__((format(printf, 1, 2)));

// Waits until Serial1 has sent everything, e.g. before a restart.
void flush();

// Lines are numbered from 0 in the order they are written.
uint32_t next_number();    // the number the next line gets
uint32_t oldest_number();  // the oldest line still in the history
// Line `number`: false when it left the history or is not written yet.
bool line(uint32_t number, const char*& text, size_t& length);

}  // namespace console
