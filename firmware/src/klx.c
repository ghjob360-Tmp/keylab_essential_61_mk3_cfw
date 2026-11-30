/*
 * KLX - "KeyLab eXtension" for Arturia KeyLab Essential mk3, stock firmware 1.2.1.
 *
 * A small MIDI translator that lives in the unused flash after the stock
 * application. It hooks the firmware's MIDI output router, so every message
 * the keyboard is about to send (keys, pads, knobs, faders, DAW/MCU transport
 * buttons...) can be matched against user rules and replaced by / followed by
 * arbitrary MIDI bytes - including SysEx such as MIDI Machine Control.
 *
 * Rules are edited over USB with SysEx (manufacturer ID 0x7D = non-commercial)
 * from the web app, applied live in RAM and optionally saved to a dedicated
 * flash page (0x0803C000) so they survive power cycles.
 *
 * Design rules for safety:
 *   - Never modify stock behaviour unless a rule matches (empty config = stock).
 *   - Only call stock functions with exactly the arguments the stock code uses.
 *   - Own RAM only (0x20020000.., heap limit lowered by the patcher).
 *   - No interrupts are enabled/disabled except for tiny FIFO critical sections.
 */
#include <stdint.h>
#include "fw121.h"
#include "klx.h"

/* ------------------------------------------------------------------ helpers */
#define CALL(type, addr) ((type)(uintptr_t)(addr))

typedef int  (*push_fn)(void *obj, const uint8_t *msg);
typedef struct rd (*read_fn)(void *obj, int maxlen);
typedef int  (*isempty_fn)(void *obj);
typedef void (*demux_fn)(void *self, const uint8_t *pkts, uint32_t len);
typedef int  (*din_send_fn)(void *uart, const uint8_t *buf, uint16_t len);
typedef void (*void_fn)(void);
typedef int  (*fl_bool_fn)(void *drv);
typedef uint32_t (*fl_page_fn)(void *drv, uint32_t addr);
typedef int  (*fl_erase_fn)(void *drv, uint32_t page, uint32_t nb);
typedef int  (*fl_prog_fn)(void *drv, uint32_t type, uint32_t addr, uint64_t data);

static void kmemcpy(void *d, const void *s, uint32_t n)
{ uint8_t *dd = d; const uint8_t *ss = s; while (n--) *dd++ = *ss++; }
static void kmemset(void *d, uint8_t v, uint32_t n)
{ uint8_t *dd = d; while (n--) *dd++ = v; }
static int kmemcmp(const void *a, const void *b, uint32_t n)
{ const uint8_t *x = a, *y = b; while (n--) { if (*x != *y) return 1; x++; y++; } return 0; }

static inline uint32_t irq_save(void)
{ uint32_t p; __asm volatile ("mrs %0, primask\n cpsid i" : "=r"(p) :: "memory"); return p; }
static inline void irq_restore(uint32_t p)
{ __asm volatile ("msr primask, %0" :: "r"(p) : "memory"); }

/* ------------------------------------------------------------------- state */
typedef struct {
    volatile uint16_t head, tail;     /* in packets */
    uint16_t size;                    /* power of two */
    uint32_t *buf;
} fifo_t;

static uint32_t fifo0_buf[KLX_FIFO0_PKTS];
static uint32_t fifo2_buf[KLX_FIFOX_PKTS];
static uint32_t fifo3_buf[KLX_FIFOX_PKTS];
static fifo_t fifos[3];
static uint8_t rd_buf[64];

static klx_cfg_t cfg_a, cfg_b, cfg_stage;
static klx_cfg_t *volatile cfg_active;

static volatile uint8_t pend_apply, pend_save, pend_test, bypass;
static uint8_t test_dst, test_len;
static uint8_t test_bytes[KLX_TPL_MAX];
static uint8_t save_retries;

/* SysEx receive (cable 0) */
static uint8_t rx_buf[KLX_RX_MAX];
static uint16_t rx_len;
static uint8_t rx_state;            /* 0 idle, 1 capturing ours, 2 foreign sysex */

volatile uint32_t klx_stat_matches; /* debug counters (readable via HELLO) */

/* ----------------------------------------------------------- config utils */
static uint16_t cfg_sum(const klx_cfg_t *c)
{
    const uint8_t *p = (const uint8_t *)c;
    uint32_t s = 0;
    for (uint32_t i = 0; i < sizeof(klx_cfg_t); i++)
        if (i != 14 && i != 15) s += p[i];          /* skip hdr.sum */
    return (uint16_t)s;
}

static int cfg_valid(const klx_cfg_t *c)
{
    if (c->hdr.magic != KLX_MAGIC || c->hdr.version != KLX_CFG_VERSION) return 0;
    if (c->hdr.nrules > KLX_MAX_RULES) return 0;
    for (int i = 0; i < c->hdr.nrules; i++)
        if (c->rules[i].len > KLX_TPL_MAX) return 0;
    return cfg_sum(c) == c->hdr.sum;
}

static void cfg_default(klx_cfg_t *c)
{
    kmemset(c, 0, sizeof(*c));
    c->hdr.magic = KLX_MAGIC;
    c->hdr.version = KLX_CFG_VERSION;
    c->hdr.flags = KLX_CFG_ENABLED;
    c->hdr.sum = cfg_sum(c);
}

/* ------------------------------------------------------------- USB FIFOs */
static fifo_t *fifo_for_cable(uint32_t cable)
{
    if (cable == 0) return &fifos[0];
    if (cable == 2) return &fifos[1];
    if (cable == 3) return &fifos[2];
    return 0;
}

static uint32_t fifo_count(const fifo_t *f)
{ return (uint16_t)(f->head - f->tail) & (f->size - 1); }

/* Encode a MIDI byte stream into USB-MIDI 1.0 event packets.
 * f == 0: only count packets. Otherwise write them at f->head onwards
 * (caller guarantees space and publishes head). */
static uint32_t usb_encode(uint32_t cable, const uint8_t *b, uint32_t n, fifo_t *f)
{
    uint32_t np = 0, i = 0, cn = cable << 4;
    uint16_t h = f ? f->head : 0;
#define PK(cin, x, y, z) do { \
        if (f) { f->buf[h] = (cn | (cin)) | ((uint32_t)(x) << 8) | ((uint32_t)(y) << 16) | ((uint32_t)(z) << 24); \
                 h = (h + 1) & (f->size - 1); } \
        np++; } while (0)
    while (i < n) {
        uint8_t s = b[i];
        if (s == 0xF0) {
            uint32_t e = i;
            while (e < n && b[e] != 0xF7) e++;
            if (e >= n) return np;            /* unterminated: drop rest (UI validates) */
            uint32_t len = e - i + 1;          /* includes F0 and F7 */
            const uint8_t *p = b + i;
            while (len > 3) { PK(0x4, p[0], p[1], p[2]); p += 3; len -= 3; }
            if (len == 3) PK(0x7, p[0], p[1], p[2]);
            else if (len == 2) PK(0x6, p[0], p[1], 0);
            else PK(0x5, p[0], 0, 0);
            i = e + 1;
        } else if (s >= 0xF8) {
            PK(0xF, s, 0, 0); i += 1;
        } else if (s >= 0x80 && s < 0xF0) {
            uint32_t two = ((s & 0xE0) == 0xC0);
            uint8_t d1 = (i + 1 < n) ? b[i + 1] : 0;
            uint8_t d2 = (!two && i + 2 < n) ? b[i + 2] : 0;
            PK(s >> 4, s, d1 & 0x7F, d2 & 0x7F);
            i += two ? 2 : 3;
        } else if (s == 0xF1 || s == 0xF3) {
            PK(0x2, s, (i + 1 < n) ? b[i + 1] : 0, 0); i += 2;
        } else if (s == 0xF2) {
            PK(0x3, s, (i + 1 < n) ? b[i + 1] : 0, (i + 2 < n) ? b[i + 2] : 0); i += 3;
        } else if (s == 0xF6) {
            PK(0x5, s, 0, 0); i += 1;
        } else {
            i += 1;                           /* stray data byte / F7 / undefined */
        }
    }
#undef PK
    return np;
}

/* Queue a whole MIDI byte stream atomically (all or nothing). */
static int usb_send(uint32_t cable, const uint8_t *b, uint32_t n)
{
    fifo_t *f = fifo_for_cable(cable);
    if (!f) return 0;
    uint32_t np = usb_encode(cable, b, n, 0);
    if (!np) return 0;
    int ok = 0;
    uint32_t pm = irq_save();
    if (fifo_count(f) + np < f->size) {
        usb_encode(cable, b, n, f);
        f->head = (f->head + np) & (f->size - 1);
        ok = 1;
    }
    irq_restore(pm);
    return ok;
}

static void din_send(const uint8_t *b, uint32_t n)
{
    if (n) CALL(din_send_fn, FW_DIN_SEND)((void *)FW_DIN_OBJ, b, (uint16_t)n);
}

static void emit(uint8_t dst, const uint8_t *b, uint32_t n)
{
    if (!n) return;
    if (dst & KLX_PORT_DIN) din_send(b, n);
    if (dst & KLX_PORT_USB) usb_send(0, b, n);
    if (dst & KLX_PORT_MCU) usb_send(2, b, n);
    if (dst & KLX_PORT_ALV) usb_send(3, b, n);
}

/* ---------------------------------------------------------- rule engine */
static int d_match(uint8_t v, uint8_t mode, uint8_t a, uint8_t b)
{
    switch (mode) {
    case KLX_DM_ANY:   return 1;
    case KLX_DM_NZ:    return v != 0;
    case KLX_DM_ZERO:  return v == 0;
    case KLX_DM_EQ:    return v == a;
    case KLX_DM_RANGE: return v >= a && v <= b;
    default:           return 0;
    }
}

/* returns 1 if the original message must still be sent on this port */
static int process(uint8_t src, const uint8_t *msg)
{
    const klx_cfg_t *c = cfg_active;
    if (bypass || !c || !(c->hdr.flags & KLX_CFG_ENABLED)) return 1;

    uint8_t st = msg[0], d1 = msg[1] & 0x7F, d2 = msg[2] & 0x7F;
    if (st < 0x80) return 1;
    if ((st & 0xE0) == 0xC0) d2 = 0;          /* program change / channel pressure */

    int pass = 1;
    for (uint32_t i = 0; i < c->hdr.nrules; i++) {
        const klx_rule_t *r = &c->rules[i];
        if (!(r->flags & KLX_RF_ENABLED) || !(r->src & src)) continue;
        if ((st & r->stmask) != (r->st & r->stmask)) continue;
        if (!d_match(d1, r->d1mode, r->d1, r->d1hi)) continue;
        if (!d_match(d2, r->d2mode, r->d2a, r->d2b)) continue;

        klx_stat_matches++;
        uint8_t out[KLX_TPL_MAX];
        uint32_t n = r->len;
        for (uint32_t k = 0; k < n; k++) {
            uint8_t t = r->tpl[k];
            switch (t) {
            case KLX_PH_D2:     t = d2; break;
            case KLX_PH_D1:     t = d1; break;
            case KLX_PH_CHAN:   t = st & 0x0F; break;
            case KLX_PH_STATUS: t = st; break;
            default: break;
            }
            out[k] = t;
        }
        emit(r->dst, out, n);
        if (!(r->flags & KLX_RF_PASS)) pass = 0;
        if (r->flags & KLX_RF_FINAL) break;
    }
    return pass;
}

/* ------------------------------------------- hooks installed by the patcher */
static uint8_t src_for_cable(uint32_t cable)
{
    return cable == 0 ? KLX_PORT_USB : cable == 2 ? KLX_PORT_MCU : cable == 3 ? KLX_PORT_ALV : 0;
}

/* router entries 1/3/6: USB streams on cable 0 / 3 / 2 */
int klx_push_usb(void *obj, const uint8_t *msg)
{
    uint8_t src = src_for_cable(((uint8_t *)obj)[FW_STREAM_CABLE_OFS]);
    if (!process(src, msg)) return 1;
    return CALL(push_fn, FW_PUSH_USB_3B)(obj, msg);
}

/* router entry 2: MCU/HUI stream (DAW mode transport, faders, encoders) */
int klx_push_mcu(void *obj, const uint8_t *msg)
{
    if (!process(KLX_PORT_MCU, msg)) return 1;
    return CALL(push_fn, FW_PUSH_MCU_3B)(obj, msg);
}

/* router entry 0: DIN out */
int klx_push_din(void *obj, const uint8_t *msg)
{
    if (!process(KLX_PORT_DIN, msg)) return 1;
    return CALL(push_fn, FW_PUSH_DIN)(obj, msg);
}

static void tick(void);

/* vtable 0x080304E8 slot 2 */
int klx_stream_isempty(void *obj)
{
    uint32_t cable = ((uint8_t *)obj)[FW_STREAM_CABLE_OFS];
    if (cable == 0) tick();
    fifo_t *f = fifo_for_cable(cable);
    if (f && fifo_count(f)) return 0;
    return CALL(isempty_fn, FW_STREAM_ISEMPTY)(obj);
}

/* vtable 0x080304E8 slot 1 */
struct rd klx_stream_read(void *obj, int maxlen)
{
    fifo_t *f = fifo_for_cable(((uint8_t *)obj)[FW_STREAM_CABLE_OFS]);
    if (f) {
        uint32_t cnt = fifo_count(f);
        if (cnt) {
            struct rd r;
            uint32_t n = (maxlen > 0) ? (uint32_t)maxlen / 4 : 0;
            if (n > cnt) n = cnt;
            if (n > sizeof(rd_buf) / 4) n = sizeof(rd_buf) / 4;
            uint16_t t = f->tail;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t v = f->buf[t];
                rd_buf[i * 4 + 0] = (uint8_t)v;
                rd_buf[i * 4 + 1] = (uint8_t)(v >> 8);
                rd_buf[i * 4 + 2] = (uint8_t)(v >> 16);
                rd_buf[i * 4 + 3] = (uint8_t)(v >> 24);
                t = (t + 1) & (f->size - 1);
            }
            f->tail = t;
            r.p = rd_buf;
            r.len = (int16_t)(n * 4);
            return r;
        }
    }
    return CALL(read_fn, FW_STREAM_READ)(obj, maxlen);
}

/* ------------------------------------------------------- SysEx protocol */
static void reply(uint8_t cmd, const uint8_t *data, uint32_t n)
{
    uint8_t b[8 + 2 * 64 + 8];
    uint32_t k = 0;
    b[k++] = 0xF0; b[k++] = KLX_SYSEX_ID; b[k++] = KLX_SYSEX_ID1; b[k++] = KLX_SYSEX_ID2;
    b[k++] = cmd;
    for (uint32_t i = 0; i < n && k < sizeof(b) - 1; i++) b[k++] = data[i] & 0x7F;
    b[k++] = 0xF7;
    usb_send(0, b, k);
}

static void reply_chunk(uint8_t idx)
{
    uint8_t d[2 + 128];
    const uint8_t *src = (const uint8_t *)cfg_active + idx * KLX_CHUNK;
    d[0] = idx; d[1] = 0;
    for (uint32_t i = 0; i < KLX_CHUNK; i++) { d[2 + 2 * i] = src[i] >> 4; d[3 + 2 * i] = src[i] & 0x0F; }
    reply(KLX_R_READ, d, sizeof(d));
}

static void handle_sysex(const uint8_t *m, uint32_t n)
{
    /* m = F0 7D 4B 4C cmd ... F7 */
    if (n < 6) return;
    uint8_t cmd = m[4];
    const uint8_t *p = m + 5;
    uint32_t pn = n - 6;                       /* payload length without F7 */
    uint8_t st;

    switch (cmd) {
    case KLX_C_HELLO: {
        const klx_cfg_t *c = cfg_active;
        uint32_t ms = klx_stat_matches;
        uint8_t d[] = { KLX_VER_MAJOR, KLX_VER_MINOR, KLX_VER_PATCH, KLX_MAX_RULES, KLX_RULE_SIZE,
                        (KLX_CFG_SIZE >> 7) & 0x7F, KLX_CFG_SIZE & 0x7F,
                        c->hdr.flags & 0x7F, c->hdr.nrules, bypass,
                        (ms >> 14) & 0x7F, (ms >> 7) & 0x7F, ms & 0x7F,
                        cfg_valid((const klx_cfg_t *)KLX_CFG_FLASH_ADDR) };
        reply(KLX_R_HELLO, d, sizeof(d));
        break;
    }
    case KLX_C_READ:
        if (pn >= 1 && p[0] < KLX_CHUNKS) reply_chunk(p[0]);
        else { uint8_t d[2] = { pn ? p[0] : 0, KLX_E_ARG }; reply(KLX_R_READ, d, 2); }
        break;
    case KLX_C_WRITE:
        st = KLX_E_ARG;
        if (pn == 1 + 2 * KLX_CHUNK && p[0] < KLX_CHUNKS) {
            uint8_t *dst = (uint8_t *)&cfg_stage + p[0] * KLX_CHUNK;
            for (uint32_t i = 0; i < KLX_CHUNK; i++)
                dst[i] = (uint8_t)(((p[1 + 2 * i] & 0x0F) << 4) | (p[2 + 2 * i] & 0x0F));
            st = KLX_OK;
        }
        { uint8_t d[2] = { pn ? p[0] : 0, st }; reply(KLX_R_WRITE, d, 2); }
        break;
    case KLX_C_APPLY:
        pend_apply = 1;                        /* answered from tick() */
        break;
    case KLX_C_SAVE:
        save_retries = 0;
        pend_save = 1;                         /* answered from tick() */
        break;
    case KLX_C_BYPASS:
        bypass = (pn >= 1 && p[0]) ? 1 : 0;
        { uint8_t d[1] = { bypass }; reply(KLX_R_BYPASS, d, 1); }
        break;
    case KLX_C_TEST:
        /* payload: dst, then template as nibble pairs */
        if (!pend_test && pn >= 1 && ((pn - 1) & 1) == 0 && (pn - 1) / 2 <= KLX_TPL_MAX) {
            test_dst = p[0];
            test_len = (uint8_t)((pn - 1) / 2);
            for (uint32_t i = 0; i < test_len; i++)
                test_bytes[i] = (uint8_t)(((p[1 + 2 * i] & 0x0F) << 4) | (p[2 + 2 * i] & 0x0F));
            pend_test = 1;
        } else {
            uint8_t d[1] = { KLX_E_ARG }; reply(KLX_R_TEST, d, 1);
        }
        break;
    case KLX_C_REVERT:
        kmemcpy(&cfg_stage, cfg_active, sizeof(cfg_stage));
        { uint8_t d[1] = { KLX_OK }; reply(KLX_R_REVERT, d, 1); }
        break;
    default:
        { uint8_t d[1] = { cmd }; reply(KLX_R_ERROR, d, 1); }
        break;
    }
}

static void rx_byte(uint8_t b)
{
    if (b == 0xF0) { rx_len = 0; rx_buf[rx_len++] = b; rx_state = 1; return; }
    if (rx_state != 1) return;
    if (rx_len >= KLX_RX_MAX) { rx_state = 2; return; }
    rx_buf[rx_len++] = b;
    if (rx_len == 4 && !(rx_buf[1] == KLX_SYSEX_ID && rx_buf[2] == KLX_SYSEX_ID1 && rx_buf[3] == KLX_SYSEX_ID2)) {
        rx_state = 2; return;
    }
    if (b == 0xF7) { rx_state = 0; if (rx_len >= 6) handle_sysex(rx_buf, rx_len); }
}

/* Replaces the BL to the stock USB-MIDI receive demux. Our own SysEx packets on
 * cable 0 are consumed here and removed; everything else is passed unchanged. */
void klx_usb_rx(void *self, const uint8_t *pk, uint32_t len)
{
    uint8_t keep[64];
    uint32_t nk = 0;
    static uint8_t ours;                       /* currently inside our SysEx on cable 0 */
    len &= ~3u;
    if (len > sizeof(keep)) {                  /* never happens on FS (64B max); be safe */
        CALL(demux_fn, FW_USB_RX_DEMUX)(self, pk, len);
        return;
    }
    for (uint32_t i = 0; i < len; i += 4) {
        uint8_t h = pk[i], cin = h & 0x0F, cable = h >> 4;
        int drop = 0;
        if (cable == 0 && cin >= 0x4 && cin <= 0x7) {
            uint32_t cnt = cin == 0x4 ? 3 : cin - 0x4;   /* 5:1 6:2 7:3 */
            if (pk[i + 1] == 0xF0)
                ours = (cnt == 3 && pk[i + 2] == KLX_SYSEX_ID && pk[i + 3] == KLX_SYSEX_ID1);
            if (ours) {
                for (uint32_t k = 0; k < cnt; k++) rx_byte(pk[i + 1 + k]);
                drop = 1;
                if (cin != 0x4) ours = 0;
            }
        }
        if (!drop) { kmemcpy(keep + nk, pk + i, 4); nk += 4; }
    }
    if (nk) CALL(demux_fn, FW_USB_RX_DEMUX)(self, keep, nk);
}

/* ------------------------------------------------------------ flash save */
static int flash_save(const klx_cfg_t *c)
{
    void *drv = (void *)FW_FLASH_DRV;
    /* If the flash is already unlocked, stock code is in the middle of its own
     * flash operation (we may have preempted it) - try again later. */
    if (!(*(volatile uint32_t *)STM32_FLASH_CR & STM32_FLASH_CR_LOCK)) return KLX_E_BUSY;
    if (!kmemcmp((const void *)KLX_CFG_FLASH_ADDR, c, sizeof(*c))) return KLX_OK;

    uint32_t page = CALL(fl_page_fn, FW_FLASH_GETPAGE)(drv, KLX_CFG_FLASH_ADDR);
    if (!CALL(fl_bool_fn, FW_FLASH_UNLOCK)(drv)) return KLX_E_FLASH;
    int ok = CALL(fl_erase_fn, FW_FLASH_ERASE)(drv, page, 1);
    const uint32_t *w = (const uint32_t *)c;
    for (uint32_t i = 0; ok && i < sizeof(*c) / 8; i++) {
        uint32_t lo = w[2 * i], hi = w[2 * i + 1];
        if (lo == 0xFFFFFFFFu && hi == 0xFFFFFFFFu) continue;
        ok = CALL(fl_prog_fn, FW_FLASH_PROGRAM)(drv, 1 /* DOUBLEWORD */, KLX_CFG_FLASH_ADDR + i * 8,
                                                ((uint64_t)hi << 32) | lo);
    }
    CALL(fl_bool_fn, FW_FLASH_LOCK)(drv);
    if (!ok) return KLX_E_FLASH;
    return kmemcmp((const void *)KLX_CFG_FLASH_ADDR, c, sizeof(*c)) ? KLX_E_FLASH : KLX_OK;
}

/* Runs from the periodic USB flush (timer interrupt context of stock fw). */
static void tick(void)
{
    if (pend_apply) {
        uint8_t st = KLX_E_CFG;
        if (cfg_valid(&cfg_stage)) {
            klx_cfg_t *dst = (cfg_active == &cfg_a) ? &cfg_b : &cfg_a;
            kmemcpy(dst, &cfg_stage, sizeof(*dst));
            cfg_active = dst;
            st = KLX_OK;
        }
        pend_apply = 0;
        { uint8_t d[1] = { st }; reply(KLX_R_APPLY, d, 1); }
    }
    if (pend_save) {
        uint8_t st = flash_save(cfg_active);
        if (st == KLX_E_BUSY && ++save_retries < 200) return;   /* retry next tick */
        pend_save = 0;
        { uint8_t d[1] = { st }; reply(KLX_R_SAVE, d, 1); }
    }
    if (pend_test) {
        emit(test_dst, test_bytes, test_len);
        pend_test = 0;
        { uint8_t d[1] = { KLX_OK }; reply(KLX_R_TEST, d, 1); }
    }
}

/* ----------------------------------------------------------------- init */
extern uint32_t __klx_bss_start, __klx_bss_end;

/* Replaces Reset_Handler's BL to __libc_init_array (runs before main). */
void klx_init(void)
{
    for (uint32_t *p = &__klx_bss_start; p < &__klx_bss_end; p++) *p = 0;
    fifos[0].buf = fifo0_buf; fifos[0].size = KLX_FIFO0_PKTS;
    fifos[1].buf = fifo2_buf; fifos[1].size = KLX_FIFOX_PKTS;
    fifos[2].buf = fifo3_buf; fifos[2].size = KLX_FIFOX_PKTS;

    const klx_cfg_t *fl = (const klx_cfg_t *)KLX_CFG_FLASH_ADDR;
    if (cfg_valid(fl)) kmemcpy(&cfg_a, fl, sizeof(cfg_a));
    else cfg_default(&cfg_a);
    kmemcpy(&cfg_stage, &cfg_a, sizeof(cfg_stage));
    cfg_active = &cfg_a;

    CALL(void_fn, FW_LIBC_INIT_ARRAY)();
}
