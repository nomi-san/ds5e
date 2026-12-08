# ds5e

**A Teensy 4.1 that a PlayStation 5 sees as a DualSense, driven from a PC over Ethernet.**

ds5e is a controller adapter. The console sees a DualSense on its USB port, while the input comes from
a host on your network, for example a remote desktop host that streams the console through an HDMI
capture device. A genuine DualSense of your own stays attached to the board's USB host port and answers
everything the console asks of a controller; the board supplies only the input: sticks, buttons,
triggers, touch and motion.

> **Status: early development.** The protocol core and the host SDK work and are tested against a
> virtual board; the firmware enumerates as a DualSense but takes no network input yet. See the
> [roadmap](#roadmap).

## How it works

```
 host PC --- UDP.authenticated
                |
                v
            Teensy 4.1 --- USB (device) --> PS5
                |
                *-- USB (host) --> your DualSense
```

- **Transparent.** The board presents your DualSense's own USB descriptors and passes every request
  from the console through to it, byte for byte. Only the input fields of the input report change.
- **Fast.** The console reads the controller every 4 ms; the board is designed to add about 2.5 ms on
  average to the input path.
- **Authenticated.** Every packet carries an HMAC-SHA256 tag. Keys are written to a board only over
  its USB port, so changing them takes physical access.
- **Many consoles.** One host can drive several boards; each board is one controller.

## Hardware

Per controller:

- [Teensy 4.1](https://www.pjrc.com/store/teensy41.html) with the
  [Ethernet kit](https://www.pjrc.com/store/ethernet_kit.html) and a
  [USB host cable](https://www.pjrc.com/store/cable_usb_host_t36.html)
- a DualSense you own (it stays attached to the board and is powered over USB)
- a micro-USB data cable from the board to the PS5, and an Ethernet cable to the host's network

## Repository

| Path | Content |
|---|---|
| [`docs/input-protocol.md`](docs/input-protocol.md) | UDP protocol between hosts and boards (draft v1) |
| [`protocol/`](protocol/) | Protocol core shared by the firmware and the SDK: wire definitions (C header), codec, HMAC-SHA256 and sans-IO host and board sessions, with tests |
| [`firmware/`](firmware/) | Teensy 4.1 firmware (PlatformIO, Teensyduino core) |
| [`sdk/`](sdk/) | C++ host library: sessions with any number of boards over UDP, discovery, and a virtual board for working without the hardware |
| [`apps/ds5e/`](apps/ds5e/) | Command-line tool: `discover`, `sim`, `monitor`, `pattern` |

## Building

Firmware ([PlatformIO Core](https://platformio.org/install/cli)):

```sh
pio run -d firmware
```

SDK and command-line tool (CMake 3.25+ and a C++20 compiler: MSVC or Clang on Windows, GCC or
Clang on Linux):

```sh
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

Without a board, a virtual one stands in. In one terminal:

```sh
ds5e sim --bind 127.0.0.1:9555 --dev
```

and in another, a test pattern for it, or a view of its status:

```sh
ds5e pattern 127.0.0.1 --dev
ds5e monitor 127.0.0.1 --dev
```

## Roadmap

1. USB device: the board enumerates exactly like the attached DualSense
2. Ethernet: a minimal UDP stack on the Teensy's own Ethernet controller
3. USB host: the board reads the attached DualSense
4. Pure pass-through to the console (the go/no-go point)
5. Protocol v1, USB setup mode and the SDK
6. Reference agent (a DS4 or Xbox pad and the keyboard), several boards at once
7. Protocol v1 frozen with test vectors, documentation, enclosure

## Notes

- You need your own DualSense. ds5e contains no keys and never reads any: the attached controller
  answers the console itself.
- Not affiliated with or endorsed by Sony Interactive Entertainment. PlayStation, PS5 and DualSense
  are trademarks of Sony Interactive Entertainment Inc.

## License

[MIT](LICENSE)
