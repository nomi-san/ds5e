// The debug console. MIT License.
#include "console.h"

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>

namespace console {
namespace {

constexpr uint32_t kBaud = 115200;

// Serial1 blocks once its buffer is full. With this much more, a burst of lines (the boot, a log
// subscriber's backlog) never stalls loop(); at 115200 baud it drains in about 0.4 s.
uint8_t  serial_buffer[4096];
char     history[kHistory][kLineSize];
uint16_t lengths[kHistory];
uint32_t next = 0;

}  // namespace

void begin()
{
    Serial1.begin(kBaud);
    Serial1.addMemoryForWrite(serial_buffer, sizeof serial_buffer);
}

void log(const char* format, ...)
{
    char* text = history[next % kHistory];
    // Seconds since boot, to the millisecond: lines from the UART and from UDP line up, and the
    // time between events (link up, pad found) can be read off directly.
    const uint32_t ms = millis();
    const int stamp = snprintf(text, kLineSize, "%5lu.%03lu ", static_cast<unsigned long>(ms / 1000),
                               static_cast<unsigned long>(ms % 1000));
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(text + stamp, kLineSize - static_cast<size_t>(stamp), format, args);
    va_end(args);
    size_t length = n < 0 ? static_cast<size_t>(stamp) : static_cast<size_t>(stamp + n);
    if (length >= kLineSize) length = kLineSize - 1;
    lengths[next % kHistory] = static_cast<uint16_t>(length);
    ++next;
    Serial1.write(text, length);
    Serial1.write("\r\n", 2);
}

void flush() { Serial1.flush(); }

uint32_t next_number() { return next; }

uint32_t oldest_number() { return next > kHistory ? next - kHistory : 0; }

bool line(uint32_t number, const char*& text, size_t& length)
{
    if (number >= next || next - number > kHistory) return false;
    text = history[number % kHistory];
    length = lengths[number % kHistory];
    return true;
}

}  // namespace console
