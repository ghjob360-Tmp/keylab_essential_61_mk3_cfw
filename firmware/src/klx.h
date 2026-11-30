#ifndef KLX_H
#define KLX_H
#include <stdint.h>

#define KLX_VER_MAJOR 1
#define KLX_VER_MINOR 0
#define KLX_VER_PATCH 0

/* ----- SysEx framing: F0 7D 4B 4C <cmd> <payload> F7  (7D = non-commercial ID) */
#define KLX_SYSEX_ID   0x7D
#define KLX_SYSEX_ID1  0x4B   /* 'K' */
#define KLX_SYSEX_ID2  0x4C   /* 'L' */

/* host -> device */
#define KLX_C_HELLO   0x01
#define KLX_C_READ    0x02   /* idx                       -> R_READ idx status 128 nibbles */
#define KLX_C_WRITE   0x03   /* idx + 128 nibbles (stage) -> R_WRITE idx status */
#define KLX_C_APPLY   0x04   /* stage -> active (RAM)     -> R_APPLY status */
#define KLX_C_SAVE    0x05   /* active -> flash           -> R_SAVE status */
#define KLX_C_BYPASS  0x06   /* 0/1                       -> R_BYPASS state */
#define KLX_C_TEST    0x07   /* dst + nibbles             -> R_TEST status (sends bytes now) */
#define KLX_C_REVERT  0x08   /* active -> stage           -> R_REVERT status */
/* device -> host */
#define KLX_R_HELLO   0x41
#define KLX_R_READ    0x42
#define KLX_R_WRITE   0x43
#define KLX_R_APPLY   0x44
#define KLX_R_SAVE    0x45
#define KLX_R_BYPASS  0x46
#define KLX_R_TEST    0x47
#define KLX_R_REVERT  0x48
#define KLX_R_ERROR   0x7F

#define KLX_OK        0
#define KLX_E_ARG     1
#define KLX_E_CFG     2
#define KLX_E_BUSY    3
#define KLX_E_FLASH   4

/* ----- ports (rule src / dst bitmask) */
#define KLX_PORT_DIN  0x01   /* 5-pin MIDI out                 */
#define KLX_PORT_USB  0x02   /* USB cable 0 "... mk3 MIDI"     */
#define KLX_PORT_MCU  0x04   /* USB cable 2 "... mk3 MCU/HUI"  */
#define KLX_PORT_ALV  0x08   /* USB cable 3 "... mk3 ALV"      */

/* ----- data byte match modes */
#define KLX_DM_ANY    0
#define KLX_DM_NZ     1      /* value > 0  (e.g. button press)   */
#define KLX_DM_ZERO   2      /* value == 0 (e.g. button release) */
#define KLX_DM_EQ     3
#define KLX_DM_RANGE  4

/* ----- template placeholders (undefined MIDI bytes, never sent as-is) */
#define KLX_PH_D2     0xF4   /* original data 2 (value / velocity) */
#define KLX_PH_D1     0xF5   /* original data 1 (CC# / note)       */
#define KLX_PH_CHAN   0xF9   /* original channel 0..15             */
#define KLX_PH_STATUS 0xFD   /* original status byte               */

/* ----- rule flags */
#define KLX_RF_ENABLED 0x01
#define KLX_RF_PASS    0x02  /* also send the original message */
#define KLX_RF_FINAL   0x04  /* stop evaluating further rules  */

#define KLX_TPL_MAX    52
#define KLX_MAX_RULES  31
#define KLX_RULE_SIZE  64
#define KLX_CHUNK      64
#define KLX_CHUNKS     32
#define KLX_MAGIC      0x31584C4Bu  /* "KLX1" */
#define KLX_CFG_VERSION 1
#define KLX_CFG_ENABLED 0x01

typedef struct {
    uint8_t flags, src, st, stmask;
    uint8_t d1, d1mode, d1hi;
    uint8_t d2mode, d2a, d2b;
    uint8_t dst, len;
    uint8_t tpl[KLX_TPL_MAX];
} klx_rule_t;                       /* 64 bytes */

typedef struct {
    uint32_t magic;                 /* 0  */
    uint8_t  version, nrules, flags, rsv0;   /* 4 */
    uint8_t  rsv[6];                /* 8  */
    uint16_t sum;                   /* 14 */
} klx_hdr_t;                        /* 16 bytes */

typedef struct {
    klx_hdr_t  hdr;
    klx_rule_t rules[KLX_MAX_RULES];
    uint8_t    pad[2048 - 16 - KLX_MAX_RULES * 64];
} klx_cfg_t;

_Static_assert(sizeof(klx_rule_t) == 64, "rule size");
_Static_assert(sizeof(klx_cfg_t) == 2048, "cfg size");

struct rd { const uint8_t *p; int16_t len; };

#define KLX_FIFO0_PKTS 128
#define KLX_FIFOX_PKTS 64
#define KLX_SYSEX_PKTS_MAX 48
#define KLX_RX_MAX 300

#endif
