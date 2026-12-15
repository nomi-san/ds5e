// Debug console over UART0 (GP0 TX, 115200 8N1) with a numbered line ring for UDP logs. MIT License.
#include "console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "board_pins.h"
#include "hardware/gpio.h"
#include "hardware/uart.h"
#include "pico/time.h"

namespace console {
namespace {

constexpr size_t kTxBufSize = 4096;  // power of two

struct Entry {
    uint32_t number = 0;
    uint16_t length = 0;
    char     text[kLineSize];
};

Entry    history[kHistory];
uint32_t next = 0;

uint8_t tx_buf[kTxBufSize];
size_t  tx_head = 0;
size_t  tx_tail = 0;
bool    started = false;

void drain_tx()
{
    if (!started) return;
    while (tx_tail != tx_head && uart_is_writable(pins::kConsoleUart)) {
        uart_putc_raw(pins::kConsoleUart, static_cast<char>(tx_buf[tx_tail]));
        tx_tail = (tx_tail + 1) & (kTxBufSize - 1);
    }
}

void enqueue_tx(const char* data, size_t len)
{
    if (!started) return;
    drain_tx();
    for (size_t i = 0; i < len; ++i) {
        const size_t next_head = (tx_head + 1) & (kTxBufSize - 1);
        if (next_head == tx_tail) {
            // Buffer full: drop remaining bytes rather than blocking USB or Ethernet.
            break;
        }
        tx_buf[tx_head] = static_cast<uint8_t>(data[i]);
        tx_head = next_head;
    }
    drain_tx();
}

}  // namespace

void begin()
{
    uart_init(pins::kConsoleUart, pins::kUartBaud);
    gpio_set_function(pins::kUartTxPin, GPIO_FUNC_UART);
    gpio_set_function(pins::kUartRxPin, GPIO_FUNC_UART);
    uart_set_format(pins::kConsoleUart, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(pins::kConsoleUart, true);
    started = true;
}

void poll()
{
    drain_tx();
}

void flush()
{
    if (!started) return;
    while (tx_tail != tx_head) {
        drain_tx();
    }
    uart_tx_wait_blocking(pins::kConsoleUart);
}

void log(const char* format, ...)
{
    Entry&         e = history[next % kHistory];
    const uint64_t ms = to_ms_since_boot(get_absolute_time());
    const unsigned long sec = static_cast<unsigned long>(ms / 1000u);
    const unsigned long frac = static_cast<unsigned long>(ms % 1000u);

    const int prefix = snprintf(e.text, kLineSize, "%4lu.%03lu ", sec, frac);
    size_t    pos = (prefix > 0 && static_cast<size_t>(prefix) < kLineSize) ? static_cast<size_t>(prefix) : 0;

    va_list args;
    va_start(args, format);
    const int body = vsnprintf(e.text + pos, kLineSize - pos, format, args);
    va_end(args);

    if (body > 0) {
        const size_t avail = kLineSize - 1 - pos;
        pos += (static_cast<size_t>(body) < avail) ? static_cast<size_t>(body) : avail;
    }
    e.text[pos] = '\0';
    e.number = next;
    e.length = static_cast<uint16_t>(pos);
    ++next;

    enqueue_tx(e.text, pos);
    enqueue_tx("\r\n", 2);
}

uint32_t next_number()
{
    return next;
}

uint32_t oldest_number()
{
    return next > kHistory ? next - kHistory : 0;
}

bool line(uint32_t number, const char*& text, size_t& length)
{
    if (number >= next || number < oldest_number()) return false;
    const Entry& e = history[number % kHistory];
    if (e.number != number) return false;
    text = e.text;
    length = e.length;
    return true;
}

}  // namespace console
