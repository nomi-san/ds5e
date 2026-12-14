# ds5e Input Protocol

**Status: draft v1, 2026-12-08.** Fields marked *provisional* may change before v1 is frozen.
License: MIT.

This document is the contract between a **host** and a **ds5e board**. Hosts may implement it
directly; the ds5e SDK implements it in C++.

---

## 1. Overview

A ds5e board is a controller adapter. Over USB it connects to a PlayStation 5, where it appears as a
DualSense wireless controller; it needs a genuine DualSense attached to its own USB host port. Over
Ethernet it is driven by a host: the host sends controller state, and the board reports its status and
passes on what the console sends to the controller (lightbar, player LEDs, rumble, trigger settings).

One board is one controller. A host may drive many boards; a board serves one host session at a time.

The key words MUST, SHOULD and MAY are used as described in RFC 2119.

---

## 2. Transport

- UDP over IPv4. Unicast, except for discovery (§9), which uses broadcast.
- The board listens on one port, **9555 by default**, chosen when the board is set up.
- The board answers HELLO and OPEN to the source address and port of the datagram it answers. During a
  session it sends STATUS and FEEDBACK to the address and port that opened the session.
- One message per datagram, at most 256 bytes. No fragmentation.
- Multi-byte integers are little-endian; signed integers are two's complement.
- Board addresses, ports and keys are written in the board's USB setup mode (`docs/setup-protocol.md`);
  this protocol never changes them.

---

## 3. Datagram layout

```
+-----------+--------------------+-----------+
|  header   |        body        |    tag    |
|   16 B    |  per message type  |   16 B    |
+-----------+--------------------+-----------+
```

### 3.1 Header

| Offset | Size | Field | Value |
|---|---|---|---|
| 0 | 4 | `magic` | ASCII `DS5E` (bytes `44 53 35 45`) |
| 4 | 1 | `version` | 1 |
| 5 | 1 | `type` | §5 |
| 6 | 2 | `length` | Total datagram length: 16 + body + 16 |
| 8 | 4 | `session_id` | Session the message belongs to; 0 outside a session |
| 12 | 4 | `seq` | Sequence number within the session and direction; 0 in handshake messages |

The first 8 bytes (`magic`, `version`, `type`, `length`) keep this layout in every future version.

### 3.2 Tag

Every datagram ends with a 16-byte tag field.

- **Tagged messages** (§5): the first 16 bytes of `HMAC-SHA256(key, datagram[0 .. length − 16])`,
  where `key` is the board's 32-byte key.
- **Untagged messages**, and all messages while the board is in development mode (§10): 16 zero bytes.

Receivers compare tags in constant time.

---

## 4. Validation

A receiver drops a datagram without answering (and MAY count it) when:

- it is shorter than 32 bytes, or `length` differs from the datagram's size;
- `magic` or `version` is wrong;
- `type` is unknown to the receiver, or not meant for its direction;
- the body is shorter than the minimum for its type (§5);
- a tagged message carries a wrong tag;
- a session message names a session other than the current one, or its `seq` is not greater than
  the last accepted `seq` of that session and direction.

A body longer than the receiver expects is accepted, and the extra bytes are ignored (§11).

---

## 5. Message types

| Type | Name | Direction | Tagged | Body (bytes) |
|---|---|---|---|---|
| `0x01` | HELLO | host → board | no | 40 |
| `0x02` | OPEN | host → board | yes | 24 |
| `0x03` | STATE | host → board | yes | 40 |
| `0x04` | CLOSE | host → board | yes | 0 |
| `0x81` | CHALLENGE | board → host | no | 40 |
| `0x82` | OPENED | board → host | yes | 24 |
| `0x83` | STATUS | board → host | yes | 36 |
| `0x84` | FEEDBACK | board → host | yes | 56 |
| `0x85` | RESYNC | board → host | no | 0 |

---

## 6. Sessions

### 6.1 Handshake

```
host                                          board
 |  HELLO  -------------------------------->   |
 |  <-------------------------------  CHALLENGE |  fresh board_nonce
 |  OPEN (board_nonce, host_nonce), tagged --> |  the tag proves the key; the nonce proves freshness
 |  <---------------------------  OPENED, tagged|  new session_id, host_nonce echoed
 |  STATE, STATE, ...  -------------------->   |
 |  <------------------  STATUS, FEEDBACK, ...  |
```

- The board answers every valid HELLO with a CHALLENGE carrying a fresh random `board_nonce`. A
  `board_nonce` is good for one OPEN within 5 s; the board keeps only the 4 newest.
- On an OPEN with a valid tag and a valid `board_nonce`, the board ends any current session, starts a
  new one with a random non-zero `session_id` that differs from the previous one, and answers OPENED.
  The nonce is then used up.
- The host accepts OPENED only with a valid tag and its own `host_nonce` echoed. OPENED's header
  carries the new `session_id`.
- If no CHALLENGE or OPENED arrives within 200 ms, the host starts again with HELLO. After 5 attempts
  it reports the board unreachable and keeps trying every second.

### 6.2 During a session

- **Sequence numbers.** OPENED has `seq` 0. After it, each side numbers its own messages from 1 upward,
  one per message. A receiver accepts only a `seq` greater than the last one it accepted, so late and
  duplicate datagrams are dropped (latest wins). A sender about to wrap `seq` MUST open a new session.
- **Host.** Sends STATE as soon as its state changes, and at least every 8 ms while nothing changes
  (heartbeat).
- **Board.** Sends STATUS every `status_interval_ms` (from OPENED) and immediately when `usb_state`,
  `pad_state` or `input_state` change; sends FEEDBACK as in §8.5.
- **Lost board.** A host that receives no valid STATUS for 500 ms runs the handshake again.

### 6.3 Ending a session

- CLOSE ends the session and clears the host's input at once (§7.6).
- A valid OPEN from any host replaces the current session. The replaced host notices through RESYNC
  or missing STATUS.
- A reboot ends the session. When a STATE or CLOSE arrives for a session the board does not have, it
  answers RESYNC (at most once per 100 ms per source address), with the unknown `session_id` in the
  header. RESYNC is untagged, so a host treats it only as a reason to run the handshake again.

### 6.4 Failsafe

When no valid STATE arrives for `failsafe_ms` (from OPENED, 100 ms by default), the controller input
goes neutral (§7.6) until the next valid STATE. The session stays open.

---

## 7. Controller state (STATE body, 40 bytes)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | `host_time_us` | Host clock in microseconds, any epoch, wraps; echoed in STATUS |
| 4 | 4 | `buttons` | §7.2 |
| 8 | 1 | `lx` | Left stick X, §7.1 |
| 9 | 1 | `ly` | Left stick Y |
| 10 | 1 | `rx` | Right stick X |
| 11 | 1 | `ry` | Right stick Y |
| 12 | 1 | `l2` | Left trigger, 0 released … 255 fully pressed |
| 13 | 1 | `r2` | Right trigger |
| 14 | 1 | `hat` | D-pad, §7.3 |
| 15 | 1 | `flags` | Bit 0: touch point 0 active. Bit 1: touch point 1 active. Bits 2–3: `imu_source` (§7.5). Bits 4–7: 0 |
| 16 | 2 | `touch0_x` | §7.4 |
| 18 | 2 | `touch0_y` | |
| 20 | 2 | `touch1_x` | |
| 22 | 2 | `touch1_y` | |
| 24 | 6 | `gyro[3]` | int16 ×3, §7.5 |
| 30 | 6 | `accel[3]` | int16 ×3, §7.5 |
| 36 | 4 | reserved | 0 |

The board applies the newest STATE to the controller's next USB input report. States are not queued.

### 7.1 Sticks

0 is full left or full up, 255 full right or full down, 128 the center. Map a signed source range
linearly onto 0 … 255 with its zero at 128. Sources with +Y meaning up (XInput, SDL) need Y inverted.

### 7.2 Buttons

| Bit | Button |
|---|---|
| 0 | Square |
| 1 | Cross |
| 2 | Circle |
| 3 | Triangle |
| 4 | L1 |
| 5 | R1 |
| 6–7 | Reserved, 0. The board sets the L2/R2 button bits itself whenever `l2`/`r2` is non-zero, as the controller does |
| 8 | Create |
| 9 | Options |
| 10 | L3 |
| 11 | R3 |
| 12 | PS |
| 13 | Touchpad click |
| 14 | Mute |
| 15–31 | Reserved, 0 |

### 7.3 D-pad

`hat`: 0 up, 1 up-right, 2 right, 3 down-right, 4 down, 5 down-left, 6 left, 7 up-left, 8 released.
Values above 8 count as 8. Hosts with four direction buttons SHOULD treat up+down, and left+right, as
released on that axis.

### 7.4 Touch

Up to two points in the touchpad's own resolution: `x` 0 … 1919 from left to right, `y` 0 … 1079 from
top to bottom. A point counts only while its active flag is set; the coordinates of an inactive point
are ignored. The board assigns contact identifiers: each time a point becomes active it gets a new one.
Hosts that read another touch surface scale both axes to this resolution.

### 7.5 Motion

`imu_source`:

| Value | Motion data used by the board |
|---|---|
| 0 | Neutral: no rotation, controller at rest and level |
| 1 | `gyro` and `accel` from this STATE |
| 2 | The board's attached DualSense's own sensors |
| 3 | Reserved; treated as 0 |

The axes are the controller's own. With the controller level and face up, its L1/R1 edge pointing
away from the player: **x** points to the right, **y** out of the face (up), **z** toward the player.

- `gyro`: angular rate, 1/16 °/s per unit (±2047 °/s), positive by the right-hand rule about each
  axis: `gyro[0]` (pitch) while the L1/R1 edge rises, `gyro[1]` (yaw) while the controller turns
  counter-clockwise seen from above, `gyro[2]` (roll) while the right grip rises.
- `accel`: acceleration including gravity, 1/4096 g per unit (±8 g). A controller at rest and level
  reads about (0, +4096, 0).
- Neutral (`imu_source` 0) means no rotation and an acceleration of (0, +1 g, 0).
- The board converts these values to the attached controller's own sensor scale and calibration.
- These are the directions a DualSense reports natively, so motion data taken from a DualSense needs
  only scaling.

### 7.6 Neutral state

Sticks 128, triggers 0, `hat` 8, no buttons, no touch, `imu_source` 0. The session uses this state
before its first STATE, after `failsafe_ms` without STATE and after CLOSE.

With no session, a keyed board sends neutral input. In development mode (§10), the Teensy firmware
passes through the attached DualSense's own reports while no session is open. A failsafe leaves
the session open and keeps the output neutral in both modes.

---

## 8. Other messages

### 8.1 HELLO (host → board, body 40 bytes, untagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 1 | `min_version` | Lowest protocol version the host speaks (1) |
| 1 | 1 | `max_version` | Highest (1) |
| 2 | 38 | reserved | 0 |

HELLO is padded to the size of CHALLENGE so that a board never answers with more bytes than it
received; boards drop shorter HELLOs.

### 8.2 CHALLENGE (board → host, body 40 bytes, untagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | `board_nonce` | Fresh random value (§6.1) |
| 8 | 8 | `board_id` | Stable, unique per board |
| 16 | 4 | `firmware_version` | major × 65536 + minor × 256 + patch |
| 20 | 1 | `min_version` | Lowest protocol version the board speaks |
| 21 | 1 | `max_version` | Highest |
| 22 | 1 | `auth_mode` | 0 development (tags not checked), 1 HMAC-SHA256 |
| 23 | 1 | `flags` | Bit 0: console connected (USB configured). Bit 1: attached DualSense ready. Bit 2: a session is active |
| 24 | 16 | `label` | UTF-8, NUL-padded, set in setup mode |

The host proceeds only if the version ranges overlap. CHALLENGE is untagged; its content is
informational until OPENED has been verified.

### 8.3 OPEN (host → board, body 24 bytes, tagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | `board_nonce` | From the CHALLENGE |
| 8 | 8 | `host_nonce` | Fresh random value |
| 16 | 4 | `subscribe` | Bit 0: STATUS (should be set). Bit 1: FEEDBACK output report. Bit 2: FEEDBACK haptic envelope. Other bits 0 |
| 20 | 2 | `failsafe_ms` | 0 for the default (100); the board clamps to 20 … 1000 |
| 22 | 2 | reserved | 0 |

### 8.4 OPENED (board → host, body 24 bytes, tagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | `board_nonce` | As in OPEN |
| 8 | 8 | `host_nonce` | Echoed from OPEN |
| 16 | 4 | `subscribe` | Subscriptions granted |
| 20 | 2 | `failsafe_ms` | Effective failsafe time |
| 22 | 2 | `status_interval_ms` | STATUS period (50 by default) |

### 8.5 FEEDBACK (board → host, body 56 bytes, tagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | `output_count` | Output reports received from the console since boot |
| 4 | 1 | `haptic_left` | 0 … 255, envelope of the left haptic channel (*provisional*) |
| 5 | 1 | `haptic_right` | Same for the right |
| 6 | 2 | `report_length` | 48 once the console has sent an output report; 0 before that, and after a USB reset |
| 8 | 48 | `output_report` | What the console has set on the controller, as one DualSense USB output report, report ID 0x02 first; all 0 while `report_length` is 0 |

The console's output reports set the lightbar color, the player LEDs, the mute LED, the rumble
motors and the adaptive-trigger effects. Each report changes only the parts its valid flags name
(bytes 1, 2 and 39, counting the report ID as byte 0; bit 0 is the least significant), and a
DualSense keeps the rest. The board keeps them the same way, so that `output_report` holds
everything the console has set, however many reports arrived between two FEEDBACKs and whenever
the session began:

- for each part in the table, the bytes and flag bits of the newest report that named the part;
- every other byte and flag bit as in the newest report.

| Part | Named by | Flag bits that go with it | Bytes |
|---|---|---|---|
| Motors | byte 1 bit 0, or byte 39 bit 2 | byte 1 bits 0–1, byte 39 bit 2 | 3 (right), 4 (left) |
| Right trigger effect | byte 1 bit 2 | byte 1 bit 2 | 11 … 21 |
| Left trigger effect | byte 1 bit 3 | byte 1 bit 3 | 22 … 32 |
| Mute LED | byte 2 bit 0 | byte 2 bit 0 | 9 |
| Power save control (microphone mute) | byte 2 bit 1 | byte 2 bit 1 | 10 |
| Lightbar color | byte 2 bit 2 | byte 2 bit 2 | 45 … 47 |
| Player LEDs | byte 2 bit 4 | byte 2 bit 4 | 44 |
| Lightbar setup | byte 39 bit 1 | byte 39 bit 1 | 42 |

When the console resets or detaches the USB device (`usb_state` becomes detached or attached), the
board forgets all of it, as a DualSense does: `report_length` becomes 0, and a host SHOULD stop the
rumble it plays for the console. Reports other than a whole USB output report (ID 0x02, 48 bytes)
are counted and otherwise ignored.

Sent when `output_report` or the haptic envelope changes (at most every 10 ms), and every second
otherwise, for the parts the host subscribed to. The SDK provides decoding helpers.

### 8.6 STATUS (board → host, body 36 bytes, tagged)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | `board_time_us` | Board clock in microseconds, wraps |
| 4 | 4 | `state_seq` | `seq` of the newest STATE applied (0: none yet) |
| 8 | 4 | `state_host_time_us` | That STATE's `host_time_us` |
| 12 | 2 | `rx_to_usb_us` | From receiving that STATE to the first USB report that carried it; `0xFFFF` while not yet sent |
| 14 | 2 | `poll_interval_us` | Measured interval between the console's input reads |
| 16 | 1 | `usb_state` | 0 detached, 1 attached, 2 addressed, 3 configured, 4 suspended |
| 17 | 1 | `pad_state` | Attached DualSense: 0 absent, 1 starting, 2 ready, 3 error |
| 18 | 1 | `input_state` | 0 neutral (no STATE yet), 1 live, 2 failsafe |
| 19 | 1 | reserved | 0 |
| 20 | 4 | `rx_accepted` | STATE messages accepted in this session |
| 24 | 4 | `rx_dropped` | Datagrams dropped since boot, any reason |
| 28 | 4 | `ctl_forwarded` | Console requests answered through the attached DualSense since boot |
| 32 | 4 | `ctl_failed` | Console requests that could not be answered since boot |

A host estimates latency to the board's USB endpoint from `state_host_time_us`, the arrival time
of the STATUS and `rx_to_usb_us`. The Teensy records the time when it queues the report.
`rx_accepted` counts STATE messages accepted by the board. STATUS cannot confirm that a console
acted on the report.

### 8.7 CLOSE (host → board, empty body, tagged) and RESYNC (board → host, empty body, untagged)

See §6.3.

---

## 9. Discovery

A host sends HELLO to the broadcast address of the boards' subnet (or 255.255.255.255) on the board
port. Each board answers with a CHALLENGE to the sender, and the host tells boards apart by `board_id`
and `label`. Boards answer at most 20 HELLOs per second. A CHALLENGE received through discovery can be
used for OPEN like any other.

---

## 10. Security

- **Provided:** mutual authentication with the board's key, integrity, and replay protection (a fresh
  board nonce per session and strictly increasing sequence numbers).
- **Not provided:** confidentiality (controller input is not secret), availability against flooding,
  or protection from anyone who holds the key.
- **Keys:** 32 random bytes per board, written only in setup mode, which requires physical access to
  the board's USB port. Physical access can also replace a key; that is the intended way to recover a
  board.
- **Untagged messages** (HELLO, CHALLENGE, RESYNC) cannot start, change or end a session.
- **Development mode:** a board with `auth_mode` 0 ignores tags and sends zero tags. It exists for
  development only; the SDK refuses it unless explicitly enabled.
- **Deployment:** put the boards on a network segment that only the host can reach.

---

## 11. Versioning and extensibility

- `version` is the major version. Its first 8 header bytes never change, so any host can read a
  CHALLENGE's version range.
- Within a major version:
  - new message types may be added; receivers ignore unknown types;
  - fields may be appended to a body; receivers ignore bytes they do not know, and `length` tells
    where the tag starts;
  - reserved fields and bits are sent as 0 and ignored on receipt.
- *Provisional* fields may change until v1 is frozen together with test vectors.

---

## 12. Constants

| Name | Value |
|---|---|
| Default board port | 9555 |
| Largest datagram | 256 bytes |
| STATE heartbeat | At least every 8 ms |
| Failsafe | 100 ms by default, 20 … 1000 ms |
| STATUS period | 50 ms by default, plus on change |
| FEEDBACK | On change (at most every 10 ms), otherwise every 1 s |
| Board considered lost | 500 ms without STATUS |
| Handshake retry | 200 ms, 5 attempts, then every 1 s |
| `board_nonce` | Single use, valid 5 s, 4 outstanding |
| RESYNC | At most once per 100 ms per source |
| Discovery answers | At most 20 per second |

---

## 13. Notes for host implementers

- **Sending.** Send STATE immediately when the state changes and run an 8 ms heartbeat. There is no
  benefit in sending faster than new input appears: the console reads the controller every 4 ms.
- **Mapping a gamepad** (XInput or SDL names): A/B/X/Y → Cross/Circle/Square/Triangle,
  Back/View → Create, Start/Menu → Options, Guide → PS, LB/RB → L1/R1, stick clicks → L3/R3. An Xbox
  Share button is a natural touchpad click. Triggers: XInput 0 … 255 as is; SDL 0 … 32767 scaled to
  0 … 255.
- **Keyboard.** Digital keys give full deflection (stick 0 or 255) and full trigger travel (255).
- **Deadzones.** The board passes stick and trigger values on unchanged, and games apply their own
  deadzones. A host that reads worn physical sticks (for example through SDL or WebHID) may filter
  them or apply a deadzone before sending.
- **Latency.** Log `now − state_host_time_us` from each STATUS, and `rx_to_usb_us`.
- **Rumble and lights.** Decode `output_report` afresh from each FEEDBACK: it holds everything the
  console has set (§8.5), so it is not merged into earlier ones. For rumble, the haptic envelope is
  the alternative.

---

## 14. Open items before v1 is frozen

- Which audio channels feed `haptic_left` / `haptic_right`.
- Test vectors (byte dumps with a known key). `protocol/tests/vectors.py` builds them independently of
  the C++ code and `protocol/tests/wire_test.cpp` checks the codec against them; they move into this
  document when v1 is frozen.
