#!/usr/bin/env python3
"""Second implementation of the ds5e wire formats, for the vectors in the C++ tests. MIT License.

Builds datagrams (docs/input-protocol.md, sections 3 to 8), derived nonces (nonce.hpp), and the
setup protocol's CONFIG report and key id (docs/setup-protocol.md, section 3) with only struct and
hmac, so the C++ code is checked against code that shares nothing with it.

    python protocol/tests/vectors.py
"""
import hashlib
import hmac
import struct

KEY = bytes(range(32))
SEED = bytes(range(0x40, 0x60))
HEADER = struct.Struct("<4sBBHII")
TAG_SIZE = 16


def datagram(msg_type, session_id, seq, body, tagged, key=KEY):
    length = HEADER.size + len(body) + TAG_SIZE
    head = HEADER.pack(b"DS5E", 1, msg_type, length, session_id, seq)
    tag = hmac.new(key, head + body, hashlib.sha256).digest()[:TAG_SIZE] if tagged else bytes(TAG_SIZE)
    return head + body + tag


def setup_key_id(key):
    return hmac.new(key, b"ds5e key id", hashlib.sha256).digest()[:8]


def nonce(seed, counter):
    mac = hmac.new(seed, b"ds5e nonce" + struct.pack("<Q", counter), hashlib.sha256).digest()
    return struct.unpack("<Q", mac[:8])[0]


STATE = struct.pack(
    "<II8B4H3h3hI",
    0xA1B2C3D4,                # host_time_us
    0x1002,                    # buttons: Cross, PS
    128, 64, 200, 128,         # lx, ly, rx, ry
    0, 255,                    # l2, r2
    2,                         # hat: right
    0x01 | (1 << 2),           # flags: touch 0 active, imu_source host
    960, 540, 0, 0,            # touch 0, touch 1
    16, -32, 48,               # gyro
    0, 4096, 0,                # accel
    0,                         # reserved
)

VECTORS = {
    "hello": datagram(0x01, 0, 0, struct.pack("<BB38x", 1, 1), tagged=False),
    "open": datagram(0x02, 0, 0, struct.pack("<QQIHH", 0x0123456789ABCDEF, 0xFEDCBA9876543210, 7, 100, 0),
                     tagged=True),
    "opened": datagram(0x82, 0x11223344, 0,
                       struct.pack("<QQIHH", 0x0123456789ABCDEF, 0xFEDCBA9876543210, 7, 100, 50), tagged=True),
    "state": datagram(0x03, 0x11223344, 7, STATE, tagged=True),
    "resync": datagram(0x85, 0xDEADBEEF, 0, b"", tagged=False),
    # SET_REPORT data stage: report ID 2, HMAC mode, port 9555, 192.168.1.50/24 via 192.168.1.1.
    "setup_config": bytes([2]) + struct.pack("<BBH4s4s4s16s", 1, 0, 9555, bytes([192, 168, 1, 50]),
                                             bytes([255, 255, 255, 0]), bytes([192, 168, 1, 1]), b"living room"),
    "setup_key_id": setup_key_id(KEY),
}


def main():
    for name, data in VECTORS.items():
        print(f"// {name}: {len(data)} bytes")
        for i in range(0, len(data), 16):
            print("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    for counter in range(3):
        print(f"// nonce(SEED, {counter}) = 0x{nonce(SEED, counter):016x}")


if __name__ == "__main__":
    main()
