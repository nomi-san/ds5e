# ds5e Setup Protocol

**Status: draft v1, 2026-12-08.** License: MIT.

A board needs a network address, a port, a key and a label before a host can drive it. They are
written over USB while the board is in **setup mode**, never over the network. This document is the
contract between a setup tool (a **host** here) and a **ds5e board** in setup mode. The input
protocol ([`input-protocol.md`](input-protocol.md)) never carries keys or addresses.

The key words MUST, SHOULD and MAY are used as described in RFC 2119.

---

## 1. Setup mode

- A board starts in setup mode when no DualSense is attached to its USB host port: it waits about
  2 seconds for one to enumerate, and starts in setup mode if none does. It stays in setup mode until
  it restarts.
- In setup mode the board presents a vendor-defined HID device on its USB device port, the port that
  goes to the console in normal use. Connect that port to the computer that sets the board up.
- In setup mode the board does not use Ethernet.
- HID needs no driver on Windows, Linux or macOS. On Linux, raw access to HID devices needs a
  permission rule (§6).
- The status LED gives two short blinks every second.

**Trust.** Whoever can plug the board into a computer can set it up. The board never returns its
key: a host can only replace it, and can check which key the board holds through the key id (§3.3).

## 2. USB device

| Item | Value |
|---|---|
| Vendor ID | 0x1209 ([pid.codes](https://pid.codes)) |
| Product ID | 0x0001, pid.codes' test PID. It is not unique: other devices under test use it too. pid.codes reserves it for in-house testing, so boards made and handed out in numbers would need a product ID of their own |
| `bcdDevice` | Firmware version: major in the high byte, minor in the low byte |
| Manufacturer string | `ds5e` |
| Product string | `ds5e setup` |
| Serial number string | The board id (§3.1), 16 uppercase hexadecimal digits |
| Configuration | One; bus powered, 100 mA |
| Interface | HID (class 3, subclass 0, protocol 0) with one interrupt IN endpoint, 0x81, which never sends |

A host finds boards in setup mode by vendor ID 0x1209, usage page 0xFF5E, usage 0x0001 and the
product string `ds5e setup`, and MUST NOT go by the product ID alone, which other devices share. It
tells boards apart by the serial number string.

### 2.1 Report descriptor

Usage page 0xFF5E (vendor defined), usage 0x0001, one application collection with four feature
reports of 8-bit fields:

| Report ID | Name | Requests | Size, without the ID |
|---|---|---|---|
| 1 | INFO | GET_REPORT | 48 |
| 2 | CONFIG | GET_REPORT, SET_REPORT | 32 |
| 3 | KEY | SET_REPORT | 32 |
| 4 | COMMAND | SET_REPORT | 4 |

The descriptor, 47 bytes:

```
06 5E FF   Usage Page (0xFF5E)
09 01      Usage (0x01)
A1 01      Collection (Application)
75 08        Report Size (8)
15 00        Logical Minimum (0)
26 FF 00     Logical Maximum (255)
85 01        Report ID (1)            INFO
09 01        Usage (0x01)
95 30        Report Count (48)
B1 02        Feature (Data, Variable, Absolute)
85 02        Report ID (2)            CONFIG
09 02        Usage (0x02)
95 20        Report Count (32)
B1 02        Feature (Data, Variable, Absolute)
85 03        Report ID (3)            KEY
09 03        Usage (0x03)
95 20        Report Count (32)
B1 02        Feature (Data, Variable, Absolute)
85 04        Report ID (4)            COMMAND
09 04        Usage (0x04)
95 04        Report Count (4)
B1 02        Feature (Data, Variable, Absolute)
C0         End Collection
```

### 2.2 Transfers

Reports travel in HID class requests on the control endpoint: GET_REPORT and SET_REPORT with report
type Feature (3) and the report ID in the low byte of `wValue`. The data stage is the report ID
followed by the report's bytes, so it is one byte longer than the sizes above. The board answers
with a STALL:

- a request for a report ID it does not have, or of another report type;
- GET_REPORT for KEY or COMMAND;
- SET_REPORT whose `wLength` is shorter than the report's size plus one;
- SET_REPORT while INFO says busy.

The board accepts every other request. It ignores bytes past the report in a SET_REPORT data stage,
because some host stacks pad every feature report to the length of the longest (48 bytes plus the
ID). A data stage that does not start with the report ID is ignored too, and sets INFO's `result` to
BAD_REQUEST. Whether a SET_REPORT or a command achieved what it asked is
in INFO's `result` (§3.5).

Multi-byte numbers are little-endian. IPv4 addresses are four bytes in network order:
192.168.1.50 is `C0 A8 01 32`.

## 3. Reports

### 3.1 INFO (48 bytes, board → host)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | `magic` | `DS5S` (44 53 35 53) |
| 4 | 1 | `setup_version` | 1 |
| 5 | 1 | `min_version` | Lowest input-protocol version the firmware speaks |
| 6 | 1 | `max_version` | Highest |
| 7 | 1 | `flags` | Bit 0: set up, a config with an address is stored. Bit 1: unsaved, the pending config or key differs from the stored one. Bit 2: busy, a command is running. Other bits 0 |
| 8 | 8 | `board_id` | The board id, as in CHALLENGE |
| 16 | 4 | `firmware_version` | As in CHALLENGE |
| 20 | 6 | `mac` | The board's Ethernet MAC address |
| 26 | 1 | `result` | Outcome of the latest SET_REPORT or command (§3.5) |
| 27 | 1 | reserved | 0 |
| 28 | 8 | `key_id` | Id of the pending key (§3.3); all 0 when there is none |
| 36 | 4 | `saves` | How many times SAVE and ERASE have written flash |
| 40 | 8 | reserved | 0 |

### 3.2 CONFIG (32 bytes, both directions)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 1 | `auth_mode` | 0: development (tags not checked, input protocol §10). 1: HMAC-SHA256 with the key |
| 1 | 1 | reserved | 0 |
| 2 | 2 | `port` | UDP port; 0 stands for 9555 |
| 4 | 4 | `address` | The board's IPv4 address; 0.0.0.0 means not set up, and the board stays off the network |
| 8 | 4 | `netmask` | Contiguous, /8 … /30 |
| 12 | 4 | `gateway` | 0.0.0.0 when every host is on the board's subnet |
| 16 | 16 | `label` | UTF-8, NUL-padded; the board shows it in CHALLENGE |

The board keeps a **pending** config and key besides the stored ones. GET_REPORT returns the pending
config: what SAVE would store. SET_REPORT replaces it; nothing is checked until SAVE. When the board
starts, the pending config and key are the stored ones, all 0 if none is stored.

### 3.3 KEY (32 bytes, host → board)

The 32-byte key for HMAC-SHA256 (input protocol §4). SET_REPORT replaces the pending key; 32 zero
bytes remove it. The board never returns a key. INFO carries the pending key's **key id** instead:
the first 8 bytes of HMAC-SHA256(key, the 11 ASCII bytes `ds5e key id`).

A host SHOULD make every key from a cryptographically secure random generator, one key per board.

### 3.4 COMMAND (4 bytes, host → board)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 1 | `command` | Below |
| 1 | 3 | reserved | 0 |

| Value | Command | Effect |
|---|---|---|
| 1 | SAVE | Checks the pending config and key (§4) and writes them to flash. INFO's busy flag is set until the write is done, which takes up to 1 second |
| 2 | DISCARD | The pending config and key become the stored ones again |
| 3 | ERASE | Stores an empty config (no address) and no key, without the checks, and clears the pending ones: the board is not set up any more. Busy as for SAVE |
| 4 | REBOOT | The board restarts about 50 ms after the request completes; unsaved changes are lost. It starts in normal mode if a DualSense is attached by then |
| 5 | BOOTLOADER | The board restarts into its bootloader, for a firmware update |

### 3.5 Results

| Value | Name | Meaning |
|---|---|---|
| 0 | OK | Done |
| 1 | BAD_REQUEST | An unknown command, or reserved bytes not 0 |
| 2 | BAD_AUTH_MODE | `auth_mode` is not 0 or 1 |
| 3 | NO_KEY | HMAC mode without a key |
| 4 | BAD_ADDRESS | `address` breaks a rule in §4 |
| 5 | BAD_NETMASK | `netmask` breaks a rule in §4 |
| 6 | BAD_GATEWAY | `gateway` breaks a rule in §4 |
| 7 | FLASH_FAILED | Writing flash failed; the stored config is unchanged |

SET_REPORT of CONFIG or KEY sets `result` to OK. A command sets it once it is done; while INFO is
busy, `result` is not yet the command's.

## 4. Checks

SAVE stores the pending config and key only if:

- `auth_mode` is 0 or 1, and in mode 1 a key is pending;
- `netmask` is contiguous ones from the top, with a prefix of 8 to 30 bits;
- `address` is not 0.0.0.0, not in 127.0.0.0/8, not multicast or reserved (224.0.0.0 and above), and
  not the first or the last address of its subnet;
- `gateway` is 0.0.0.0, or an address in the board's subnet that is not its first or last address
  and not the board's own.

The board does not check `port` (0 stands for 9555) or `label`; a host SHOULD write a label in valid
UTF-8. The checks are the same in the SDK, so a host can run them before it writes anything.

## 5. Setting up a board

1. Find the board (§2) and read INFO. Go on only if `magic` is `DS5S` and `setup_version` is 1.
2. Write CONFIG, then KEY (in development mode, 32 zero bytes or nothing).
3. Read INFO: `result` is OK and `key_id` is the id of the key just written.
4. Send SAVE, then read INFO until busy is clear (give up after 2 seconds): `result` is OK, the board
   is set up, nothing is unsaved, and `saves` has grown by one.
5. Read CONFIG back and compare it with what was written.
6. Keep the board's id, label, address, port and key in the host's own board table.
7. Send REBOOT, or disconnect the board and attach its DualSense.

## 6. Host notes

- **Windows.** The HID class driver serves the board. Open its interface with `CreateFile`; use
  `HidD_GetFeature` and `HidD_SetFeature`, with the report ID in the first byte of the buffer.
- **Linux.** Use the board's hidraw node with the `HIDIOCGFEATURE` and `HIDIOCSFEATURE` ioctls. Give
  users access with a udev rule, for example in `/etc/udev/rules.d/70-ds5e.rules`:
  `SUBSYSTEM=="hidraw", ATTRS{idVendor}=="1209", ATTRS{idProduct}=="0001", ATTRS{product}=="ds5e setup", TAG+="uaccess"`.
  The product string keeps the rule to ds5e boards among the devices that share the test PID.
- **Browsers.** WebHID can set up a board too: request a device with filter
  `{vendorId: 0x1209, usagePage: 0xFF5E}` and use `sendFeatureReport` and `receiveFeatureReport`.
