# ds5e

**A Teensy 4.1 that a PlayStation 5 sees as a DualSense, driven from a PC over Ethernet.**

ds5e is a controller adapter. The console sees a DualSense on its USB port, while the input comes from
a host on your network, for example a remote desktop host that streams the console through an HDMI
capture device. A genuine DualSense of your own stays attached to the board's USB host port and answers
everything the console asks of a controller; the board supplies only the input: sticks, buttons,
triggers, touch and motion.

> **Status: early development.** The protocol core, the host SDK and a reference agent work and are
> tested against a virtual board. The firmware has its USB setup mode, answers on Ethernet, and passes
> the DualSense on its USB host port through to the USB host it poses to as a DualSense: requests,
> input, output, and the speaker and haptics stream, checked with a PC and with a PS5. It takes no
> input over the network yet. See the [roadmap](#roadmap).

## How it works

```mermaid
flowchart TD
    host["host PC"] -->|"UDP (authenticated)"| teensy["Teensy 4.1"]
    teensy -->|"USB (device)"| ps5["PS5"]
    teensy -->|"USB (host)"| ds["your DualSense"]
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
- a DualSense you own (it stays attached to the board's USB host port)
- a USB charger for the DualSense's 5 V. Fed through the Teensy from a computer's USB port, the host
  port gives about 4.65 V, too little for a DualSense: with a charged battery it does not attach, with
  an empty one it drops off when the voltage sags. So the host cable's 5 V wire goes to the charger's
  +5 V instead of the Teensy's 5V pin, the charger's ground joins the Teensy's, and the data lines stay
  on the board. Check the polarity first: cut USB cables do not always use red for +5 V.
- a micro-USB data cable from the board to the PS5, and an Ethernet cable to the host's network

## Repository

| Path | Content |
|---|---|
| [`docs/input-protocol.md`](docs/input-protocol.md) | UDP protocol between hosts and boards (draft v1) |
| [`docs/setup-protocol.md`](docs/setup-protocol.md) | USB setup mode: how a board gets its address, port, key and label (draft v1) |
| [`protocol/`](protocol/) | Protocol core shared by the firmware and the SDK: wire definitions (C header), codec, HMAC-SHA256 and sans-IO host and board sessions, with tests |
| [`firmware/`](firmware/) | Teensy 4.1 firmware (PlatformIO, Teensyduino core) with its own Ethernet driver, and PJRC's USBHost_t36 for the DualSense on its host port; [`firmware/lib/net/`](firmware/lib/net/) is its sans-IO IPv4 stack (ARP, ICMP echo, UDP), tested on the host |
| [`sdk/`](sdk/) | C++ host library: sessions with any number of boards over UDP, discovery, and a virtual board for working without the hardware |
| [`apps/ds5e/`](apps/ds5e/) | Command-line tool: `discover`, `setup`, `sim`, `monitor`, `pattern` |
| [`apps/agent/`](apps/agent/) | Reference agent (SDL3): a gamepad and the keyboard drive a board, and the console's rumble, lightbar and player LEDs come back to the pad |

## Building

Firmware ([PlatformIO Core](https://platformio.org/install/cli)):

```sh
pio run -d firmware
```

SDK, command-line tool and agent (CMake 3.25+ and a C++20 compiler: MSVC or Clang on Windows, GCC
or Clang on Linux):

```sh
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

The agent also needs [SDL3](https://libsdl.org) and is left out without it. On Windows the CMake
presets build SDL3 with [vcpkg](https://vcpkg.io) (point `VCPKG_ROOT` at a vcpkg clone); on Linux,
install the distribution's package (`libsdl3-dev` on Debian 13 or Ubuntu 26.04) and use the `linux`
preset:

```sh
cmake --preset windows          # windows-clang: Clang with Ninja; linux on Linux
cmake --build --preset windows
ctest --preset windows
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

## Setting up a board

A board starts in setup mode when no DualSense is attached to its USB host port: at power-up it brings
up Ethernet if it has an address, then powers the host port and gives the pad about 3 s to appear.
Connect its USB port, the one that goes to the console, to the computer, then give it an address and
a key:

```sh
ds5e setup list
ds5e setup write --address 192.168.1.50/24 --label "living room" --new-key
```

`--new-key` makes a random key and prints it once: keep it with the board's address for the host
that drives the board. The board never gives a key back; setting it up again replaces it.
`ds5e setup show`, `erase` and `reboot [--bootloader]` do the rest
([`docs/setup-protocol.md`](docs/setup-protocol.md)). To reach setup mode without unplugging the
pad, build the firmware with `PLATFORMIO_BUILD_FLAGS=-DDS5E_FORCE_SETUP_MODE`.
Windows needs no driver. On Linux, a udev rule gives your user access to boards in setup mode:

```
SUBSYSTEM=="hidraw", ATTRS{idVendor}=="1209", ATTRS{idProduct}=="0001", ATTRS{product}=="ds5e setup", TAG+="uaccess"
```

A board with an address is on the network from its next start, in setup mode too: it answers ARP and
ping. Set up in development mode (`--dev`), it also echoes UDP datagrams on port 7, for round-trip
measurements, and serves its debug console on UDP port 9556: any datagram there subscribes the sender
for a minute, beginning with the console's recent lines. The same console is on the board's serial
pin 1 (TX1, 3.3 V, 115200 baud). For tests, UDP port 9557 reaches the DualSense on the host port: the
board answers with the pad's newest input report, or runs a control transfer on it and returns the
result.

## Agent

`ds5e-agent` drives a board from a gamepad on the host (a DualSense, a DualShock 4, an Xbox pad or
anything else SDL knows) and, while its window has the focus, from the keyboard. Input goes out as
it changes; the console's rumble, lightbar colour and player LEDs come back to the pad.

```sh
ds5e-agent --list-pads                                  # the gamepads SDL sees, by index
ds5e-agent 192.168.1.50 --key <64 hex digits> --pad 0
ds5e-agent 127.0.0.1 --dev --keys epsxe --deadzone 8    # against ds5e sim --dev
```

Buttons map by position: the bottom face button is Cross (A on an Xbox pad), the right one Circle;
Back or View is Create, Start or Menu is Options, the guide button is PS. A DualSense's mute button
stays mute, and an Xbox Share button clicks the touchpad. Touch and motion pass through when the
pad has them (`--no-motion` keeps the gyro and accelerometer out). `--deadzone` helps a worn stick
that never rests at the centre; otherwise games apply their own. `--no-window` runs without a
window, and so without the keyboard, until Ctrl+C; `--verbose` prints the board's status and what
the console sends back. `ds5e sim --dev --demo-feedback` plays the console's side of that.

Keyboard presets (`ds5e-agent --list-keys` prints them in full):

| Input | `chiaki` (default: chiaki-ng's keys) | `epsxe` (ePSXe's keys, sticks added) |
|---|---|---|
| Cross, Circle, Square, Triangle | Return, Backspace, `\`, C | Z, X, S, D |
| D-pad | arrows | arrows |
| L1, R1, L2, R2 | 2, 3, 1, 4 | W, E, Q, R |
| L3, R3 | 5, 6 | Y, U |
| Options, Create | O, F | V, C |
| PS, touchpad click, mute | Escape, T, none | Escape, Tab, M |
| Left stick up, down, left, right | Insert, Delete, `[`, `]` | T, G, F, H |
| Right stick up, down, left, right | Page Up, Page Down, `-`, `=` | I, K, J, L |

A short tap still reaches the console: every press lasts at least 60 ms.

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
