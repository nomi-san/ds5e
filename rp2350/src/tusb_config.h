// TinyUSB configuration for RP2350:
//   - Port 1: Pico-PIO-USB on GP12/GP13 (Host, Core 1)
//   - Port 0 (native RP2350 USB Device) is driven directly by usb_device.cpp on Core 0.
// MIT License.
#ifndef DS5E_RP2350_TUSB_CONFIG_H_
#define DS5E_RP2350_TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CFG_TUSB_MCU
#define CFG_TUSB_MCU OPT_MCU_RP2040
#endif

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS OPT_OS_PICO
#endif

#define CFG_TUSB_RHPORT1_MODE OPT_MODE_HOST

#define CFG_TUD_ENABLED 0
#define CFG_TUH_ENABLED 1
#define CFG_TUH_RPI_PIO_USB 1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN __attribute__((aligned(4)))
#endif

// Host side (PIO-USB). Must hold the DualSense's 227-byte config and 289-byte HID report descriptors.
#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_INTERFACE_MAX 8
#define CFG_TUH_HUB 0
#define CFG_TUH_DEVICE_MAX 2
#define CFG_TUH_HID 0

#ifdef __cplusplus
}
#endif

#endif  // DS5E_RP2350_TUSB_CONFIG_H_
