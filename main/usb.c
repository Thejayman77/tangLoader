/* USB host, MCU side (docs/USB.md). The fabric block (fabric/usb/tl_usb.v)
 * runs SOF/keep-alive, single transactions and, once configured, polls up to
 * four interrupt endpoints and maps reports to two player pad words by itself.
 * This file does the rest, through the shell's core register port:
 *   root attach -> speed -> bus reset -> enumeration (control transfers built
 *   from SETUP/IN/OUT transactions, USB three-strikes retry).
 *   A hub on the root port: power its ports, check port status twice a second,
 *   reset and enumerate full-speed devices that appear (low-speed devices behind
 *   the hub need PRE packets: not supported yet), forget devices that go.
 *   Each device: every HID interface is judged on its own (boot keyboard,
 *   gamepad by report descriptor, XInput); mice and vendor interfaces are
 *   skipped. Each chosen interface gets a poll slot with its own map.
 * usb_service() is called inside an ops session (menu task poll).
 */
#include "usb.h"
#include "usbclass.h"
#include "padaxis.h"
#include "padlayout.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "shell.h"

/* tl_usb registers */
#define R_STATUS 0x000
#define R_CTRL 0x002
#define R_RESULT 0x003
#define R_RXLEN 0x004
#define R_FEAT 0x00D /* features: [0] mapper mode 7 (whole-byte hats), [1] engine watchdog */
#define R_WD 0x00E   /* engine watchdog resets (saturating) */
#define R_DEV 0x005
#define R_XFER 0x008
#define R_PAD1 0x020
#define R_TXBUF 0x040
#define R_RXBUF 0x080
#define SLOT(n) (0x400 + (n) * 0x100)
#define S_CFG 0x00
#define S_DEV 0x01
#define S_TOG 0x04
#define S_RID 0x05
#define S_CNT 0x06
#define S_ERR 0x07 /* write: clear */
#define S_CODE 0x08
#define S_LERR 0x0B /* the last error's code (feature bit 2) */
#define S_LEN 0x09
#define S_REMAP 0x0A
#define S_AXES 0x10 /* analog stick entries, LX LY RX RY (feature bit 4; docs/USB.md "Analog sticks") */
#define S_MAP 0x40
#define S_REP 0x80

#define CTRL_RESET 1
#define CTRL_SOF 2
#define CTRL_LS 4
#define CTRL_POLL 8

enum { X_SETUP = 0, X_OUT = 1, X_IN = 2 };
enum { RC_NONE, RC_OK, RC_NAK, RC_STALL, RC_TIMEOUT, RC_CRC, RC_PID };
static const char *rc_name[] = {"none", "ok", "NAK", "STALL", "timeout", "CRC error", "bad PID"};

#define MAX_DEV 8
#define MAX_PORTS 8
typedef struct {
    bool used, hub;
    uint8_t addr, port, nports, mps0;
    uint16_t vid, pid;
    char what[40];
    char name[32]; /* product string, or "" */
    uint8_t adv;   /* role bits its interfaces advertise (usb_role_bit): 1 pad, 2 keyboard, 4 mouse */
    bool reseat;   /* set up again at its port's next scan; keeps its address until that port reset */
} udev_t;

/* Every input field of a slot's report (bit offsets from the report start,
 * report ID byte included): pad set-up learns from these (usb_learn). */
#define MAX_FIELDS 48
enum { AX_NONE, AX_LX, AX_LY, AX_RX, AX_RY, AX_RRX, AX_RRY, AX_TRIGL, AX_TRIGR };
typedef struct {
    uint16_t off;
    uint8_t size, hat;
    uint8_t ax; /* AX_*: what the field is, for names on the screen */
    int32_t lmin, lmax;
} rfield_t;
typedef struct {
    rfield_t f[MAX_FIELDS];
    int nf;
    uint8_t iface, player;
    uint8_t ivl;          /* poll interval, ms (frames) */
    bool custom;          /* a stored pad set-up is in use */
    uint8_t layout;       /* PADLAYOUT_AUTO, _DEFAULT or _CORE (padlayout.h) */
    int16_t core;         /* the shell core id it was set up under, -1 unknown */
    uint8_t automap[64];  /* the map built from the descriptor */
    uint8_t rid;          /* report ID filter */
    uint8_t ax[8];        /* analog stick entries LX LY RX RY, as written */
} slotx_t;
static slotx_t s_sx[4];
static rfield_t s_tf[MAX_FIELDS]; /* fields of the interface being set up */
static int s_tnf;
static bool s_tyup;               /* the interface being set up has Y growing upward (XInput) */
static int s_tiface;

static usb_info_t s;
static udev_t s_dev[MAX_DEV];
static int s_slot_dev[4] = {-1, -1, -1, -1}; /* device index per poll slot */
static uint8_t s_slot_kind[4];               /* 1 gamepad, 2 keyboard, 4 mouse (usbclass.h) */
static uint8_t s_map[64];
static uint16_t g_vid, g_pid;                /* device being set up (quirks) */
static int64_t s_attach_t, s_hub_t;
static uint8_t s_port_tries[MAX_PORTS + 1];   /* set-up failures in a row (retried with back-off) */
static bool s_port_unsup[MAX_PORTS + 1];      /* device the hub path can't run (low speed): until unplugged */
static bool s_hub_isolation_failed;          /* stop enumeration until a root reset if port isolation fails */
static int s_hub_fails;                       /* hub status reads failed in a row */
static uint8_t s_bad_secs[4];                 /* seconds in a row with many poll errors, per slot */
static uint8_t s_wd_seen;                     /* engine watchdog count last seen */
static int64_t s_port_retry[MAX_PORTS + 1];
static uint8_t s_cur_addr, s_cur_mps0;

/* Inputs that are connected but got no poll slot (usb_issues, docs/USB.md "Not in use"). */
#define MAX_ISS 8
typedef struct {
    bool used;
    int8_t devi;
    uint8_t kind, reason; /* USB_KIND_*, USB_ISS_FULL or USB_ISS_YIELDED */
} iss_t;
static iss_t s_iss[MAX_ISS];

static bool s_dpad_done;       /* DOSPGA's game pad block set up for this core (below) */
static bool s_dpad_on;         /* this core has the block: watch its diagnostics */
static void dpad_program(void);
static void dpad_watch(void);
static void dpad_remember_slot(int slot);

static void hexdump(const char *what, const uint8_t *d, int n)
{
    printf("usb: %s, %d bytes:", what, n);
    for (int i = 0; i < n; i++) printf("%s%02X", i % 32 ? " " : "\n  ", d[i]);
    printf("\n");
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char line[160];
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("usb: %s\n", line);
    size_t L = strlen(s.log);
    if (L + strlen(line) + 2 >= sizeof s.log) { /* keep the newest lines */
        size_t cut = L / 2;
        memmove(s.log, s.log + cut, L - cut + 1);
        L = strlen(s.log);
    }
    snprintf(s.log + L, sizeof s.log - L, "%s\n", line);
}

static bool any_slot(void)
{
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] >= 0) return true;
    return false;
}

static uint8_t ctrl_bits(bool reset)
{
    return (reset ? CTRL_RESET : 0) | (s.speed != USB_SPEED_NONE ? CTRL_SOF : 0) |
           (s.speed == USB_SPEED_LOW ? CTRL_LS : 0) | (any_slot() ? CTRL_POLL : 0);
}

/* One transaction to s_cur_addr. Retries NAK until 'ms' runs out, and a
 * timeout/CRC error up to twice (USB three strikes). Returns the result code. */
#include "tx.inc"
static bool verify71;
unsigned usb53_naks;
static int transfer52(bool bulk, int kind, bool tog, int ep, const uint8_t *out, int outlen, uint8_t *in, int *inlen, int ms)
{
    if (out && outlen && !fill55(kind,out,outlen)) return -1;
    uint8_t hdr[3] = {s_cur_addr, (uint8_t)ep, (uint8_t)outlen};
    if (!shell_creg_write(R_DEV, hdr, 3)) return -1;
    if(verify71 && out && outlen){
        uint8_t check[64];
        if(outlen>64 || !shell_creg_block_read(R_TXBUF,check,outlen) ||
            memcmp(check,out,outlen))return -1;
    }
    int64_t t0 = esp_timer_get_time();
    int strikes = 0;
    for (;;) {
        if (!shell_creg_w8(R_XFER, (tog ? 0x80 : 0) | kind)) return -1;
        int r;
        int64_t tw = esp_timer_get_time();
        do r = shell_creg_r8(R_RESULT);
        while (r >= 0 && !(r & 0x80) && esp_timer_get_time() - tw < 50000);
        if (r < 0) return -1;
        if (!(r & 0x80)) { /* never finished: don't hang here holding the JTAG lock */
            logf_("dev %d: transaction did not finish (result 0x%02X)", s_cur_addr, r);
            return -1;
        }
        r &= 0xF;
        if (r == RC_NAK && esp_timer_get_time() - t0 < ms * 1000LL) { usb53_naks++;continue; }
        if ((r == RC_TIMEOUT || r == RC_CRC) && strikes < 2) {
            strikes++;
            s.retries++;
            continue;
        }
        if (r == RC_OK && kind == X_IN && in && inlen) {
            int n = shell_creg_r8(R_RXLEN);
            if (n < 0 || n > 64) return -1;
            *inlen = n;
            if (n && !(bulk ? shell_creg_block_read(R_RXBUF, in, n) : shell_creg_read(R_RXBUF, in, n))) return -1;
        }
        return r;
    }
}

/* Control transfer to s_cur_addr. Returns the IN length (>= 0) or -1. */
static int xact(int kind, bool tog, int ep, const uint8_t *out, int outlen, uint8_t *in, int *inlen, int ms)
{
    int r=transfer52(false,kind,tog,ep,out,outlen,in,inlen,ms);
    if(r!=RC_OK && outlen)valid55=false;
    return r;
}
static int control(uint8_t rt, uint8_t req, uint16_t val, uint16_t idx, uint16_t len, uint8_t *data)
{
    uint8_t setup[8] = {rt, req, val, val >> 8, idx, idx >> 8, len, len >> 8};
    int r = xact(X_SETUP, 0, 0, setup, 8, NULL, NULL, 500);
    if (r != RC_OK) {
        logf_("dev %d SETUP %02X %02X: %s", s_cur_addr, rt, req, r < 0 ? "link error" : rc_name[r]);
        return -1;
    }
    int got = 0;
    bool tog = 1;
    if (rt & 0x80) {
        while (got < len) {
            uint8_t buf[64];
            int n = 0;
            r = xact(X_IN, tog, 0, NULL, 0, buf, &n, 500);
            if (r != RC_OK) {
                logf_("dev %d IN data %02X %02X: %s", s_cur_addr, rt, req, r < 0 ? "link error" : rc_name[r]);
                return -1;
            }
            if (n > len - got) n = len - got;
            memcpy(data + got, buf, n);
            got += n;
            tog = !tog;
            if (n < s_cur_mps0) break;
        }
        r = xact(X_OUT, 1, 0, NULL, 0, NULL, NULL, 500); /* status: ZLP OUT DATA1 */
    } else {
        r = xact(X_IN, 1, 0, NULL, 0, NULL, NULL, 500); /* status: ZLP IN DATA1 */
    }
    if (r != RC_OK) {
        logf_("dev %d status %02X %02X: %s", s_cur_addr, rt, req, r < 0 ? "link error" : rc_name[r]);
        return -1;
    }
    return got;
}

/* ------------------------------------------------------------------ HID report descriptor */
typedef struct {
    int off, size; /* bits from report start (after the report ID byte) */
    int lmin, lmax;
    bool found;
} field_t;
typedef struct {
    int rid;
    field_t x, y, hat;
    int button_count;
    field_t btn[16]; /* buttons 1..16 */
    int nbtn;
    bool keyboard;
} hidmap_t;

/* A composite receiver may send several report IDs on one endpoint.
 * Keep offsets, button counts and learned fields on the same report. */
static void hid_pass(const uint8_t *d, int n, hidmap_t *m, bool scan)
{
    uint8_t first[256] = {0};
    bool chosen = false;
    int upage = 0, rsize = 0, rcount = 0, rid = 0, lmin = 0, lmax = 0, umin = 0;
    int usages[16], nus = 0;
    int bitpos[256] = {0}; /* per report ID */
    for (int i = 0; i < n;) {
        uint8_t b = d[i];
        if (b == 0xFE) { /* long item */
            i += 3 + (i + 1 < n ? d[i + 1] : 0);
            continue;
        }
        int sz = (b & 3) == 3 ? 4 : (b & 3), type = (b >> 2) & 3, tag = b >> 4;
        uint32_t u = 0;
        for (int k = 0; k < sz && i + 1 + k < n; k++) u |= (uint32_t)d[i + 1 + k] << (8 * k);
        int32_t sv = sz == 1 ? (int8_t)u : sz == 2 ? (int16_t)u : (int32_t)u;
        i += 1 + sz;
        if (type == 1) { /* global */
            switch (tag) {
            case 0: upage = u; break;
            case 1: lmin = sv; break;
            case 2: lmax = (lmin >= 0 && sz < 4) ? (int)u : sv; break;
            case 7: if (u > 512) return; rsize = u; break;
            case 8: rid = u & 0xFF; break;
            case 9: if (u > 512) return; rcount = u; break;
            }
        } else if (type == 2) { /* local */
            if (tag == 0 && nus < 16) usages[nus++] = (sz == 4 ? (int)(u & 0xFFFF) : (int)u) | ((sz == 4 ? (u >> 16) : upage) << 16);
            if (tag == 1) umin = u;
        } else if (type == 0) { /* main */
            if (tag == 8) { /* Input */
                bool constant = u & 1, variable = u & 2;
                int base = bitpos[rid];
                if (!constant && (scan || rid == m->rid)) {
                    if (upage == 0x07 && !variable) m->keyboard = true;
                    for (int k = 0; k < rcount; k++) {
                        int usage, page = upage;
                        if (k < nus) usage = usages[k] & 0xFFFF, page = usages[k] >> 16;
                        else if (nus) usage = usages[nus - 1] & 0xFFFF, page = usages[nus - 1] >> 16;
                        else usage = umin + k;
                        if (!variable) continue;
                        int off = base + k * rsize;
                        if (rsize < 1 || rsize > 32 || off + rsize > 63 * 8) continue;
                        bool button = page == 9 && usage >= 1 && usage <= 16;
                        bool hat = page == 1 && usage == 0x39;
                        if (scan) {
                            if (button && !first[rid]) first[rid] = usage;
                            if (hat || (button && first[rid] != usage)) {
                                m->rid = rid;
                                chosen = true;
                                break;
                            }
                            continue;
                        }
                        field_t f = {off, rsize, lmin, lmax, true};
                        if (s_tnf < MAX_FIELDS) {
                            int ax = page == 0x01 ? (usage == 0x30 ? AX_LX : usage == 0x31 ? AX_LY : usage == 0x32 ? AX_RX
                                                     : usage == 0x35 ? AX_RY : usage == 0x33 ? AX_RRX : usage == 0x34 ? AX_RRY : 0)
                                     : page == 0x02 && usage == 0xC5 ? AX_TRIGL : page == 0x02 && usage == 0xC4 ? AX_TRIGR : 0; /* brake, accelerator */
                            s_tf[s_tnf++] = (rfield_t){(uint16_t)(off + (rid ? 8 : 0)),
                                (uint8_t)rsize, hat, (uint8_t)ax, lmin, lmax};
                        }
                        if (button && !m->btn[usage-1].found) {
                            m->btn[usage-1] = f;
                            m->button_count++;
                            if (usage > m->nbtn) m->nbtn = usage;
                        }
                        /* Last X wins for DragonRise pads with repeated X fields. */
                        if (page == 1 && usage == 0x30) m->x = f;
                        if (page == 1 && usage == 0x31) m->y = f;
                        if (hat && !m->hat.found) m->hat = f;
                    }
                }
                if (chosen) return;
                if (bitpos[rid] < 512) bitpos[rid] += rsize * rcount;
            }
            nus = 0;
            umin = 0;
        }
    }
}

static void parse_hid(const uint8_t *d, int n, hidmap_t *m)
{
    memset(m, 0, sizeof *m);
    s_tnf = 0;
    hid_pass(d, n, m, true);
    hid_pass(d, n, m, false);
}

/* ------------------------------------------------------------------ mapping */
static void map_set(int bit, int byte, int mode, int p2, int p3)
{
    if (byte < 0 || byte > 63) return;
    uint8_t *e = s_map + bit * 4;
    e[0] = 0x80 | byte;
    e[1] = mode;
    e[2] = p2;
    e[3] = p3;
}

/* Whole-byte hats (SHIELD: 0-7, null 0x80): mode 7, byte < 8 and bit 'byte' of
 * extra. The three positions around 'v' (v - 1, v, v + 1): a diagonal holds
 * both of its directions. */
static uint8_t hat8_mask(int v) { return (uint8_t)(1 << ((v + 7) % 8) | 1 << v | 1 << ((v + 1) % 8)); }

/* The position a mode-7 mask is centred on (or its one bit), -1 if none. */
static int hat8_centre(uint8_t m)
{
    for (int k = 0; k < 8; k++)
        if (m == hat8_mask(k)) return k;
    for (int k = 0; k < 8; k++)
        if (m == 1 << k) return k;
    return -1;
}

/* Write a slot's map. USB blocks built before mode 7 (register 0x00D reads 0)
 * get each mode-7 entry in the old exact-value form: no diagonals, as before. */
static bool map_write(int slot, const uint8_t *map64)
{
    uint8_t m[64];
    memcpy(m, map64, 64);
    int feat = shell_creg_r8(R_FEAT);
    if (feat < 0 || !(feat & 1))
        for (int i = 0; i < 16; i++) {
            uint8_t *e = m + i * 4;
            if (!(e[0] & 0x80) || (e[1] & 0xF) != 7) continue;
            int v = hat8_centre(e[3]);
            if (v < 0) e[0] = e[1] = e[2] = e[3] = 0;
            else if (v == 0) e[1] = (e[1] & 0x80) | 1, e[2] = 1, e[3] = 0;
            else e[1] = (e[1] & 0x80) | 6, e[2] = (uint8_t)v, e[3] = 1;
        }
    return shell_creg_write(SLOT(slot) + S_MAP, m, 64) && shell_creg_w8(SLOT(slot) + S_REMAP, 1);
}

static void map_field_button(int bit, const field_t *f, int skip)
{
    if (!f->found) return;
    int b = f->off + skip;
    map_set(bit, b / 8, 0, b % 8, 0);
}

/* Axis -> two directions, using the byte holding the field's top bits. */
static void map_axis(int lo_bit, int hi_bit, const field_t *f, int skip)
{
    if (!f->found || f->size < 2) return;
    int top = f->off + skip + f->size - 1, byte = top / 8;
    if (f->lmin < 0) { /* signed: centre 0 */
        map_set(lo_bit, byte, 4, (uint8_t)(int8_t)-48, 0);
        map_set(hi_bit, byte, 5, 48, 0);
    } else if (f->size >= 8) {
        map_set(lo_bit, byte, 1, 0x40, 0);
        map_set(hi_bit, byte, 2, 0xC0, 0);
    } else { /* small unsigned field inside one byte: compare the scaled byte value */
        int shift = (f->off + skip) % 8, range = f->lmax - f->lmin + 1;
        map_set(lo_bit, byte, 1, ((f->lmin + range / 4) << shift) & 0xFF, 0);
        map_set(hi_bit, byte, 2, ((f->lmax - range / 4) << shift) & 0xFF, 0);
    }
}

/* VID:PID button orders (pad bit for HID buttons 1..12; -1 = unused) */
typedef struct {
    uint16_t vid, pid;
    const char *name;
    int8_t order[12];
} quirk_t;
static const quirk_t quirks[] = {
    /* DragonRise-style SNES USB pads: 1 X, 2 A, 3 B, 4 Y, 5 L, 6 R, 9 Select, 10 Start */
    {0x0079, 0x0011, "SNES-style USB pad", {USB_PAD_X, USB_PAD_A, USB_PAD_B, USB_PAD_Y, USB_PAD_L, USB_PAD_R, -1, -1,
                                             USB_PAD_SELECT, USB_PAD_START, -1, -1}},
    {0x081F, 0xE401, "SNES-style USB pad", {USB_PAD_X, USB_PAD_A, USB_PAD_B, USB_PAD_Y, USB_PAD_L, USB_PAD_R, -1, -1,
                                             USB_PAD_SELECT, USB_PAD_START, -1, -1}},
    /* The tested Pi Zero USB gadget with an 8BitDo N30 2.4G pad: 8 buttons, D-pad on X/Y
     * (recorded 2026-11-23: 1 A, 2 B, 3 Select, 4 Start) */
    {0x2341, 0x804D, "Pi Zero + 8BitDo N30", {USB_PAD_A, USB_PAD_B, USB_PAD_SELECT, USB_PAD_START, USB_PAD_X, USB_PAD_Y,
                                              USB_PAD_L, USB_PAD_R, -1, -1, -1, -1}},
};
static const int8_t default_order[12] = {USB_PAD_A,  USB_PAD_B,  USB_PAD_X,      USB_PAD_Y,     USB_PAD_L,    USB_PAD_R,
                                         USB_PAD_L2, USB_PAD_R2, USB_PAD_SELECT, USB_PAD_START, USB_PAD_HOME, -1};

static void build_hid_map(const hidmap_t *m)
{
    s_tyup = false;
    memset(s_map, 0, sizeof s_map);
    int skip = m->rid ? 8 : 0; /* the report ID byte comes first */
    const int8_t *order = default_order;
    for (size_t q = 0; q < sizeof quirks / sizeof quirks[0]; q++)
        if (quirks[q].vid == g_vid && quirks[q].pid == g_pid) {
            order = quirks[q].order;
            logf_("quirk: %s", quirks[q].name);
        }
    if (m->hat.found && m->hat.size == 8 && (m->hat.off + skip) % 8 == 0 && m->hat.lmin == 0) {
        /* whole-byte hat (SHIELD: 0-7, null 0x80): mode 7 */
        int byte = (m->hat.off + skip) / 8;
        map_set(USB_PAD_UP, byte, 7, 0, hat8_mask(0));
        map_set(USB_PAD_RIGHT, byte, 7, 0, hat8_mask(2));
        map_set(USB_PAD_DOWN, byte, 7, 0, hat8_mask(4));
        map_set(USB_PAD_LEFT, byte, 7, 0, hat8_mask(6));
    } else if (m->hat.found && m->hat.size <= 4) { /* nibble hats: mode 3 (other hats: the stick) */
        int b = m->hat.off + skip, base = m->hat.lmin == 1 ? 1 : 0;
        /* positions 0 N, 1 NE, 2 E, 3 SE, 4 S, 5 SW, 6 W, 7 NW (+1 for 1-based hats; NW then unreachable) */
        static const uint8_t up = 0x83, right = 0x0E, down = 0x38, left = 0xE0;
        map_set(USB_PAD_UP, b / 8, 3, b % 8, base ? (up << 1) & 0xFF : up);
        map_set(USB_PAD_RIGHT, b / 8, 3, b % 8, base ? right << 1 : right);
        map_set(USB_PAD_DOWN, b / 8, 3, b % 8, base ? down << 1 : down);
        map_set(USB_PAD_LEFT, b / 8, 3, b % 8, base ? (left << 1) & 0xFF : left);
    } else {
        map_axis(USB_PAD_LEFT, USB_PAD_RIGHT, &m->x, skip);
        map_axis(USB_PAD_UP, USB_PAD_DOWN, &m->y, skip);
    }
    for (int i = 0; i < 12 && i < m->nbtn; i++)
        if (order[i] >= 0) map_field_button(order[i], &m->btn[i], skip);
}

static void build_keyboard_map(void)
{
    s_tnf = 0; /* keyboards keep their fixed keys */
    s_tyup = false;
    /* boot keyboard report: [0] modifiers, [1] reserved, [2..7] keycodes */
    memset(s_map, 0, sizeof s_map);
    struct { int bit, key; } k[] = {
        {USB_PAD_UP, 0x52},  {USB_PAD_DOWN, 0x51},   {USB_PAD_LEFT, 0x50},  {USB_PAD_RIGHT, 0x4F},
        {USB_PAD_A, 0x28},   {USB_PAD_B, 0x29},      {USB_PAD_X, 0x1B},     {USB_PAD_Y, 0x1D},
        {USB_PAD_START, 0x2C}, {USB_PAD_SELECT, 0x2B}, {USB_PAD_L, 0x14},   {USB_PAD_R, 0x08},
        {USB_PAD_HOME, 0x4A},  {USB_PAD_SPARE, 0x45},
    }; /* arrows, Enter A, Esc B, X X, Z Y, Space Start, Tab Select, Q L, E R, Home, F12 (menu) */
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) map_set(k[i].bit, 2, 6, k[i].key, 6);
}

/* a boot mouse: left button A, right button B (byte 0 bits 0 and 1); its X goes to the core through the
 * fabric's counter (docs/MOUSE.md), not through the map */
static void build_mouse_map(void)
{
    s_tnf = 0;
    s_tyup = false;
    memset(s_map, 0, sizeof s_map);
    map_set(USB_PAD_A, 0, 0, 0, 0);
    map_set(USB_PAD_B, 0, 0, 1, 0);
}

static void build_xinput_map(void)
{
    s_tyup = true;
    /* Xbox 360 wired: [2] dpad U D L R, Start, Back, LS, RS; [3] LB RB Guide - A B X Y */
    memset(s_map, 0, sizeof s_map);
    struct { int bit, byte, b; } k[] = {
        {USB_PAD_UP, 2, 0}, {USB_PAD_DOWN, 2, 1}, {USB_PAD_LEFT, 2, 2}, {USB_PAD_RIGHT, 2, 3},
        {USB_PAD_START, 2, 4}, {USB_PAD_SELECT, 2, 5}, {USB_PAD_L, 3, 0}, {USB_PAD_R, 3, 1},
        {USB_PAD_HOME, 3, 2}, {USB_PAD_A, 3, 4}, {USB_PAD_B, 3, 5}, {USB_PAD_X, 3, 6}, {USB_PAD_Y, 3, 7},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) map_set(k[i].bit, k[i].byte, 0, k[i].b, 0);
    /* triggers: bytes 4 and 5, 0..255 */
    map_set(USB_PAD_L2, 4, 2, 0x80, 0);
    map_set(USB_PAD_R2, 5, 2, 0x80, 0);
    s_tnf = 0;
    for (int b = 16; b < 32; b++) s_tf[s_tnf++] = (rfield_t){(uint16_t)b, 1, 0, 0, 0, 1};
    for (int b = 4; b < 6; b++) s_tf[s_tnf++] = (rfield_t){(uint16_t)(b * 8), 8, 0, (uint8_t)(b == 4 ? AX_TRIGL : AX_TRIGR), 0, 255};
    static const uint8_t xa[4] = {AX_LX, AX_LY, AX_RX, AX_RY};
    for (int b = 6; b < 14; b += 2) s_tf[s_tnf++] = (rfield_t){(uint16_t)(b * 8), 16, 0, xa[(b - 6) / 2], -32768, 32767};
}

/* ------------------------------------------------------------------ slots */
static int free_slot(void)
{
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] < 0) return i;
    return -1;
}

/* Program a poll slot with s_map and start it. */
static void key_player(char *k, uint16_t vid, uint16_t pid) { snprintf(k, 16, "p%04X%04X", vid, pid); }

static int nvs_get_player(uint16_t vid, uint16_t pid)
{
    nvs_handle_t h;
    char k[16];
    uint8_t v;
    key_player(k, vid, pid);
    if (nvs_open("tl", NVS_READONLY, &h) != ESP_OK) return -1;
    int r = nvs_get_u8(h, k, &v) == ESP_OK ? (v & 1) : -1;
    nvs_close(h);
    return r;
}

uint8_t usb_get_roles(uint16_t vid, uint16_t pid)
{
    nvs_handle_t h;
    char key[16];
    uint8_t roles = 7;
    snprintf(key, sizeof key, "r%04X%04X", vid, pid);
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &roles) != ESP_OK || roles > 7) roles = 7;
        nvs_close(h);
    }
    return roles;
}

bool usb_set_roles(uint16_t vid, uint16_t pid, uint8_t roles)
{
    if (roles > 7) return false;
    nvs_handle_t h;
    char key[16];
    snprintf(key, sizeof key, "r%04X%04X", vid, pid);
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_u8(h, key, roles);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

/* Which player a new interface plays as. A stored choice for the model wins,
 * unless another device of the same model already has it (identical pads:
 * plug order). Otherwise keyboards play 1, pads take the player with fewer pads. */
static int choose_player(int devi, int kind)
{
    const udev_t *u = &s_dev[devi];
    int want = nvs_get_player(u->vid, u->pid), pads[2] = {0, 0}, mice[2] = {0, 0};
    bool taken = false;
    for (int i = 0; i < 4; i++) {
        if (s_slot_dev[i] < 0) continue;
        const udev_t *o = &s_dev[s_slot_dev[i]];
        if (s_slot_kind[i] == 1) pads[s_sx[i].player & 1]++;
        if (s_slot_kind[i] == USB_KIND_MOUSE) mice[s_sx[i].player & 1]++;
        if (want >= 0 && s_slot_dev[i] != devi && o->vid == u->vid && o->pid == u->pid && s_sx[i].player == want)
            taken = true;
    }
    if (want >= 0) return taken ? !want : want;
    if (kind == USB_KIND_MOUSE) return mice[1] < mice[0] ? 1 : 0; /* mice as pads: the first to player 1 */
    if (kind != 1) return 0;
    return pads[1] < pads[0] ? 1 : 0;
}

/* Stored set-ups from before mode 7 matched a whole-byte hat's exact value
 * (mode 1 "< 1" for position 0, mode 6 with a 1-byte span for 1-7): turn them
 * into mode 7 so the diagonals count. */
static void map_migrate(const slotx_t *x, uint8_t *map64)
{
    for (int i = 0; i < 16; i++) {
        uint8_t *e = map64 + i * 4;
        if (!(e[0] & 0x80)) continue;
        int byte = e[0] & 0x3F, mode = e[1] & 0xF, v = -1;
        bool hat8 = false;
        for (int k = 0; k < x->nf; k++)
            if (x->f[k].hat && x->f[k].size == 8 && x->f[k].off == byte * 8) hat8 = true;
        if (!hat8) continue;
        if (mode == 1 && e[2] == 1) v = 0;
        else if (mode == 6 && e[3] == 1 && e[2] < 8) v = e[2];
        if (v < 0) continue;
        e[1] = (e[1] & 0x80) | 7, e[2] = 0, e[3] = hat8_mask(v);
    }
}

static bool slot_start(int slot, int devi, int kind, int ep, int ivl, int rid)
{
    int player = choose_player(devi, kind);
    slotx_t *x = &s_sx[slot];
    memcpy(x->automap, s_map, 64);
    x->iface = s_tiface;
    x->player = player;
    x->nf = s_tnf;
    memcpy(x->f, s_tf, sizeof(rfield_t) * s_tnf);
    /* the running core's own layout, else the default, else the descriptor's (padlayout.h) */
    uint32_t st = 0;
    x->core = shell_cmd(SH_STATUS, 0, &st) ? (int16_t)((st >> 24) & 0xFF) : -1;
    x->layout = kind == 1 ? (uint8_t)padlayout_load(s_dev[devi].vid, s_dev[devi].pid, s_tiface, x->core, s_map) : PADLAYOUT_AUTO;
    x->custom = x->layout != PADLAYOUT_AUTO;
    if (x->custom) {
        if (x->layout == PADLAYOUT_CORE) logf_("using this core's pad set-up (core 0x%02X)", x->core & 0xFF);
        else logf_("using the stored pad set-up");
        map_migrate(x, s_map);
    }
    uint8_t cfg[5] = {s_dev[devi].addr, (uint8_t)ep, (uint8_t)(ivl > 255 ? 255 : ivl < 1 ? 1 : ivl), 0, (uint8_t)rid};
    x->ivl = cfg[2];
    x->rid = (uint8_t)rid;
    memset(x->ax, 0, sizeof x->ax);
    if (!shell_creg_w8(SLOT(slot) + S_CFG, 0) || !shell_creg_write(SLOT(slot) + S_DEV, cfg, 5) ||
        !shell_creg_w8(SLOT(slot) + S_ERR, 0) || /* errors from before (another device, an S3 restart) */
        !map_write(slot, s_map))
        return false;
    /* analog sticks from the descriptor (or XInput's layout): not part of the saved map,
     * so a stored set-up gets them too; zero for keyboards and older fabrics skip them */
    int feat = shell_creg_r8(R_FEAT);
    if (feat >= 0 && (feat & 0x10)) {
        uint8_t ax[8] = {0};
        if (kind == 1) {
            static padaxis_field_t pf[MAX_FIELDS];
            for (int i = 0; i < x->nf; i++)
                pf[i] = (padaxis_field_t){x->f[i].off, x->f[i].size, x->f[i].hat ? 0 : x->f[i].ax, x->f[i].lmin, x->f[i].lmax};
            char why[120];
            padaxis_entries(pf, x->nf, s_tyup, ax, why, sizeof why);
            logf_("sticks: %s", why);
        }
        memcpy(x->ax, ax, sizeof x->ax);
        if (!shell_creg_write(SLOT(slot) + S_AXES, ax, 8)) return false;
    }
    /* bit 2: a keyboard, its report also goes to the core as the raw keyboard report (feature bit 3) */
    /* bit 3: a mouse, its X accumulated for the core (feature bit 5, docs/MOUSE.md) */
    /* Publish ownership only once both writes succeed. The first
     * interface must explicitly enable polling before any_slot sees it. */
    if (!shell_creg_w8(SLOT(slot) + S_CFG, usb_slot_cfg(player, kind)) ||
        !shell_creg_w8(R_CTRL, ctrl_bits(false) | CTRL_POLL)) {
        shell_creg_w8(SLOT(slot) + S_CFG, 0);
        shell_creg_w8(R_CTRL, ctrl_bits(false));
        return false;
    }
    s_bad_secs[slot] = 0;
    s_slot_kind[slot] = kind;
    s_slot_dev[slot] = devi;
    if (kind == 1) dpad_remember_slot(slot);
    logf_("slot %d: dev %d EP%d every %d ms, %s, player %d", slot, s_dev[devi].addr, ep, cfg[2],
          kind == 2 ? "keyboard" : kind == USB_KIND_MOUSE ? "mouse" : "gamepad", player + 1);
    return true;
}

static void slots_release(int devi)
{
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] == devi) {
            shell_creg_w8(SLOT(i) + S_CFG, 0);
            s_slot_dev[i] = -1;
        }
    shell_creg_w8(R_CTRL, ctrl_bits(false));
}

static void iss_add(int devi, int kind, int reason)
{
    int free_i = -1;
    for (int i = 0; i < MAX_ISS; i++) {
        if (s_iss[i].used && s_iss[i].devi == devi && s_iss[i].kind == kind) {
            s_iss[i].reason = (uint8_t)reason;
            return;
        }
        if (!s_iss[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = MAX_ISS - 1; /* full: the newest replaces the last */
    s_iss[free_i] = (iss_t){true, (int8_t)devi, (uint8_t)kind, (uint8_t)reason};
}

static void iss_drop_dev(int devi)
{
    for (int i = 0; i < MAX_ISS; i++)
        if (s_iss[i].used && s_iss[i].devi == devi) s_iss[i].used = false;
}

/* A device's line in the USB summary, from the slots it holds now. */
static void dev_what(int devi)
{
    udev_t *u = &s_dev[devi];
    int used = 0;
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] == devi) used |= s_slot_kind[i]; /* 1 gamepad, 2 keyboard, 4 mouse */
    snprintf(u->what, sizeof u->what, "%s%s%s%s %04X:%04X", (used & 2) ? "keyboard" : "", (used & 2) && (used & 1) ? "+" : "",
             (used & 1) ? "gamepad" : "", (used & 4) ? ((used & 3) ? "+mouse" : "mouse") : "", u->vid, u->pid);
    if (!used) u->what[0] = 0;
}

/* The poll slot for a new interface of 'kind' (usb_slot_pick): a free one, or a mouse's slot for a
 * gamepad or keyboard. The mouse that gives way is recorded as not in use. */
static int slot_for(int kind, bool take)
{
    uint8_t k[4];
    for (int i = 0; i < 4; i++) k[i] = s_slot_dev[i] < 0 ? 0 : s_slot_kind[i];
    int slot = usb_slot_pick(k, kind);
    if (slot < 0 || !take || !k[slot]) return slot;
    int md = s_slot_dev[slot];
    shell_creg_w8(SLOT(slot) + S_CFG, 0);
    s_slot_dev[slot] = -1;
    shell_creg_w8(R_CTRL, ctrl_bits(false));
    iss_add(md, USB_KIND_MOUSE, USB_ISS_YIELDED);
    logf_("slot %d: mouse %04X:%04X gives its slot to a %s", slot, s_dev[md].vid, s_dev[md].pid,
          kind == USB_KIND_KEYBOARD ? "keyboard" : "gamepad");
    dev_what(md);
    return slot;
}

static void summary(void)
{
    char *o = s.what;
    size_t n = sizeof s.what;
    o[0] = 0;
    int shown = 0;
    for (int i = 0; i < MAX_DEV; i++) {
        if (!s_dev[i].used || s_dev[i].hub || !s_dev[i].what[0]) continue;
        size_t L = strlen(o);
        snprintf(o + L, n - L, "%s%s", shown ? ", " : "", s_dev[i].what);
        shown++;
    }
    if (!shown) snprintf(o, n, "%s", s_dev[0].used && s_dev[0].hub ? "hub, no input device" : "no input device");
}

#include "bulk.inc"
#include "drive.inc"
/* ------------------------------------------------------------------ enumeration */
static int new_addr(void)
{
    for (int a = 1; a < 32; a++) {
        bool taken = false;
        for (int i = 0; i < MAX_DEV; i++)
            if (s_dev[i].used && s_dev[i].addr == a) taken = true;
        if (!taken) return a;
    }
    return -1;
}

/* Enumerate the device at address 0 into s_dev[devi] (address chosen here),
 * set its configuration and give its input interfaces poll slots. */
static bool enumerate(int devi, int port)
{
    uint8_t d[512];
    udev_t *u = &s_dev[devi];
    memset(u, 0, sizeof *u);
    u->port = port;
    s_cur_addr = 0;
    s_cur_mps0 = 8;
    if (control(0x80, 6, 0x0100, 0, 8, d) < 8) return false;
    s_cur_mps0 = d[7] ? d[7] : 8;
    int a = new_addr();
    if (a < 0 || control(0x00, 5, a, 0, 0, NULL) < 0) return false;
    u->used = true;
    u->addr = a;
    u->mps0 = s_cur_mps0;
    s_cur_addr = a;
    vTaskDelay(pdMS_TO_TICKS(10));
    if (control(0x80, 6, 0x0100, 0, 18, d) < 18) return false;
    hexdump("device descriptor", d, 18);
    u->vid = d[8] | d[9] << 8;
    u->pid = d[10] | d[11] << 8;
    g_vid = u->vid;
    g_pid = u->pid;
    logf_("%s%d: device %04X:%04X class %02X at address %d", port ? "port " : "root", port, u->vid, u->pid, d[4], a);
    int iprod = d[15];
    if (iprod) { /* product string (UTF-16LE, keep ASCII); a failure only costs the name */
        int sn = control(0x80, 6, 0x0300 | iprod, 0x0409, 64, d);
        int o = 0;
        for (int i = 2; i + 1 < sn && i < d[0] && o < (int)sizeof u->name - 1; i += 2)
            if (d[i] >= 0x20 && d[i] < 0x7F && !d[i + 1]) u->name[o++] = d[i];
        while (o && u->name[o - 1] == ' ') o--;
        u->name[o] = 0;
        if (o) logf_("product: %s", u->name);
    }
    if (control(0x80, 6, 0x0200, 0, 9, d) < 9) return false;
    int total = d[2] | d[3] << 8;
    if (total > (int)sizeof d) total = sizeof d;
    int n = control(0x80, 6, 0x0200, 0, total, d);
    if (n < 9) return false;
    hexdump("configuration descriptor", d, n);
    int cfg = d[5];
    if (control(0x00, 9, cfg, 0, 0, NULL) < 0) return false;
    vTaskDelay(pdMS_TO_TICKS(50)); /* the SHIELD pad times out on requests right after SET_CONFIGURATION */

    if (d[9 + 5] == 9 || (n > 14 && d[14] == 9)) { /* first interface class = hub */
        u->hub = true;
        if (port) {
            logf_("port %d: hubs behind a hub are not supported", port);
            snprintf(u->what, sizeof u->what, "hub (nested, unsupported)");
            return true;
        }
        snprintf(u->what, sizeof u->what, "hub %04X:%04X", u->vid, u->pid);
        return true;
    }
    if (drive_config(devi,d,n)) {
        snprintf(u->what,sizeof u->what,"USB storage (read only)");
        return true;
    }
    /* walk interfaces; collect candidates */
    struct { int iface, kind, ep, ivl, mps, hidlen; } c[8];
    int nc = 0, cur_if = -1, cur_kind = 0, cur_hidlen = 0, cur_proto = 0;
    int feat0 = shell_creg_r8(R_FEAT);
    bool mice = feat0 >= 0 && (feat0 & 0x20); /* the fabric accumulates mice (docs/MOUSE.md); older ones skip them */
    for (int i = 0; i + 1 < n && d[i] >= 2; i += d[i]) {
        const uint8_t *x = d + i;
        if (x[1] == 4 && i + 8 < n) {
            cur_if = x[2];
            cur_proto = x[7];
            /* 1 HID (judge by report descriptor), 2 boot keyboard, 3 XInput, 4 boot mouse (if the fabric has
             * mice), 0 skip (others): usbclass.c */
            cur_kind = usb_iface_kind(x[5], x[6], (uint8_t)cur_proto, mice);
            cur_hidlen = 0;
        } else if (x[1] == 0x21 && i + 8 < n) {
            cur_hidlen = x[7] | x[8] << 8;
        } else if (x[1] == 5 && i + 6 < n && cur_kind && nc < 8 && (x[2] & 0x80) && (x[3] & 3) == 3) {
            bool dup = false;
            for (int k = 0; k < nc; k++)
                if (c[k].iface == cur_if) dup = true;
            if (!dup) c[nc++] = (typeof(c[0])){cur_if, cur_kind, x[2] & 0xF, x[6] ? x[6] : 1, x[4], cur_hidlen};
            u->adv |= usb_role_bit(cur_kind);
        }
    }
    uint8_t roles = usb_get_roles(u->vid, u->pid);
    for (int k = 0; k < nc; k++) {
        /* Composite receivers advertise unused keyboard/mouse interfaces too.
         * Filter before slot allocation or protocol changes, so an unused
         * interface cannot displace a real controller. Unknown HID candidates
         * here are parsed as gamepads by the existing descriptor path. */
        if (!usb_role_allowed(roles, c[k].kind)) {
            logf_("interface %d: disabled by receiver roles %u", c[k].iface, roles);
            continue;
        }
        /* No slot even after a mouse gives way: recorded, and nothing sent to the interface (a HID
         * interface that is not a gamepad is only known after its report descriptor) */
        if (slot_for(c[k].kind, false) < 0) {
            logf_("no free poll slot for interface %d", c[k].iface);
            iss_add(devi, c[k].kind == USB_KIND_XINPUT ? USB_KIND_HID : c[k].kind, USB_ISS_FULL);
            continue;
        }
        int rid = 0, kind = 0;
        s_tiface = c[k].iface;
        if (c[k].kind == 3) {
            build_xinput_map();
            kind = 1;
        } else {
            control(0x21, 0x0A, 0, c[k].iface, 0, NULL); /* SET_IDLE 0; a STALL is fine */
            if (c[k].kind == 2) {
                control(0x21, 0x0B, 0, c[k].iface, 0, NULL); /* SET_PROTOCOL boot */
                build_keyboard_map();
                kind = 2;
            } else if (c[k].kind == USB_KIND_MOUSE) {
                /* a boot mouse (docs/MOUSE.md): only if it takes the boot protocol, whose report is
                 * [0] buttons [1] X [2] Y; otherwise skipped (descriptor parsing would come later) */
                if (control(0x21, 0x0B, 0, c[k].iface, 0, NULL) < 0) {
                    logf_("interface %d: boot mouse, SET_PROTOCOL failed: skipped", c[k].iface);
                    continue;
                }
                logf_("interface %d: boot mouse, SET_PROTOCOL (boot) done", c[k].iface);
                build_mouse_map();
                kind = USB_KIND_MOUSE;
            } else {
                int hl = c[k].hidlen > 0 && c[k].hidlen <= (int)sizeof d ? c[k].hidlen : (int)sizeof d;
                int rn = control(0x81, 6, 0x2200, c[k].iface, hl, d);
                if (rn <= 0) {
                    logf_("interface %d: report descriptor read failed", c[k].iface);
                    return false; /* set-up failed: the port is retried */
                }
                hexdump("report descriptor", d, rn);
                hidmap_t m;
                parse_hid(d, rn, &m);
                if (m.button_count >= 2 || m.hat.found) {
                    build_hid_map(&m);
                    rid = m.rid;
                    kind = 1;
                    logf_("interface %d: gamepad, report ID %d, %d buttons, hat %s, X/Y %s", c[k].iface, m.rid, m.button_count,
                          m.hat.found ? "yes" : "no", m.x.found ? "yes" : "no");
                } else {
                    logf_("interface %d: not a gamepad or keyboard, skipped", c[k].iface);
                    continue;
                }
            }
        }
        int slot = slot_for(kind == 1 ? USB_KIND_HID : kind, true);
        if (slot < 0 || !slot_start(slot, devi, kind, c[k].ep, c[k].ivl, rid)) {
            logf_("interface %d: slot setup failed, retry device", c[k].iface);
            return false;
        }
    }
    dev_what(devi);
    return true;
}

static void forget(int devi)
{
    valid55=false;
    drive_remove(devi);
    if (!s_dev[devi].used) return;
    slots_release(devi);
    iss_drop_dev(devi);
    s_dev[devi].used = false;
}

/* A slot came free (a device was unplugged): a device behind the hub that is
 * waiting for one is set up again on its port's next scan. One at a time. It is
 * only marked here: it still answers at its address, so the address stays taken
 * (new_addr) until hub_scan resets that port. */
static void reseat(void)
{
    if (free_slot() < 0) return;
    /* As on first attach, give waiting controllers priority over mice. */
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < MAX_ISS; i++) {
        if ((s_iss[i].kind == USB_KIND_MOUSE) != (pass == 1)) continue;
        int d = s_iss[i].devi;
        if (!s_iss[i].used || !s_dev[d].used || !s_dev[d].port || s_dev[d].reseat) continue;
        if (!usb_role_allowed(usb_get_roles(s_dev[d].vid,s_dev[d].pid),s_iss[i].kind)) continue;
        logf_("port %d: a poll slot is free: %04X:%04X is set up again", s_dev[d].port, s_dev[d].vid, s_dev[d].pid);
        s_dev[d].reseat = true;
        return;
    }
}

static void reset_all(void)
{
    valid55=false;
    drive_remove(-1);
    for (int i = 0; i < MAX_DEV; i++) s_dev[i].used = false;
    for (int i = 0; i < 4; i++) s_slot_dev[i] = -1;
    memset(s_iss, 0, sizeof s_iss);
    memset(s_port_tries, 0, sizeof s_port_tries);
    memset(s_port_unsup, 0, sizeof s_port_unsup);
    memset(s_port_retry, 0, sizeof s_port_retry);
    memset(s_bad_secs, 0, sizeof s_bad_secs);
    s_hub_fails = 0;
    s_hub_isolation_failed = false;
    s.speed = USB_SPEED_NONE;
    s.what[0] = 0;
    s_attach_t = 0;
}

/* Wait before set-up attempt 'tries' + 1: 2, 4, 8, 16, 32, then 60 s. A device
 * that keeps failing is retried slowly, never given up on while connected. */
static int64_t backoff_us(int tries)
{
    if (tries < 1) return 0;
    int64_t t = 2000000LL << (tries > 5 ? 5 : tries - 1);
    return t > 60000000LL ? 60000000LL : t;
}

/* A hub port's next set-up attempt: the first retry after 250 ms (a device
 * that times out just after its port reset is usually ready by then: core
 * switches reset every port), then backoff_us's schedule from 2 s. */
static int64_t port_backoff_us(int tries)
{
    return tries == 1 ? 250000 : backoff_us(tries - 1);
}

/* ------------------------------------------------------------------ hub */
static int port_dev(int port)
{
    for (int i = 1; i < MAX_DEV; i++)
        if (s_dev[i].used && s_dev[i].port == port) return i;
    return -1;
}

static bool hub_setup(void)
{
    uint8_t d[16];
    s_cur_addr = s_dev[0].addr;
    s_cur_mps0 = s_dev[0].mps0;
    if (control(0xA0, 6, 0x2900, 0, 9, d) < 7) return false;
    int n = d[2] > MAX_PORTS ? MAX_PORTS : d[2];
    s_dev[0].nports = n;
    for (int p = 1; p <= n; p++) control(0x23, 3, 8, p, 0, NULL); /* PORT_POWER */
    vTaskDelay(pdMS_TO_TICKS(d[5] * 2 + 20));
    logf_("hub: %d ports powered", n);
    s_hub_t = 0;
    return true;
}

/* A reset child answers at address zero until SET_ADDRESS succeeds. Never
 * leave a failed/unsupported child enabled while resetting the next port:
 * both could answer address zero, poisoning enumeration across the hub.
 * Control transfers in enumerate() change s_cur_addr; explicitly retarget
 * the hub before cleanup. Confirm isolation before allowing another reset. */
static bool hub_disable_port(int p)
{
    uint8_t st[4];
    s_cur_addr = s_dev[0].addr;
    s_cur_mps0 = s_dev[0].mps0;
    if (control(0x23, 1, 1, p, 0, NULL) < 0 || /* CLEAR_FEATURE(PORT_ENABLE) */
        control(0xA3, 0, 0, p, 4, st) < 4 || (st[0] & 2)) {
        logf_("port %d: cannot confirm disabled; restarting hub", p);
        s_hub_isolation_failed = true;
        s_hub_fails = 16;
        return false;
    }
    return true;
}

/* Check hub ports first..last; enumerate new full-speed devices, forget
 * removed ones. */
static void hub_scan(int first, int last)
{
    if (s_hub_isolation_failed) return;
    int64_t now = esp_timer_get_time();
    for (int p = first; p <= last && p <= s_dev[0].nports; p++) {
        uint8_t st[4];
        s_cur_addr = s_dev[0].addr;
        s_cur_mps0 = s_dev[0].mps0;
        if (control(0xA3, 0, 0, p, 4, st) < 4) {
            s_hub_fails++;
            continue;
        }
        s_hub_fails = 0;
        uint16_t status = st[0] | st[1] << 8, change = st[2] | st[3] << 8;
        if (change & 1) control(0x23, 1, 16, p, 0, NULL); /* clear C_PORT_CONNECTION */
        if (change & 2) control(0x23, 1, 17, p, 0, NULL); /* clear C_PORT_ENABLE */
        int di = port_dev(p);
        bool conn = status & 1;
        if (!conn || (change & 1)) {
            if (change & 1) { /* unplugged and maybe plugged again between scans: a new device */
                s_port_tries[p] = 0;
                s_port_unsup[p] = false;
                s_port_retry[p] = 0;
            }
            if (di >= 0) {
                logf_("port %d: %s removed", p, s_dev[di].what[0] ? s_dev[di].what : "device");
                forget(di);
                di = -1;
                reseat();
            }
            if (!conn) {
                s_port_tries[p] = 0;
                s_port_unsup[p] = false;
                s_port_retry[p] = 0;
                continue;
            }
        }
        if (di >= 0 && !(status & 2)) {
            /* connected but the hub disabled the port (an error on it): set it up again */
            logf_("port %d: %s lost (port disabled): setting it up again", p, s_dev[di].what[0] ? s_dev[di].what : "device");
            forget(di);
            di = -1;
            s_port_tries[p] = 0;
            s_port_retry[p] = 0;
        }
        if (di >= 0 && s_dev[di].reseat) {
            /* set up again (reseat, poll errors): forgotten only now, right before this port's reset,
             * so no other port can be given its address in between */
            forget(di);
            di = -1;
            s_port_tries[p] = 0;
            s_port_retry[p] = 0;
        }
        if (di >= 0 || s_port_unsup[p] || now < s_port_retry[p]) continue;
        /* Reserve software space before putting another child at address zero. */
        int slot = -1;
        for (int i = 1; i < MAX_DEV; i++)
            if (!s_dev[i].used) { slot = i; break; }
        if (slot < 0) break;
        /* Do not trust old status if reset or its status read failed. */
        bool reset_ok = control(0x23, 3, 4, p, 0, NULL) >= 0; /* PORT_RESET */
        int64_t t0 = esp_timer_get_time();
        while (reset_ok) {
            vTaskDelay(pdMS_TO_TICKS(10));
            reset_ok = control(0xA3, 0, 0, p, 4, st) == 4;
            if (!reset_ok || !(st[0] & 0x10)) break;
            if (esp_timer_get_time() - t0 >= 200000) { reset_ok = false; break; }
        }
        if (reset_ok) reset_ok = control(0x23, 1, 20, p, 0, NULL) >= 0; /* C_PORT_RESET */
        status = st[0] | st[1] << 8;
        if (!reset_ok || (status & 3) != 3) {
            if (s_port_tries[p] < 255) s_port_tries[p]++;
            s_port_retry[p] = now + port_backoff_us(s_port_tries[p]);
            if (!hub_disable_port(p)) return;
            logf_("port %d: not enabled after reset (try %d, next in %d ms)", p, s_port_tries[p],
                  (int)(port_backoff_us(s_port_tries[p]) / 1000));
            continue;
        }
        if (status & 0x200) {
            logf_("port %d: low-speed device: not supported behind a hub yet", p);
            s_port_unsup[p] = true;
            if (!hub_disable_port(p)) return;
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        s.state = USB_ST_ENUM;
        if (!enumerate(slot, p)) {
            forget(slot);
            if (!hub_disable_port(p)) { s.state = USB_ST_READY; return; }
            if (s_port_tries[p] < 255) s_port_tries[p]++;
            s_port_retry[p] = now + port_backoff_us(s_port_tries[p]);
            logf_("port %d: set-up failed (try %d, next in %d ms)", p, s_port_tries[p],
                  (int)(port_backoff_us(s_port_tries[p]) / 1000));
        } else
            s_port_tries[p] = 0;
        s.state = USB_ST_READY;
    }
    summary();
}

/* ------------------------------------------------------------------ error log */
static void errlog_add(uint8_t slot, uint8_t addr, uint8_t count, uint8_t code)
{
    usb_err_t *e = &s.errlog[s.errlog_total % USB_ERRLOG];
    e->t_ms = (uint32_t)(esp_timer_get_time() / 1000);
    e->slot = slot, e->addr = addr, e->count = count, e->code = code;
    s.errlog_total++;
}

int usb_errlog_text(char *out, size_t n)
{
    size_t L = 0;
    out[0] = 0;
    uint32_t first = s.errlog_total > USB_ERRLOG ? s.errlog_total - USB_ERRLOG : 0;
    for (uint32_t k = first; k < s.errlog_total && L + 1 < n; k++) {
        const usb_err_t *e = &s.errlog[k % USB_ERRLOG];
        const char *cn = e->code < 7 ? rc_name[e->code] : "?";
        int w = e->slot == 0xFF ? snprintf(out + L, n - L, "%lu.%03lu s: engine watchdog reset x%u\n", (unsigned long)(e->t_ms / 1000),
                                           (unsigned long)(e->t_ms % 1000), e->count)
                                : snprintf(out + L, n - L, "%lu.%03lu s: slot %u (dev %u): %u error%s, last %s\n",
                                           (unsigned long)(e->t_ms / 1000), (unsigned long)(e->t_ms % 1000), e->slot, e->addr,
                                           e->count, e->count == 1 ? "" : "s", cn);
        if (w < 0) break;
        L += (size_t)w;
    }
    if (L >= n) L = n - 1;
    return (int)L;
}

/* ------------------------------------------------------------------ service */
bool usb_service(bool (*yield_ports)(void))
{
    if (shell_version() < 3) {
        s.state = USB_ST_NOBLOCK;
        return false;
    }
    int st = shell_creg_r8(R_STATUS);
    /* R_STATUS is read-only. Confirm a missed read before discarding a
     * working bus. A real detach stays latched until explicitly cleared. */
    if (st < 0 && s.state == USB_ST_READY) st = shell_creg_r8(R_STATUS);
    if (st < 0) {
        s.state = USB_ST_NOBLOCK;
        if (!s_dpad_done) { /* once per core: DOSPGA's game pad block, if it has one */
            s_dpad_done = true;
            dpad_program();
        }
        if (s_dpad_on) dpad_watch();
        return false;
    }
    bool line = st & 0x04, dp = st & 1, dn = st & 2, detached = st & 0x08;
    int64_t now = esp_timer_get_time();
    switch (s.state) {
    case USB_ST_NOBLOCK:
    case USB_ST_IDLE:
        s.state = USB_ST_IDLE;
        if (line && !(dp && dn)) {
            if (!s_attach_t) s_attach_t = now;
            else if (now - s_attach_t > 150000) { /* attached and stable */
                reset_all();
                s.speed = dp ? USB_SPEED_FULL : USB_SPEED_LOW;
                shell_creg_w8(0x003, 0); /* clear detached */
                shell_creg_w8(R_CTRL, ctrl_bits(true));
                vTaskDelay(pdMS_TO_TICKS(50));
                shell_creg_w8(R_CTRL, ctrl_bits(false));
                vTaskDelay(pdMS_TO_TICKS(30));
                s.state = USB_ST_ENUM;
                s.attempts++;
                if (enumerate(0, 0) && (!s_dev[0].hub || hub_setup())) {
                    s.state = USB_ST_READY;
                    s.fails = 0;
                    /* Finish the current port before yielding. The regular
                     * READY scan picks up any remaining ports if Play fails. */
                    for (int p = 1; s_dev[0].hub && p <= s_dev[0].nports && p <= MAX_PORTS; p++) {
                        if (yield_ports && yield_ports()) break;
                        hub_scan(p, p);
                    }
                    summary();
                } else {
                    logf_("set-up failed");
                    s.state = USB_ST_FAILED;
                    s.fails++;
                    for (int i = 0; i < MAX_DEV; i++) forget(i);
                    s_attach_t = now;
                    shell_creg_w8(R_CTRL, ctrl_bits(false));
                }
            }
        } else
            s_attach_t = 0;
        break;
    case USB_ST_FAILED:
        if (detached || !line) {
            reset_all();
            s.state = USB_ST_IDLE;
            shell_creg_w8(R_CTRL, 0);
        } else if (now - s_attach_t > backoff_us((int)s.fails) / 2) /* 1, 2, 4 ... 30 s */
            s.state = USB_ST_IDLE, s_attach_t = now - 200000;
        break;
    case USB_ST_READY:
        if (detached) {
            logf_("unplugged");
            for (int i = 0; i < MAX_DEV; i++) forget(i);
            reset_all();
            s.state = USB_ST_IDLE;
            shell_creg_w8(R_CTRL, 0);
            s.fails = 0;
        } else if (!(shell_creg_r8(R_CTRL) & CTRL_SOF)) {
            /* the block lost its set-up (FPGA reconfigured behind our back) */
            logf_("USB block was reset: starting over");
            reset_all();
            s.state = USB_ST_IDLE;
        } else {
            static int64_t stats_t;
            /* one hub port per 125 ms: every port twice a second, no long poll */
            static int next_port = 1;
            if (s_dev[0].hub && now - s_hub_t > 125000) {
                s_hub_t = now;
                hub_scan(next_port, next_port);
                next_port = next_port >= s_dev[0].nports ? 1 : next_port + 1;
            }
            if (s_dev[0].hub && s_hub_fails >= 16) { /* 2 s of failed status reads */
                logf_("hub not answering: starting over");
                for (int i = 0; i < MAX_DEV; i++) forget(i);
                reset_all();
                s.state = USB_ST_IDLE;
                shell_creg_w8(R_CTRL, 0);
                break;
            }
            if (now - stats_t < 1000000) break;
            stats_t = now;
            int wd = shell_creg_r8(R_WD);
            if (wd > 0 && wd != s_wd_seen) {
                s.watchdog += (uint8_t)(wd - s_wd_seen);
                errlog_add(0xFF, 0, (uint8_t)(wd - s_wd_seen), 4);
                logf_("USB engine stuck mid-transaction: reset by the watchdog (%lu so far)", (unsigned long)s.watchdog);
                s_wd_seen = (uint8_t)wd;
            }
            /* Poll errors (timeouts, CRC, STALL; never NAKs) per second, per slot.
             * A quiet pad NAKs and sends nothing: that is never an error. Half
             * the polls a second failing (at most 20 needed: a 1 ms endpoint
             * polls 1000 times) for 3 s in a row: the device is set up again. */
            int c = 0, feat = shell_creg_r8(R_FEAT), e_old = 0;
            bool clearable = feat > 0 && (feat & 2); /* older blocks: the count saturates, no rate */
            for (int i = 0; i < 4; i++) {
                if (s_slot_dev[i] < 0) {
                    s_bad_secs[i] = 0;
                    continue;
                }
                int v = shell_creg_r8(SLOT(i) + S_CNT), w = shell_creg_r8(SLOT(i) + S_ERR);
                if (v > 0) c += v;
                if (!clearable) {
                    if (w > 0) e_old += w;
                    continue;
                }
                if (w > 0) {
                    s.errors += w;
                    shell_creg_w8(SLOT(i) + S_ERR, 0);
                    int le = (feat & 4) ? shell_creg_r8(SLOT(i) + S_LERR) : shell_creg_r8(SLOT(i) + S_CODE);
                    errlog_add((uint8_t)i, s_dev[s_slot_dev[i]].addr, (uint8_t)w, (uint8_t)(le < 0 ? 0 : le));
                }
                int polls = 1000 / (s_sx[i].ivl ? s_sx[i].ivl : 1), lim = polls / 2;
                lim = lim > 20 ? 20 : lim < 1 ? 1 : lim;
                s_bad_secs[i] = w >= lim ? s_bad_secs[i] + 1 : 0;
                if (s_bad_secs[i] < 3) continue;
                int devi = s_slot_dev[i], port = s_dev[devi].port, code = shell_creg_r8(SLOT(i) + S_CODE);
                logf_("dev %d: %d poll errors a second (last: %s): setting it up again", s_dev[devi].addr, w,
                      code >= 0 && code < 7 ? rc_name[code] : "?");
                s_bad_secs[i] = 0;
                if (port) { /* behind the hub: the next scan of its port resets and enumerates it (reseat) */
                    s_dev[devi].reseat = true;
                } else { /* the root device: start over */
                    for (int k = 0; k < MAX_DEV; k++) forget(k);
                    reset_all();
                    s.state = USB_ST_IDLE;
                    shell_creg_w8(R_CTRL, 0);
                    break;
                }
            }
            s.reports = c;
            if (!clearable) s.errors = e_old;
        }
        break;
    default:
        s.state = USB_ST_IDLE;
    }
    return s.state == USB_ST_READY;
}

/* ------------------------------------------------------------------ DOSPGA's game pad
 * DOSPGA keeps its own USB host, with a pad block (gw_dos_pad) that takes a
 * poll slot's map and stick entries at 0x400-0x47F. When a core is loaded the
 * gamepad the menu had set up (player 1 first) is remembered; when the new
 * core turns out to have that block, the pad's set-up goes to it, with the
 * layout saved for that core if there is one. Enabling the block makes
 * DOSPGA enumerate its bus again, so a pad already plugged in is found. */
#define DP_EN 0x400
#define DP_RID 0x405
#define DP_ID 0x40D
#define DP_IF 0x40E
#define DP_AXES 0x410
#define DP_MAP 0x440
#define DP_ID_VALUE 0xD5
static struct {
    bool valid;
    uint16_t vid, pid;
    slotx_t x;
} s_dpad;

/* Remembered when a gamepad slot starts (player 1 preferred), so later
 * clearing of the slots (a core switch, an unplug) does not lose it. */
static bool s_dpad_loaded; /* tried the saved copy (NVS "tl"/"dpad") since start-up */

/* The last gamepad is kept in NVS too, so a restart of the S3, or a pad
 * plugged in only after DOSPGA started, still gets its set-up. Written only
 * when it changes. */
static void dpad_load(void)
{
    if (s_dpad_loaded) return;
    s_dpad_loaded = true;
    if (s_dpad.valid) return;
    nvs_handle_t h;
    size_t n = sizeof s_dpad;
    if (nvs_open("tl", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "dpad", &s_dpad, &n) != ESP_OK || n != sizeof s_dpad) memset(&s_dpad, 0, sizeof s_dpad);
    nvs_close(h);
}

static void dpad_remember_slot(int slot)
{
    dpad_load();
    if (s_dpad.valid && s_sx[slot].player != 0 && s_dpad.x.player == 0) return;
    typeof(s_dpad) was = s_dpad;
    memset(&s_dpad, 0, sizeof s_dpad);   /* padding too, so the comparison below is exact */
    s_dpad.valid = true;
    s_dpad.vid = s_dev[s_slot_dev[slot]].vid;
    s_dpad.pid = s_dev[s_slot_dev[slot]].pid;
    s_dpad.x = s_sx[slot];
    if (s_dpad.x.nf >= 0 && s_dpad.x.nf < MAX_FIELDS)   /* unused fields: zero, so an unchanged pad compares equal */
        memset(&s_dpad.x.f[s_dpad.x.nf], 0, sizeof(rfield_t) * (MAX_FIELDS - s_dpad.x.nf));
    if (!memcmp(&was, &s_dpad, sizeof s_dpad)) return;
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_blob(h, "dpad", &s_dpad, sizeof s_dpad) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }
}

static void dpad_remember(void)
{
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] >= 0 && s_slot_kind[i] == 1 && s_sx[i].player == 0) dpad_remember_slot(i);
}

static void dpad_program(void)
{
    if (shell_creg_r8(DP_ID) != DP_ID_VALUE) return;
    s_dpad_on = true;
    dpad_load();
    if (!s_dpad.valid) {
        logf_("game pad block: no gamepad known yet; use the pad once in the main menu");
        return;
    }
    const slotx_t *x = &s_dpad.x;
    uint32_t st = 0;
    int core = shell_cmd(SH_STATUS, 0, &st) ? (int)((st >> 24) & 0xFF) : -1;
    uint8_t map[64];
    int layout = padlayout_load(s_dpad.vid, s_dpad.pid, x->iface, core, map);
    if (layout == PADLAYOUT_AUTO) memcpy(map, x->automap, 64);
    else map_migrate(x, map);
    bool ok = shell_creg_w8(DP_EN, 0) && shell_creg_w8(DP_RID, x->rid) && shell_creg_w8(DP_IF, x->iface) &&
              shell_creg_write(DP_AXES, x->ax, 4) && shell_creg_write(DP_MAP, map, 64) && shell_creg_w8(DP_EN, 1);
    logf_("game pad block: %04x:%04x interface %d, report ID %d, %s layout: %s", s_dpad.vid, s_dpad.pid, x->iface, x->rid,
          layout == PADLAYOUT_CORE ? "this core's" : layout == PADLAYOUT_DEFAULT ? "the stored" : "the automatic",
          ok ? "set" : "write failed");
}

/* DOSPGA's pad block diagnostics (0x408-0x40B: USB host stage, error, reports
 * mapped, {present, USB present, blocked, -, mapper state}), once a second:
 * a change of stage, error or flags goes to the USB log with the count, so a
 * pad that stops answering leaves a trail without anyone watching. */
static void dpad_watch(void)
{
    static int64_t t;
    static uint8_t last[7];
    static bool have;
    int64_t now = esp_timer_get_time();
    if (now - t < 1000000) return;
    t = now;
    uint8_t d[7]; /* 0x408 stage, error, mapped, flags, 0x40C arrived, -, 0x40E last byte 0 */
    if (!shell_creg_read(0x408, d, 7)) return;
    /* a line when the error or flags change, or when reports arrive but are not mapped */
    bool unmapped = have && d[4] != last[4] && d[2] == last[2];
    if (have && d[1] == last[1] && (d[3] & 0xE0) == (last[3] & 0xE0) && !unmapped) {
        memcpy(last, d, 7);
        return;
    }
    logf_("pad block %lld s: error 0x%02X, %u arrived (last byte 0 = 0x%02X), %u mapped, %s%s%s", (long long)(now / 1000000), d[1],
          d[4], d[6], d[2], d[3] & 0x80 ? "pad present" : "no pad", d[3] & 0x40 ? "" : " (USB: none)",
          d[3] & 0x20 ? ", game port blocked" : "");
    memcpy(last, d, 7);
    have = true;
}

void usb_core_changed(void)
{
    /* a new core has a fresh USB block: start over */
    dpad_remember();
    s_dpad_done = false;
    s_dpad_on = false;
    s.log[0] = 0;
    reset_all();
    s.state = USB_ST_NOBLOCK;
    s.fails = 0;
    s_wd_seen = 0;
    s.errors = 0;
    s.watchdog = 0;
}

const usb_info_t *usb_info(void) { return &s; }

const char *usb_issue_text(int reason)
{
    switch (reason) {
    case USB_ISS_FULL: return "all 4 USB input slots are in use";
    case USB_ISS_YIELDED: return "gave its USB input slot to a gamepad or keyboard";
    case USB_ISS_SETUP: return "set-up keeps failing (retrying)";
    case USB_ISS_LOWSPEED: return "low-speed device behind a hub: not supported";
    case USB_ISS_NESTED: return "hub behind a hub: not supported";
    case USB_ISS_UNUSABLE: return "not a gamepad, keyboard or mouse";
    default: return "not in use";
    }
}

static int iss_put(usb_issue_t *out, int n, int max, const udev_t *u, int port, int kind, int reason)
{
    if (n >= max) return n;
    usb_issue_t *o = &out[n];
    memset(o, 0, sizeof *o);
    if (u) {
        o->vid = u->vid, o->pid = u->pid;
        snprintf(o->name, sizeof o->name, "%s", u->name);
    }
    o->port = (uint8_t)port, o->kind = (uint8_t)kind, o->reason = (uint8_t)reason;
    return n + 1;
}

int usb_issues(usb_issue_t *out, int max)
{
    int n = 0;
    if (s.state == USB_ST_FAILED) n = iss_put(out, n, max, NULL, 0, 0, USB_ISS_SETUP);
    if (s.state != USB_ST_READY) return n;
    for (int i = 0; i < MAX_ISS; i++)
        if (s_iss[i].used && s_dev[s_iss[i].devi].used)
            n = iss_put(out, n, max, &s_dev[s_iss[i].devi], s_dev[s_iss[i].devi].port, s_iss[i].kind, s_iss[i].reason);
    for (int d = 0; d < MAX_DEV; d++) {
        const udev_t *u = &s_dev[d];
        if (!u->used) continue;
        if (u->hub) {
            if (u->port) n = iss_put(out, n, max, u, u->port, 0, USB_ISS_NESTED);
            continue;
        }
        /* Bulk storage owns no HID poll slot. */
        if (drive.owner == d) continue;
        bool active = false, listed = false;
        for (int k = 0; k < 4; k++) active |= s_slot_dev[k] == d;
        for (int k = 0; k < MAX_ISS; k++) listed |= s_iss[k].used && s_iss[k].devi == d;
        /* nothing in use and no other reason: unusable, unless the user's roles turned it off */
        if (!active && !listed && (!u->adv || (u->adv & usb_get_roles(u->vid, u->pid))))
            n = iss_put(out, n, max, u, u->port, 0, USB_ISS_UNUSABLE);
    }
    if (s_dev[0].used && s_dev[0].hub)
        for (int p = 1; p <= s_dev[0].nports && p <= MAX_PORTS; p++) {
            if (port_dev(p) >= 0) continue;
            if (s_port_unsup[p]) n = iss_put(out, n, max, NULL, p, 0, USB_ISS_LOWSPEED);
            else if (s_port_tries[p] >= 2) n = iss_put(out, n, max, NULL, p, 0, USB_ISS_SETUP);
        }
    return n;
}

/* Linux uses its own full-speed boot keyboard host. A receiver advertising
 * a keyboard is insufficient if its role was disabled or setup failed. */
bool usb_has_full_speed_keyboard(void)
{
    if (s.state != USB_ST_READY || s.speed != USB_SPEED_FULL) return false;
    for (int i = 0; i < 4; i++) {
        int dev = s_slot_dev[i];
        if (dev >= 0 && s_slot_kind[i] == USB_KIND_KEYBOARD &&
            s_dev[dev].used && !s_dev[dev].reseat) return true;
    }
    return false;
}

bool usb_has_control(void)
{
    if (s.state != USB_ST_READY) return false;
    for (int i = 0; i < 4; i++)
        if (s_slot_dev[i] >= 0 && (s_slot_kind[i] == 1 || s_slot_kind[i] == USB_KIND_KEYBOARD)) return true;
    return false;
}

int usb_devices(usb_dev_t *out, int max)
{
    int n = 0;
    if (s.state != USB_ST_READY) return 0;
    for (int d = 0; d < MAX_DEV && n < max; d++) {
        const udev_t *u = &s_dev[d];
        if (!u->used || u->hub) continue;
        usb_dev_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->vid = u->vid, o->pid = u->pid, o->adv = u->adv, o->port = u->port;
        o->roles = usb_get_roles(u->vid, u->pid);
        for (int k = 0; k < 4; k++)
            if (s_slot_dev[k] == d) o->active |= s_slot_kind[k] == 1 ? 1 : s_slot_kind[k] == USB_KIND_KEYBOARD ? 2 : 4;
        snprintf(o->name, sizeof o->name, "%s", u->name);
    }
    return n;
}

bool usb_read_report(int slot, uint8_t *buf, int *len)
{
    *len = 0;
    if (slot < 0 || slot > 3) return false;
    int n = shell_creg_r8(SLOT(slot) + S_LEN);
    if (n < 0) return false;
    if (n > 64) n = 64;
    *len = n;
    return n == 0 || shell_creg_read(SLOT(slot) + S_REP, buf, n);
}

int usb_slot_device(int slot, char *what, size_t n)
{
    if (slot < 0 || slot > 3 || s_slot_dev[slot] < 0) return -1;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    snprintf(what, n, "%s (address %d%s%d)", u->what, u->addr, u->port ? ", hub port " : "", u->port);
    return u->addr;
}

bool usb_read_map(int slot, uint8_t *map64) { return slot >= 0 && slot < 4 && shell_creg_read(SLOT(slot) + S_MAP, map64, 64); }

/* ------------------------------------------------------------------ controllers (pads.c) */
bool usb_slot_get(int slot, usb_slot_t *o)
{
    memset(o, 0, sizeof *o);
    if (slot < 0 || slot > 3 || s_slot_dev[slot] < 0) return false;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    o->used = true;
    o->dev = s_slot_dev[slot];
    o->kind = s_slot_kind[slot];
    o->player = s_sx[slot].player;
    o->custom = s_sx[slot].custom;
    o->iface = s_sx[slot].iface;
    o->layout = s_sx[slot].layout;
    o->core = s_sx[slot].core;
    o->can_setup = s_slot_kind[slot] == 1 && s_sx[slot].nf > 0;
    o->vid = u->vid;
    o->pid = u->pid;
    if (u->name[0]) snprintf(o->name, sizeof o->name, "%s", u->name);
    else snprintf(o->name, sizeof o->name, "%s %04X:%04X", o->kind == 2 ? "Keyboard" : o->kind == USB_KIND_MOUSE ? "Mouse" : "Pad",
                  u->vid, u->pid);
    return true;
}

bool usb_set_player(int slot, int player)
{
    if (slot < 0 || slot > 3 || s_slot_dev[slot] < 0) return false;
    player &= 1;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    for (int i = 0; i < 4; i++) /* every interface of this device moves together */
        if (s_slot_dev[i] == s_slot_dev[slot]) {
            s_sx[i].player = player;
            if (!shell_creg_w8(SLOT(i) + S_CFG, usb_slot_cfg(player, s_slot_kind[i]))) return false;
        }
    nvs_handle_t h;
    char k[16];
    key_player(k, u->vid, u->pid);
    if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, k, (uint8_t)player);
        nvs_commit(h);
        nvs_close(h);
    }
    logf_("slot %d: player %d (saved for %04X:%04X)", slot, player + 1, u->vid, u->pid);
    return true;
}

bool usb_slot_map_write(int slot, const uint8_t *map64)
{
    return slot >= 0 && slot < 4 && map_write(slot, map64);
}

/* Apply 'map64' (NULL: each slot's own descriptor map) to every slot with the
 * same model and interface as 'slot', now on 'layout'. */
static bool apply_model(int slot, const uint8_t *map64, int layout)
{
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    bool ok = true;
    for (int i = 0; i < 4; i++) {
        if (s_slot_dev[i] < 0 || s_sx[i].iface != s_sx[slot].iface) continue;
        const udev_t *o = &s_dev[s_slot_dev[i]];
        if (o->vid != u->vid || o->pid != u->pid) continue;
        ok &= usb_slot_map_write(i, map64 ? map64 : s_sx[i].automap);
        s_sx[i].layout = (uint8_t)layout;
        s_sx[i].custom = layout != PADLAYOUT_AUTO;
    }
    return ok;
}

static bool slot_ok(int slot) { return slot >= 0 && slot < 4 && s_slot_dev[slot] >= 0; }
static bool core_ok(int slot) { return s_sx[slot].core >= 0 && s_sx[slot].core != PADLAYOUT_MENU_CORE; }
/* the change is stored: 'applied' says whether every pad of the model has it now */
static usb_save_t kept(bool applied)
{
    if (!applied) logf_("pad set-up: stored, but a pad's map could not be written");
    return applied ? USB_SAVE_OK : USB_SAVE_NOT_LIVE;
}

/* Saves into the layout in use: this core's own, or else the default. */
usb_save_t usb_setup_save(int slot, const uint8_t *map64)
{
    if (!slot_ok(slot)) return USB_SAVE_FAILED;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    bool own = s_sx[slot].layout == PADLAYOUT_CORE;
    bool stored = padlayout_save(u->vid, u->pid, s_sx[slot].iface, own ? s_sx[slot].core : -1, map64);
    logf_("pad set-up for %04X:%04X%s %s", u->vid, u->pid, own ? " (this core)" : "", stored ? "saved" : "NOT saved");
    if (!stored) return USB_SAVE_FAILED; /* the live mapping stays as it was */
    return kept(apply_model(slot, map64, own ? PADLAYOUT_CORE : PADLAYOUT_DEFAULT));
}

/* Use the original descriptor, even when the saved pad cannot navigate.
 * Store blanks for the other actions so they stay free after reconnect. */
usb_save_t usb_setup_basics(int slot)
{
    usb_slot_t pad;
    if (!usb_slot_get(slot, &pad) || !pad.can_setup || pad.core != PADLAYOUT_MENU_CORE ||
        pad.layout == PADLAYOUT_CORE) return USB_SAVE_FAILED;
    uint8_t map[64] = {0};
    for (int bit = USB_PAD_UP; bit <= USB_PAD_B; ++bit) {
        const uint8_t *entry = s_sx[slot].automap + 4 * bit;
        if (!(entry[0] & 0x80)) return USB_SAVE_FAILED;
        memcpy(map + 4 * bit, entry, 4);
    }
    return usb_setup_save(slot, map);
}

/* Automatic layout: this core's own layout becomes the descriptor's map (it
 * stays this core's); without one, the default is deleted. */
usb_save_t usb_setup_forget(int slot)
{
    if (!slot_ok(slot)) return USB_SAVE_FAILED;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    if (s_sx[slot].layout == PADLAYOUT_CORE) {
        bool stored = padlayout_save(u->vid, u->pid, s_sx[slot].iface, s_sx[slot].core, s_sx[slot].automap);
        logf_("pad set-up for %04X:%04X (this core): automatic %s", u->vid, u->pid, stored ? "saved" : "NOT saved");
        return stored ? kept(apply_model(slot, NULL, PADLAYOUT_CORE)) : USB_SAVE_FAILED;
    }
    bool gone = padlayout_erase(u->vid, u->pid, s_sx[slot].iface, -1);
    logf_("pad set-up for %04X:%04X %s", u->vid, u->pid, gone ? "cleared" : "NOT cleared");
    return gone ? kept(apply_model(slot, NULL, PADLAYOUT_AUTO)) : USB_SAVE_FAILED;
}

/* A layout for the running core only, starting from the one in use now. */
usb_save_t usb_core_layout_new(int slot)
{
    if (!slot_ok(slot) || !core_ok(slot)) return USB_SAVE_FAILED;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    uint8_t m[64];
    if (!usb_read_map(slot, m)) return USB_SAVE_FAILED;
    bool stored = padlayout_save(u->vid, u->pid, s_sx[slot].iface, s_sx[slot].core, m);
    logf_("pad set-up for %04X:%04X: core 0x%02X's own %s", u->vid, u->pid, s_sx[slot].core & 0xFF, stored ? "saved" : "NOT saved");
    return stored ? kept(apply_model(slot, m, PADLAYOUT_CORE)) : USB_SAVE_FAILED;
}

/* Back to the default: the running core's own layout is deleted, and the
 * default (or, without one, the automatic layout) applies again. */
usb_save_t usb_core_layout_drop(int slot)
{
    if (!slot_ok(slot) || !core_ok(slot)) return USB_SAVE_FAILED;
    const udev_t *u = &s_dev[s_slot_dev[slot]];
    bool gone = padlayout_erase(u->vid, u->pid, s_sx[slot].iface, s_sx[slot].core);
    logf_("pad set-up for %04X:%04X: core 0x%02X's own %s", u->vid, u->pid, s_sx[slot].core & 0xFF, gone ? "deleted" : "NOT deleted");
    if (!gone) return USB_SAVE_FAILED;
    uint8_t m[64];
    int layout = padlayout_load(u->vid, u->pid, s_sx[slot].iface, -1, m);
    if (layout != PADLAYOUT_AUTO) map_migrate(&s_sx[slot], m);
    return kept(apply_model(slot, layout == PADLAYOUT_AUTO ? NULL : m, layout));
}

static int32_t field_val(const rfield_t *f, const uint8_t *r)
{
    uint32_t v = 0;
    for (int b = 0; b < f->size; b++) {
        int pos = f->off + b;
        if (r[pos / 8] >> (pos % 8) & 1) v |= 1u << b;
    }
    if (f->lmin < 0 && f->size < 32 && (v >> (f->size - 1) & 1)) v |= ~0u << f->size;
    return (int32_t)v;
}

/* Which control of 'slot' moved between 'base' (at rest) and 'cur'? Returns a
 * score (0 = nothing; buttons beat hats beat axes) and fills a map entry.
 * 'loose' finds smaller movements (used to wait until everything is let go). */
int usb_learn(int slot, const uint8_t *base, const uint8_t *cur, bool loose, uint8_t *e)
{
    if (slot < 0 || slot > 3) return 0;
    const slotx_t *x = &s_sx[slot];
    int best = 0;
    for (int i = 0; i < x->nf; i++) {
        const rfield_t *f = &x->f[i];
        int32_t vb = field_val(f, base), vc = field_val(f, cur);
        if (vb == vc) continue;
        int score = 0;
        uint8_t m[4] = {0};
        if (f->size == 1) {
            if (vc && !vb) score = 100;
            m[0] = 0x80 | f->off / 8, m[1] = 0, m[2] = f->off % 8;
        } else if (f->hat) {
            bool in_b = vb >= f->lmin && vb <= f->lmax, in_c = vc >= f->lmin && vc <= f->lmax;
            if (!in_b && in_c) score = 90;
            else if (loose) score = 1;
            int n = f->lmax - f->lmin + 1, lv = vc - f->lmin, mask = 0;
            for (int d = -1; d <= 1; d++) {
                if (n != 8 && d) continue; /* 8-way hats: diagonals count too */
                int raw = (lv + d + n) % n + f->lmin;
                if (raw >= 0 && raw < 8) mask |= 1 << raw;
            }
            m[0] = 0x80 | f->off / 8, m[1] = 3, m[2] = f->off % 8, m[3] = mask;
            if (f->size == 8 && f->off % 8 == 0) {
                /* whole-byte hat (SHIELD: null 0x80): mode 3 only sees a nibble, so mode 7
                 * (byte < 8, same mask); map_write converts it for older USB blocks */
                m[1] = 7, m[2] = 0;
            } else if (f->size > 4 || (f->off % 8) + 4 > 8)
                score = 0; /* not a nibble the fabric can read */
        } else {
            int64_t range = (int64_t)f->lmax - f->lmin;
            if (range <= 0) range = f->size >= 31 ? 0x7FFFFFFF : (1LL << f->size) - 1;
            int64_t dv = (int64_t)vc - vb;
            if (dv < 0) dv = -dv;
            int pct = (int)(dv * 100 / range);
            if (pct >= (loose ? 20 : 40)) score = 40 + pct / 4;
            int tb = (f->off + f->size - 1) / 8;
            if (f->lmin < 0) {
                int sb = (int8_t)base[tb], sc = (int8_t)cur[tb];
                m[1] = sc < sb ? 4 : 5, m[2] = (uint8_t)(int8_t)((sb + sc) / 2);
            } else {
                int ub = base[tb], uc = cur[tb];
                m[1] = uc < ub ? 1 : 2, m[2] = (uint8_t)((ub + uc) / 2);
            }
            m[0] = 0x80 | tb;
        }
        if (score > best) {
            best = score;
            if (e) memcpy(e, m, 4);
        }
    }
    return best;
}

/* A map entry in words: "button 3", "D-pad up", "L stick left", "trigger", "-". */
void usb_describe(int slot, const uint8_t *e, char *out, size_t n)
{
    static const char *dir8[8] = {"up", "up-right", "right", "down-right", "down", "down-left", "left", "up-left"};
    snprintf(out, n, "-");
    if (slot < 0 || slot > 3 || !(e[0] & 0x80)) return;
    const slotx_t *x = &s_sx[slot];
    int byte = e[0] & 0x3F, mode = e[1] & 0xF;
    int nb = 0;
    for (int i = 0; i < x->nf; i++) {
        const rfield_t *f = &x->f[i];
        if (f->size == 1) nb++;
        if (mode == 0 && f->size == 1 && f->off == byte * 8 + e[2]) {
            snprintf(out, n, "button %d", nb);
            return;
        }
        if (f->hat && f->off / 8 == byte) {
            int v = -1;
            if (mode == 6) v = e[2];
            else if (mode == 1 && e[2] == 1) v = 0;
            else if (mode == 3 || mode == 7)
                for (int k = 0; k < 8; k++)
                    if ((e[3] >> k & 1) && (e[3] >> ((k + 7) % 8) & 1) && (e[3] >> ((k + 1) % 8) & 1)) v = k;
            if ((mode == 3 || mode == 7) && v < 0)
                for (int k = 0; k < 8; k++)
                    if (e[3] >> k & 1) v = k;
            int dn = f->lmax - f->lmin + 1 == 4 && v >= 0 ? v * 2 : v; /* 4-way hats */
            snprintf(out, n, "D-pad %s", dn >= 0 && dn < 8 ? dir8[dn] : "?");
            return;
        }
        if (f->size > 1 && !f->hat && (f->off + f->size - 1) / 8 == byte && mode >= 1 && mode <= 5) {
            bool lo = mode == 1 || mode == 4;
            switch (f->ax) {
            case AX_LX: snprintf(out, n, "L stick %s", lo ? "left" : "right"); break;
            case AX_LY: snprintf(out, n, "L stick %s", lo ? "up" : "down"); break;
            case AX_RX: snprintf(out, n, "R stick %s", lo ? "left" : "right"); break;
            case AX_RY: snprintf(out, n, "R stick %s", lo ? "up" : "down"); break;
            case AX_TRIGL: snprintf(out, n, "L trigger"); break;
            case AX_TRIGR: snprintf(out, n, "R trigger"); break;
            case AX_RRX: snprintf(out, n, "axis Rx %s", lo ? "-" : "+"); break;
            case AX_RRY: snprintf(out, n, "axis Ry %s", lo ? "-" : "+"); break;
            default: snprintf(out, n, "axis %d %s", f->off / 8, lo ? "-" : "+"); break;
            }
            return;
        }
    }
    snprintf(out, n, "byte %d", byte);
}
