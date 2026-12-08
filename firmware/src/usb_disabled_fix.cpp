// Workaround for a second Teensyduino 1.62 core bug with USB_DISABLED. MIT License.
//
// The fault handler in cores/teensy4/startup.c (unused_interrupt_vector) calls usb_isr() in a loop
// for 8 seconds before rebooting, so that pending USB serial output still reaches the PC. Without
// the core's USB stack there is no usb_isr and the link fails.
//
// The handler runs with every other interrupt disabled, so whatever the firmware's own USB driver
// does here must not wait on the USB host port or the network. Until that driver exists, nothing.
#if defined(USB_DISABLED)
extern "C" void usb_isr(void) {}
#endif
