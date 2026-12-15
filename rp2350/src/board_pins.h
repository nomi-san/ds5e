// GPIO and bus assignments for the RP2350 (Pico 2) ds5e board. MIT License.
#pragma once

#include <stdint.h>

#include "hardware/spi.h"
#include "hardware/uart.h"

namespace pins {

// System clock: 120 MHz (exact 12 MHz multiple required for PIO-USB Full Speed, within RP2350 spec).
constexpr uint32_t kSysClockKhz = 120'000;

// Debug console on UART0 (115200 8N1).
inline uart_inst_t* const kConsoleUart = uart0;
constexpr uint            kUartTxPin = 0;
constexpr uint            kUartRxPin = 1;
constexpr uint32_t        kUartBaud = 115'200;

// Onboard status LED.
constexpr uint kLedPin = 25;

// PIO-USB host port (D+ = N, D- = N + 1).
constexpr uint kUsbHostDpPin = 12;
constexpr uint kUsbHostDmPin = 13;

// W5500 Ethernet controller on SPI0 (standard W5500-EVB-Pico2 pinout).
inline spi_inst_t* const kW5500Spi = spi0;
constexpr uint           kW5500MisoPin = 16;
constexpr uint           kW5500CsPin = 17;
constexpr uint           kW5500SckPin = 18;
constexpr uint           kW5500MosiPin = 19;
constexpr uint           kW5500RstPin = 20;
constexpr uint           kW5500IntPin = 21;
constexpr uint32_t       kW5500SpiBaud = 30'000'000;  // 120 MHz / 4 = 30 MHz exact

}  // namespace pins
