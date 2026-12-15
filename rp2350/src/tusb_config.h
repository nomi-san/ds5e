// TinyUSB dual-role configuration for RP2350:
//   - Port 0: native RP2350 USB controller (Device)
//   - Port 1: Pico-PIO-USB on GP12/GP13 (Host)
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

#define CFG_TUSB_RHPORT0_MODE OPT_MODE_DEVICE
#define CFG_TUSB_RHPORT1_MODE OPT_MODE_HOST

#define CFG_TUD_ENABLED 1
#define CFG_TUH_ENABLED 1
#define CFG_TUH_RPI_PIO_USB 1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN __attribute__((aligned(4)))
#endif

// Device side (R1 bring-up CDC for 1200-baud BOOTSEL auto-reboot).
#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_CDC 1
#define CFG_TUD_CDC_RX_BUFSIZE 64
#define CFG_TUD_CDC_TX_BUFSIZE 256
#define CFG_TUD_CDC_EP_BUFSIZE 64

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
