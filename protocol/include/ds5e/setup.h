/*
 * ds5e setup protocol: the USB setup mode's feature reports (draft v1).
 * Specification: docs/setup-protocol.md. MIT License.
 *
 * Multi-byte numbers are little-endian; IPv4 addresses are four bytes in network order. The packed
 * structs follow the conventions in protocol.h: copy whole structs in and out of report buffers.
 */
#ifndef DS5E_SETUP_H
#define DS5E_SETUP_H

#include "ds5e/protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- USB device (spec §2) --------------------------------------------------------------- */

#define DS5E_SETUP_VID            0x1209u /* pid.codes */
/* pid.codes' test PID: not unique, so hosts also match the usage page and the product string. */
#define DS5E_SETUP_PID            0x0001u
#define DS5E_SETUP_USAGE_PAGE     0xFF5Eu
#define DS5E_SETUP_USAGE          0x0001u
#define DS5E_SETUP_MANUFACTURER   "ds5e"
#define DS5E_SETUP_PRODUCT        "ds5e setup"

/* ---- Reports (spec §2.1, §3) ------------------------------------------------------------ */

#define DS5E_SETUP_MAGIC          "DS5S" /* 4 bytes, no terminator */
#define DS5E_SETUP_VERSION        1u

#define DS5E_SETUP_REPORT_INFO    1u /* GET_REPORT */
#define DS5E_SETUP_REPORT_CONFIG  2u /* GET_REPORT, SET_REPORT */
#define DS5E_SETUP_REPORT_KEY     3u /* SET_REPORT */
#define DS5E_SETUP_REPORT_COMMAND 4u /* SET_REPORT */

#define DS5E_SETUP_KEY_ID_SIZE    8u

/* INFO.flags */
#define DS5E_SETUP_FLAG_SET_UP    0x01u /* a config with an address is stored */
#define DS5E_SETUP_FLAG_UNSAVED   0x02u /* the pending config or key differs from the stored one */
#define DS5E_SETUP_FLAG_BUSY      0x04u /* a command is running */

/* COMMAND.command */
#define DS5E_SETUP_CMD_SAVE       1u
#define DS5E_SETUP_CMD_DISCARD    2u
#define DS5E_SETUP_CMD_ERASE      3u
#define DS5E_SETUP_CMD_REBOOT     4u
#define DS5E_SETUP_CMD_BOOTLOADER 5u

/* INFO.result */
#define DS5E_SETUP_OK             0u
#define DS5E_SETUP_BAD_REQUEST    1u
#define DS5E_SETUP_BAD_AUTH_MODE  2u
#define DS5E_SETUP_NO_KEY         3u
#define DS5E_SETUP_BAD_ADDRESS    4u
#define DS5E_SETUP_BAD_NETMASK    5u
#define DS5E_SETUP_BAD_GATEWAY    6u
#define DS5E_SETUP_FLASH_FAILED   7u

#pragma pack(push, 1)

typedef struct ds5e_setup_info {     /* spec §3.1, report 1 */
    uint8_t  magic[4];               /* "DS5S" */
    uint8_t  setup_version;          /* DS5E_SETUP_VERSION */
    uint8_t  min_version;            /* input protocol versions the firmware speaks */
    uint8_t  max_version;
    uint8_t  flags;                  /* DS5E_SETUP_FLAG_* */
    uint64_t board_id;
    uint32_t firmware_version;
    uint8_t  mac[6];
    uint8_t  result;                 /* DS5E_SETUP_OK or an error */
    uint8_t  reserved0;
    uint8_t  key_id[DS5E_SETUP_KEY_ID_SIZE]; /* of the pending key; all 0 without one */
    uint32_t saves;                  /* times the setup was written to flash */
    uint8_t  reserved1[8];
} ds5e_setup_info;

typedef struct ds5e_setup_config {   /* spec §3.2, report 2 */
    uint8_t  auth_mode;              /* DS5E_AUTH_NONE or DS5E_AUTH_HMAC_SHA256 */
    uint8_t  reserved;
    uint16_t port;                   /* 0 stands for DS5E_DEFAULT_PORT */
    uint8_t  address[4];             /* 0.0.0.0: not set up */
    uint8_t  netmask[4];
    uint8_t  gateway[4];             /* 0.0.0.0: none */
    char     label[DS5E_LABEL_SIZE]; /* UTF-8, NUL-padded */
} ds5e_setup_config;

typedef struct ds5e_setup_command {  /* spec §3.4, report 4 */
    uint8_t command;                 /* DS5E_SETUP_CMD_* */
    uint8_t reserved[3];
} ds5e_setup_command;

#pragma pack(pop)

/* Report sizes, without the report ID. KEY is DS5E_KEY_SIZE bytes. */
#define DS5E_SETUP_INFO_SIZE      48u
#define DS5E_SETUP_CONFIG_SIZE    32u
#define DS5E_SETUP_COMMAND_SIZE   4u

DS5E_STATIC_ASSERT(sizeof(ds5e_setup_info) == DS5E_SETUP_INFO_SIZE, "INFO is 48 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_setup_config) == DS5E_SETUP_CONFIG_SIZE, "CONFIG is 32 bytes");
DS5E_STATIC_ASSERT(sizeof(ds5e_setup_command) == DS5E_SETUP_COMMAND_SIZE, "COMMAND is 4 bytes");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_info, board_id) == 8, "INFO.board_id at 8");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_info, result) == 26, "INFO.result at 26");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_info, key_id) == 28, "INFO.key_id at 28");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_info, saves) == 36, "INFO.saves at 36");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_config, address) == 4, "CONFIG.address at 4");
DS5E_STATIC_ASSERT(offsetof(ds5e_setup_config, label) == 16, "CONFIG.label at 16");

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* DS5E_SETUP_H */
