/*
 * ds5e input protocol: wire definitions (draft v1).
 * Specification: docs/input-protocol.md. MIT License.
 *
 * Every multi-byte field is little-endian on the wire. On little-endian targets (x86-64, ARM
 * Cortex-M) the packed structs below match the wire layout byte for byte; big-endian targets must
 * convert field by field. Copy whole structs (memcpy) in and out of datagram buffers; do not take
 * pointers to members of packed structs.
 */
#ifndef DS5E_PROTOCOL_H
#define DS5E_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define DS5E_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
extern "C" {
#else
#define DS5E_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* ---- Framing (spec §2, §3) -------------------------------------------------------------- */

#define DS5E_MAGIC               "DS5E" /* 4 bytes on the wire, no terminator */
#define DS5E_PROTOCOL_VERSION    1u
#define DS5E_DEFAULT_PORT        9555u
#define DS5E_HEADER_SIZE         16u
#define DS5E_TAG_SIZE            16u
#define DS5E_KEY_SIZE            32u
#define DS5E_MAX_DATAGRAM        256u
#define DS5E_LABEL_SIZE          16u
#define DS5E_OUTPUT_REPORT_SIZE  48u

#define DS5E_DATAGRAM_SIZE(body_size) (DS5E_HEADER_SIZE + (body_size) + DS5E_TAG_SIZE)

/* Message types, header.type (spec §5). */
#define DS5E_MSG_HELLO      0x01u /* host -> board, untagged */
#define DS5E_MSG_OPEN       0x02u /* host -> board, tagged   */
#define DS5E_MSG_STATE      0x03u /* host -> board, tagged   */
#define DS5E_MSG_CLOSE      0x04u /* host -> board, tagged   */
#define DS5E_MSG_CHALLENGE  0x81u /* board -> host, untagged */
#define DS5E_MSG_OPENED     0x82u /* board -> host, tagged   */
#define DS5E_MSG_STATUS     0x83u /* board -> host, tagged   */
#define DS5E_MSG_FEEDBACK   0x84u /* board -> host, tagged   */
#define DS5E_MSG_RESYNC     0x85u /* board -> host, untagged */

/* ---- Wire layouts ----------------------------------------------------------------------- */

#pragma pack(push, 1)

typedef struct ds5e_header {         /* spec §3.1 */
    uint8_t  magic[4];               /* "DS5E" */
    uint8_t  version;                /* DS5E_PROTOCOL_VERSION */
    uint8_t  type;                   /* DS5E_MSG_* */
    uint16_t length;                 /* whole datagram: header + body + tag */
    uint32_t session_id;             /* 0 outside a session */
    uint32_t seq;                    /* per session and direction; 0 in handshake messages */
} ds5e_header;

typedef struct ds5e_hello {          /* spec §8.1; padded to the size of CHALLENGE */
    uint8_t  min_version;
    uint8_t  max_version;
    uint8_t  reserved[38];
} ds5e_hello;

typedef struct ds5e_challenge {      /* spec §8.2 */
    uint64_t board_nonce;
    uint64_t board_id;
    uint32_t firmware_version;       /* major * 65536 + minor * 256 + patch */
    uint8_t  min_version;
    uint8_t  max_version;
    uint8_t  auth_mode;              /* DS5E_AUTH_* */
    uint8_t  flags;                  /* DS5E_BOARD_* */
    char     label[DS5E_LABEL_SIZE]; /* UTF-8, NUL-padded */
} ds5e_challenge;

typedef struct ds5e_open {           /* spec §8.3 */
    uint64_t board_nonce;
    uint64_t host_nonce;
    uint32_t subscribe;              /* DS5E_SUB_* */
    uint16_t failsafe_ms;            /* 0 = default */
    uint16_t reserved;
} ds5e_open;

typedef struct ds5e_opened {         /* spec §8.4 */
    uint64_t board_nonce;
    uint64_t host_nonce;
    uint32_t subscribe;
    uint16_t failsafe_ms;
    uint16_t status_interval_ms;
} ds5e_opened;

typedef struct ds5e_state {          /* spec §7 */
    uint32_t host_time_us;
    uint32_t buttons;                /* DS5E_BTN_* */
    uint8_t  lx, ly, rx, ry;         /* 0 left/up, 128 center, 255 right/down */
    uint8_t  l2, r2;                 /* 0 released .. 255 fully pressed */
    uint8_t  hat;                    /* 0 up .. 7 up-left, 8 released */
    uint8_t  flags;                  /* DS5E_STATE_* */
    uint16_t touch0_x, touch0_y;     /* 0..1919, 0..1079 */
    uint16_t touch1_x, touch1_y;
    int16_t  gyro[3];                /* 1/16 deg/s about x, y, z; right-hand rule (spec §7.5) */
    int16_t  accel[3];               /* 1/4096 g; x right, y out of the face, z toward the player */
    uint32_t reserved;
} ds5e_state;

typedef struct ds5e_feedback {       /* spec §8.5 */
    uint32_t output_count;
    uint8_t  haptic_left;            /* provisional */
    uint8_t  haptic_right;           /* provisional */
    uint16_t report_length;
    uint8_t  output_report[DS5E_OUTPUT_REPORT_SIZE];
} ds5e_feedback;

typedef struct ds5e_status {         /* spec §8.6 */
    uint32_t board_time_us;
    uint32_t state_seq;
    uint32_t state_host_time_us;
    uint16_t rx_to_usb_us;           /* DS5E_RX_TO_USB_PENDING while not yet sent */
    uint16_t poll_interval_us;
    uint8_t  usb_state;              /* DS5E_USB_* */
    uint8_t  pad_state;              /* DS5E_PAD_* */
    uint8_t  input_state;            /* DS5E_INPUT_* */
    uint8_t  reserved;
    uint32_t rx_accepted;
    uint32_t rx_dropped;
    uint32_t ctl_forwarded;
    uint32_t ctl_failed;
} ds5e_status;

#pragma pack(pop)

DS5E_STATIC_ASSERT(sizeof(ds5e_header) == 16, "header is 16 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_hello) == 40, "HELLO body is 40 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_challenge) == 40, "CHALLENGE body is 40 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_open) == 24, "OPEN body is 24 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_opened) == 24, "OPENED body is 24 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_state) == 40, "STATE body is 40 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_feedback) == 56, "FEEDBACK body is 56 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_status) == 36, "STATUS body is 36 bytes");
DS5E_STATIC_ASSERT(offsetof(ds5e_header, length) == 6, "header.length at 6");
DS5E_STATIC_ASSERT(offsetof(ds5e_header, seq) == 12, "header.seq at 12");
DS5E_STATIC_ASSERT(offsetof(ds5e_challenge, label) == 24, "CHALLENGE.label at 24");
DS5E_STATIC_ASSERT(offsetof(ds5e_state, hat) == 14, "STATE.hat at 14");
DS5E_STATIC_ASSERT(offsetof(ds5e_state, touch0_x) == 16, "STATE.touch0_x at 16");
DS5E_STATIC_ASSERT(offsetof(ds5e_state, gyro) == 24, "STATE.gyro at 24");
DS5E_STATIC_ASSERT(offsetof(ds5e_state, accel) == 30, "STATE.accel at 30");
DS5E_STATIC_ASSERT(offsetof(ds5e_feedback, output_report) == 8, "FEEDBACK.output_report at 8");
DS5E_STATIC_ASSERT(offsetof(ds5e_status, usb_state) == 16, "STATUS.usb_state at 16");
DS5E_STATIC_ASSERT(offsetof(ds5e_status, ctl_failed) == 32, "STATUS.ctl_failed at 32");

/* ---- Field values ----------------------------------------------------------------------- */

/* ds5e_state.buttons (spec §7.2). Bits 6-7 are reserved: the board sets the L2/R2 bits itself
   whenever l2/r2 is non-zero. */
#define DS5E_BTN_SQUARE    (1u << 0)
#define DS5E_BTN_CROSS     (1u << 1)
#define DS5E_BTN_CIRCLE    (1u << 2)
#define DS5E_BTN_TRIANGLE  (1u << 3)
#define DS5E_BTN_L1        (1u << 4)
#define DS5E_BTN_R1        (1u << 5)
#define DS5E_BTN_CREATE    (1u << 8)
#define DS5E_BTN_OPTIONS   (1u << 9)
#define DS5E_BTN_L3        (1u << 10)
#define DS5E_BTN_R3        (1u << 11)
#define DS5E_BTN_PS        (1u << 12)
#define DS5E_BTN_TOUCHPAD  (1u << 13)
#define DS5E_BTN_MUTE      (1u << 14)

/* ds5e_state.hat (spec §7.3). */
#define DS5E_HAT_UP         0u
#define DS5E_HAT_UP_RIGHT   1u
#define DS5E_HAT_RIGHT      2u
#define DS5E_HAT_DOWN_RIGHT 3u
#define DS5E_HAT_DOWN       4u
#define DS5E_HAT_DOWN_LEFT  5u
#define DS5E_HAT_LEFT       6u
#define DS5E_HAT_UP_LEFT    7u
#define DS5E_HAT_RELEASED   8u

/* ds5e_state.flags (spec §7). */
#define DS5E_STATE_TOUCH0_ACTIVE  0x01u
#define DS5E_STATE_TOUCH1_ACTIVE  0x02u
#define DS5E_STATE_IMU_SHIFT      2u
#define DS5E_STATE_IMU_MASK       (3u << DS5E_STATE_IMU_SHIFT)
#define DS5E_IMU_NEUTRAL          0u /* imu_source values (spec §7.5) */
#define DS5E_IMU_HOST             1u
#define DS5E_IMU_PAD              2u

#define DS5E_STICK_CENTER         128u
#define DS5E_TOUCH_WIDTH          1920u
#define DS5E_TOUCH_HEIGHT         1080u
#define DS5E_GYRO_UNITS_PER_DPS   16
#define DS5E_ACCEL_UNITS_PER_G    4096

/* ds5e_open.subscribe (spec §8.3). */
#define DS5E_SUB_STATUS           0x1u
#define DS5E_SUB_FEEDBACK_REPORT  0x2u
#define DS5E_SUB_FEEDBACK_HAPTICS 0x4u

/* ds5e_challenge.auth_mode and .flags (spec §8.2). */
#define DS5E_AUTH_NONE               0u /* development only */
#define DS5E_AUTH_HMAC_SHA256        1u
#define DS5E_BOARD_CONSOLE_CONNECTED 0x1u
#define DS5E_BOARD_PAD_READY         0x2u
#define DS5E_BOARD_SESSION_ACTIVE    0x4u

/* ds5e_status fields (spec §8.6). */
#define DS5E_RX_TO_USB_PENDING  0xFFFFu
#define DS5E_USB_DETACHED       0u
#define DS5E_USB_ATTACHED       1u
#define DS5E_USB_ADDRESSED      2u
#define DS5E_USB_CONFIGURED     3u
#define DS5E_USB_SUSPENDED      4u
#define DS5E_PAD_ABSENT         0u
#define DS5E_PAD_STARTING       1u
#define DS5E_PAD_READY          2u
#define DS5E_PAD_ERROR          3u
#define DS5E_INPUT_NEUTRAL      0u
#define DS5E_INPUT_LIVE         1u
#define DS5E_INPUT_FAILSAFE     2u

/* ---- Timing (spec §12), milliseconds unless noted --------------------------------------- */

#define DS5E_HEARTBEAT_MS             8u
#define DS5E_FAILSAFE_DEFAULT_MS      100u
#define DS5E_FAILSAFE_MIN_MS          20u
#define DS5E_FAILSAFE_MAX_MS          1000u
#define DS5E_STATUS_INTERVAL_MS       50u
#define DS5E_FEEDBACK_MIN_GAP_MS      10u
#define DS5E_FEEDBACK_REFRESH_MS      1000u
#define DS5E_LINK_TIMEOUT_MS          500u
#define DS5E_HANDSHAKE_RETRY_MS       200u
#define DS5E_HANDSHAKE_ATTEMPTS       5u
#define DS5E_HANDSHAKE_SLOW_RETRY_MS  1000u
#define DS5E_NONCE_LIFETIME_MS        5000u
#define DS5E_NONCES_OUTSTANDING       4u
#define DS5E_RESYNC_MIN_GAP_MS        100u
#define DS5E_DISCOVERY_MAX_PER_SECOND 20u

/* ---- Helpers ---------------------------------------------------------------------------- */

/* The neutral controller state (spec §7.6). host_time_us is left at 0. */
static inline void ds5e_state_set_neutral(ds5e_state *s)
{
#ifdef __cplusplus
    ds5e_state n = {};
#else
    ds5e_state n = {0};
#endif
    n.lx = n.ly = n.rx = n.ry = DS5E_STICK_CENTER;
    n.hat = DS5E_HAT_RELEASED;
    *s = n;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* DS5E_PROTOCOL_H */
