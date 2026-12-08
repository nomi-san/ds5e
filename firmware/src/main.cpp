// ds5e firmware for the Teensy 4.1. MIT License.
//
// Skeleton: a debug console on Serial1 (pin 1 TX, pin 0 RX, 115200 baud) and a heartbeat LED.
// Next: the USB device driver that mirrors the attached DualSense.
#include <Arduino.h>
#include <ds5e/protocol.h>

static_assert(sizeof(ds5e_state) == 40, "protocol header mismatch");

namespace {
constexpr uint32_t kConsoleBaud = 115200;
constexpr uint32_t kHeartbeatMs = 500;
}  // namespace

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  Serial1.begin(kConsoleBaud);
  Serial1.printf("ds5e firmware skeleton, protocol v%u\r\n", DS5E_PROTOCOL_VERSION);
}

void loop() {
  static uint32_t last = 0;
  const uint32_t now = millis();
  if (now - last >= kHeartbeatMs) {
    last = now;
    digitalToggleFast(LED_BUILTIN);
  }
}
