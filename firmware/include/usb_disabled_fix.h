// Workaround for a Teensyduino 1.62 core bug (PlatformIO framework-arduinoteensy 1.162.0). MIT License.
//
// With USB_DISABLED, cores/teensy4/yield.cpp calls serialEvent(), but only usb_serial.h and
// usb_seremu.h declare it, and only when USB serial is enabled. Without USB the call is dead code
// (YIELD_CHECK_USB_SERIAL is never set), so a weak declaration is all that is missing.
// Force-included into every translation unit by platformio.ini (-include).
#pragma once
#if defined(USB_DISABLED) && defined(__cplusplus)
extern void serialEvent(void) __attribute__((weak));
#endif
