# ds5e RP2350 Firmware

RP2350 (Raspberry Pi Pico 2) port of the `ds5e` DualSense Ethernet bridge firmware.

## Hardware

- **Board:** Raspberry Pi Pico 2 (or compatible RP2350A board, 4 MB+ QSPI flash)
- **Ethernet (W5500 over SPI0, Socket 0 `MACRAW`):**
  - `GP16` — `MISO`
  - `GP17` — `CSn`
  - `GP18` — `SCK`
  - `GP19` — `MOSI`
  - `GP20` — `RSTn`
  - `GP21` — `INTn` (optional)
  - `3V3(OUT)` & `GND` (check your W5500 breakout's supply rating; 3.3 V modules must not be powered from 5 V)
- **USB Host (`Pico-PIO-USB` Full-Speed):**
  - `GP12` — `D+`
  - `GP13` — `D-`
  - `VBUS` (or external +5 V supply with shared `GND`) & `GND`
- **Debug UART (optional, TX-only, 115200 8N1):**
  - `GP0` — `UART0 TX`, plus `GND`
- **Status LED:** `GP25` (`PICO_DEFAULT_LED_PIN`)

## Architecture

- **Core 1** runs TinyUSB Host + `Pico-PIO-USB` exclusively at 120 MHz (`sys_clk`), claiming the attached DualSense without unsolicited `SET_IDLE` / `SET_PROTOCOL` requests and polling raw 64-byte HID input reports into a lock-free snapshot buffer.
- **Core 0** runs the native RP2350 Full-Speed USB device driver (with deferred EP0 control IN/OUT forwarding), the live DualSense proxy (`ds5_mirror`), W5500 `MACRAW` + `ds5e::net` IPv4/UDP stack, and `ds5e::BoardSession` (`../protocol`).
- **Descriptors & IMU calibration** are fetched dynamically from the attached DualSense before attaching the native USB device port.
- **Audio:** The console's 4-channel 48 kHz speaker/haptics isochronous OUT stream (`EP 0x01`) is consumed locally to compute the left/right haptic envelope for `FEEDBACK`; the microphone isochronous IN stream (`EP 0x82`) returns 48 kHz 2-channel silence. Relaying the speaker/haptics stream back to the attached DualSense over PIO-USB is not yet implemented.

## Building

Requires:
- [Pico SDK](https://github.com/raspberrypi/pico-sdk) 2.x (with its `lib/tinyusb` submodule)
- [Pico-PIO-USB](https://github.com/sekigon-gonnoc/Pico-PIO-USB) 0.7.x
- Arm GNU Toolchain (`arm-none-eabi-gcc`), CMake 3.25+, Ninja, `pioasm`, and `picotool`

```sh
cmake -S rp2350 -B build/rp2350 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DDS5E_WERROR=ON \
  -DPICO_SDK_PATH=/path/to/pico-sdk \
  -DPICO_PIO_USB_PATH=/path/to/Pico-PIO-USB
cmake --build build/rp2350
```

Output UF2 image: `build/rp2350/ds5e_rp2350.uf2`.

### CMake Options

| Option | Default | Effect |
|---|---|---|
| `DS5E_WERROR` | `OFF` | Treat firmware compiler warnings as errors |
| `DS5E_RIGHT_LED` | `OFF` | Keep USB input in pass-through and drive `GP25` from remote D-pad Right |
| `DS5E_FORCE_SETUP_MODE` | `OFF` | Start in USB setup mode even when a DualSense is attached |
| `DS5E_ASSUME_AUTH_PAD` | `OFF` | Start in normal mode even when no DualSense attaches within 3 s |

## Setup & Normal Mode

Board configuration (`ds5e::SetupRecord`) is persisted in the last 4 KB sector of the 4 MB flash window (`0x3FF000`), so settings survive UF2 firmware updates.

- **Without a DualSense attached at boot** (3 s window): Core 1 is halted and the board enumerates on USB as the `ds5e` vendor HID setup device (`1209:0001`), compatible with `ds5e setup list`, `show`, `write`, `erase`, and `reboot [--bootloader]`.
- **With a DualSense attached at boot:** the board mirrors the DualSense on its native USB device port and serves the `ds5e` UDP input protocol (default port `9555`, HMAC-SHA256 or development mode), compatible with `ds5e discover`, `monitor`, `pattern`, and `ds5e-agent`.
