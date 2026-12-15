// Debug console: non-blocking UART0 TX (GP0, 115200 8N1) plus a numbered history ring
// for UDP log subscribers. MIT License.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace console {

constexpr size_t kLineSize = 160;
constexpr size_t kHistory = 32;

void begin();
void poll();
void flush();

void log(const char* format, ...) __attribute__((format(printf, 1, 2)));

uint32_t next_number();
uint32_t oldest_number();
bool     line(uint32_t number, const char*& text, size_t& length);

}  // namespace console
