/* usb_jtag: Tang Nano 20K BL616 app at flash 0x40000 (USB-instead-of-JTAG
 * bridge; see README.md). Sipeed's Partner firmware at 0x0 starts it when no
 * USB host is seen at power-up; the tangLoader controller starts its USB host
 * late and finds this app as a vendor-class device. The BL616 drives the
 * FPGA's JTAG itself (GPIO10 TCK, GPIO12 TDI, GPIO14 TDO, GPIO16 TMS).
 *
 * Constraints found on the bench: the factory Partner does not start
 * images of ~76 KB or more (keep this app small, no RTOS); the USB driver
 * shares one FIFO per endpoint number (OUT 0x01, IN 0x82); the driver is only
 * used from its own callbacks.
 *
 * Protocol history (current v8, see README.md; v3: XFER_EXIT2 continuation, INFO attached,
 * release on bus reset; v4: SD_CMD, SD_READ, SHELL_REPEAT, two batches in
 * flight, bit-bang loops in RAM; v5: leaner user scan, STATS; v6: batches run
 * in the main loop, user-scan phases timed from the edge write; v7: pin
 * ownership atomic with bus reset, batches stop at a reset). A batch is length(2, little endian) + ops,
 * at most 4096 bytes in all; the device collects OUT packets until the whole
 * batch is in (at full speed the driver ends a read at every packet), runs the
 * ops in order and answers with one IN transfer: status byte (0 ok, else the
 * failing op code) + captured bytes.
 * The ops are the primitives of main/jtag.h, so the host's gowin.c,
 * spiflash.c and shell.c run unchanged on top of a batching transport.
 * SHELL_CMD also runs a whole shell command (with its busy polling) here.
 */
#include "../../main/usbjtag_stream.h"
#include "bflb_gpio.h"
#include "bflb_mtimer.h"
#include "board.h"
#include "usbd_core.h"
#include "hardware/gpio_reg.h"
#include "hardware/usb_v2_reg.h"
#include "bflb_clock.h"
#include "bl616_glb.h"
#include "bl616_hbn.h"

#define OUT_EP 0x01
#define IN_EP  0x82
#define USBD_VID 0x4A53 /* "JS"; the S3 matches the bridge by its handshake, not this ID */
#define USBD_PID 0x544C /* "TL" */
#define MPS 512
#define BUF 4096
#define USB_CONFIG_SIZE (9 + 9 + 7 + 7)

#define TCK 10
#define TDI 12
#define TDO 14
#define TMS 16

enum {
    OP_NOP = 0x00, OP_PING = 0x01, OP_RESET = 0x02, OP_IR = 0x03, OP_DR32 = 0x04,
    OP_IDLE = 0x05, OP_STREAM_BEGIN = 0x06, OP_STREAM = 0x07, OP_XFER_EXIT2 = 0x08,
    OP_SCAN_FAST = 0x09, OP_SET_DELAY = 0x0A, OP_SET_USER_NS = 0x0B, OP_RELEASE = 0x0C,
    OP_ATTACH = 0x0D, OP_INFO = 0x0E, OP_SHELL_CMD = 0x0F, OP_SPEED = 0x10, OP_SD_CMD = 0x11, OP_SD_READ = 0x12, OP_SHELL_REPEAT = 0x13, OP_STATS = 0x14,
};

/* ---------------- pins ---------------- */

#define REG(off) (*(volatile uint32_t *)(glb + (off)))
#define PIN_HI(p) (REG(GLB_GPIO_CFG138_OFFSET) = 1u << (p))
#define PIN_LO(p) (REG(GLB_GPIO_CFG140_OFFSET) = 1u << (p))
#define TDO_IN() ((REG(GLB_GPIO_CFG0_OFFSET + (TDO << 2)) >> 28) & 1)

static struct bflb_device_s *gpio;
static uintptr_t glb; /* GLB base, from the gpio device */
static volatile bool attached;
static volatile uint32_t session;  /* bumped by bus reset/disconnect: a batch that straddles it stops */
static uint32_t releases; /* bus resets/disconnects that released driven lines */
/* OP_STATS: where the time goes (cycles); read-and-clear */
static uint32_t st_batches, st_out_cbs, st_run_cyc, st_wait_in, st_pend_max;
static uint32_t fast_delay;           /* loop count per phase, TAP moves, streams, exit2 */
static uint32_t user_cyc, cyc_per_us; /* shell scans: minimum cycles per phase */

static inline uint32_t cycles(void)
{
    uint32_t c;
    __asm__ volatile("csrr %0, mcycle" : "=r"(c));
    return c;
}

/* Pin ownership changes are atomic with respect to a bus reset (review
 * of v6): attach() configures the outputs only if the batch's session is
 * still current, with interrupts off, so a reset can never land between the
 * pin setup and 'attached'; the reset handler always releases. */
static bool attach(uint32_t gen)
{
    uintptr_t f = bflb_irq_save();
    if (gen != session) {
        bflb_irq_restore(f);
        return false;
    }
    bflb_gpio_init(gpio, TCK, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TDI, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TMS, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TDO, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN);
    PIN_LO(TCK);
    PIN_HI(TMS);
    attached = true;
    bflb_irq_restore(f);
    return true;
}

static void release(void)
{
    static const uint8_t pins[] = { TCK, TDI, TDO, TMS };
    uintptr_t f = bflb_irq_save();
    for (unsigned i = 0; i < sizeof pins; i++) bflb_gpio_init(gpio, pins[i], GPIO_INPUT | GPIO_FLOAT | GPIO_SMT_EN);
    attached = false;
    bflb_irq_restore(f);
}

static inline void phase(void)
{
    for (volatile uint32_t i = 0; i < fast_delay; i++) {
    }
}

/* One TCK cycle (TAP moves): TMS/TDI set, TDO read before the rising edge. */
ATTR_TCM_SECTION __attribute__((noinline)) static int clock_bit(int tms, int tdi)
{
    if (tms) PIN_HI(TMS); else PIN_LO(TMS);
    if (tdi) PIN_HI(TDI); else PIN_LO(TDI);
    phase();
    int tdo = TDO_IN();
    PIN_HI(TCK);
    phase();
    PIN_LO(TCK);
    return tdo;
}

static void jtag_reset(void)
{
    for (int i = 0; i < 6; i++) clock_bit(1, 1);
    clock_bit(0, 1);
}

static uint32_t shift32(uint32_t out, int bits)
{
    uint32_t in = 0;
    for (int i = 0; i < bits; i++) in |= (uint32_t)clock_bit(i == bits - 1, (out >> i) & 1) << i;
    clock_bit(1, 1); /* Exit1 -> Update */
    clock_bit(0, 1); /* -> Run-Test/Idle */
    return in;
}

static void shift_ir(uint32_t ir, int bits)
{
    clock_bit(1, 1); clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1); /* RTI -> Shift-IR */
    shift32(ir, bits);
}

static uint32_t shift_dr(uint32_t out, int bits)
{
    clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1); /* RTI -> Shift-DR */
    return shift32(out, bits);
}

static inline void fast_bit(int tdi)
{
    if (tdi) PIN_HI(TDI); else PIN_LO(TDI);
    phase();
    PIN_HI(TCK);
    phase();
    PIN_LO(TCK);
}

/* Delay 0: two or three register writes per bit. TDI changes together with
 * the falling TCK edge (the FPGA samples on the rising one). */
ATTR_TCM_SECTION __attribute__((noinline)) static void stream_fast(const uint8_t *d, uint32_t n)
{
    volatile uint32_t *set = &REG(GLB_GPIO_CFG138_OFFSET), *clr = &REG(GLB_GPIO_CFG140_OFFSET);
    const uint32_t tck = 1u << TCK, tdi = 1u << TDI;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = d[i];
        for (int k = 7; k >= 0; k--) {
            if ((b >> k) & 1) {
                *clr = tck;
                *set = tdi;
            } else {
                *clr = tck | tdi;
            }
            *set = tck;
        }
    }
    *clr = tck;
}

/* Bitstream DR write, MSB first; Shift-DR entered by STREAM_BEGIN. */
ATTR_TCM_SECTION __attribute__((noinline)) static void stream(const uint8_t *d, uint32_t n, bool last)
{
    PIN_LO(TMS);
    uint32_t full = last && n ? n - 1 : n;
    if (!fast_delay)
        stream_fast(d, full);
    else
        for (uint32_t i = 0; i < full; i++) {
            uint8_t b = d[i];
            for (int k = 7; k >= 0; k--) fast_bit((b >> k) & 1);
        }
    if (last && n) {
        uint8_t b = d[n - 1];
        for (int k = 7; k >= 1; k--) fast_bit((b >> k) & 1);
        clock_bit(1, b & 1); /* -> Exit1-DR */
        clock_bit(1, 1);     /* -> Update-DR */
        clock_bit(0, 1);     /* -> Run-Test/Idle */
    }
}

/* GW2A SPI pass-through scan entered via Exit2-DR, MSB first both ways.
 * One SPI transaction may span several pieces (and batches): 'enter' only on
 * the first, 'leave' only on the last; in between the TAP waits in Shift-DR
 * with TCK low, which holds the SPI transaction open. */
ATTR_TCM_SECTION __attribute__((noinline)) static void xfer_exit2(const uint8_t *tx, uint8_t *rx, uint32_t n, bool enter, bool leave)
{
    if (enter) { clock_bit(1, 1); clock_bit(0, 1); clock_bit(1, 1); clock_bit(0, 1); clock_bit(1, 1); clock_bit(0, 1); }
    PIN_LO(TMS);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = tx[i], in = 0;
        for (int k = 7; k >= 0; k--) {
            int bit = (b >> k) & 1;
            if (leave && i == n - 1 && k == 0) { in |= (uint8_t)clock_bit(1, bit); break; }
            if (bit) PIN_HI(TDI); else PIN_LO(TDI);
            phase();
            in |= (uint8_t)(TDO_IN() << k);
            PIN_HI(TCK);
            phase();
            PIN_LO(TCK);
        }
        if (rx) rx[i] = in;
    }
    if (leave) {
        clock_bit(1, 1);
        clock_bit(0, 1);
    }
}

/* Shell scan timing counts from the last TCK edge, so pin-write overhead is
 * part of each phase instead of being added to it (bench 5: a 512-byte shell
 * buffer read took 4.6 ms where 4096 bits x 600 ns is 2.5 ms). */
static uint32_t t_edge;
static inline void from_edge(void)
{
    while (cycles() - t_edge < user_cyc) {
    }
}

/* GW_JTAG user-register scan, LSB first; both phases of every TCK cycle
 * >= user_ns, timed from the last TCK edge. The shell oversamples TCK in the
 * fabric and filters it, so every edge of a user scan (TAP moves and the last
 * data bit included) must be slow; a full-speed edge shifted the menu core's
 * shell by one bit (bench 1). TMS and TDI are written only when they change:
 * each GPIO register access is slow enough that writing both on every bit
 * stretched a 600 ns bit to ~900 ns (bench 8). */
ATTR_TCM_SECTION __attribute__((noinline)) static void scan_fast(const uint8_t *tx, uint8_t *rx, uint32_t nbits)
{
    static const uint8_t head[3][2] = { { 1, 1 }, { 0, 1 }, { 0, 1 } }; /* RTI -> Select-DR -> Capture -> Shift */
    int cur_tms = -1, cur_tdi = -1;
    if (rx) memset(rx, 0, (nbits + 7) / 8);
    t_edge = cycles(); /* TCK has been low since the last op: start a full low phase */
    for (uint32_t i = 0; i < nbits + 5; i++) {
        int tms, tdi;
        if (i < 3) {
            tms = head[i][0], tdi = head[i][1];
        } else if (i < nbits + 3) {
            uint32_t k = i - 3;
            tms = k == nbits - 1;              /* last data bit -> Exit1-DR */
            tdi = (tx[k >> 3] >> (k & 7)) & 1;
        } else {
            tms = i == nbits + 3;              /* Exit1 -> Update -> Run-Test/Idle */
            tdi = 1;
        }
        if (tms != cur_tms) { if (tms) PIN_HI(TMS); else PIN_LO(TMS); cur_tms = tms; }
        if (tdi != cur_tdi) { if (tdi) PIN_HI(TDI); else PIN_LO(TDI); cur_tdi = tdi; }
        from_edge();                           /* low phase */
        int tdo = TDO_IN();
        t_edge = cycles();                     /* timed from the edge write's issue: both edges */
        PIN_HI(TCK);                           /* see the same write latency, so the pin still */
        from_edge();                           /* gets >= user_ns per phase (bench 9) */
        t_edge = cycles();
        PIN_LO(TCK);
        if (rx && tdo && i >= 3 && i < nbits + 3) rx[(i - 3) >> 3] |= (uint8_t)(1u << ((i - 3) & 7));
    }
    from_edge(); /* full low phase before whatever comes next */
}

/* One shell command run locally (docs/SHELL.md): ER1 (IR 0x42) scan of
 * op<<24|arg, then scans of 0 until the busy bit clears or the timeout.
 * Same sequence as main/shell.c shell_cmd(), minus its host round trips. */
ATTR_TCM_SECTION __attribute__((noinline)) static uint32_t shell_word(uint32_t w)
{
    uint8_t tx[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) }, rx[4];
    scan_fast(tx, rx, 32);
    return rx[0] | rx[1] << 8 | rx[2] << 16 | (uint32_t)rx[3] << 24;
}

ATTR_TCM_SECTION __attribute__((noinline)) static uint32_t shell_cmd(uint32_t word, uint32_t timeout_ms, uint32_t *polls)
{
    shift_ir(0x42, 8);
    shell_word(word);
    uint32_t t0 = (uint32_t)bflb_mtimer_get_time_ms(), r, n = 0;
    do {
        r = shell_word(0);
        n++;
    } while ((r & 1) && (uint32_t)bflb_mtimer_get_time_ms() - t0 < timeout_ms);
    *polls = n;
    return r;
}

/* shell_cmd() with main/shell.c's verdict: false on busy after the timeout or
 * a reply for another op (both a session fault there: *fault), or the error
 * bit. */
static bool shell_ok(uint32_t word, uint32_t timeout_ms, uint32_t *resp, bool *fault)
{
    uint32_t polls, r = shell_cmd(word, timeout_ms, &polls);
    uint8_t op = word >> 24;
    *resp = r;
    if ((r & 1) || (op != 0 && ((r >> 4) & 0xF) != (op & 0xF))) {
        *fault = true;
        return false;
    }
    return !(r & 2);
}

/* main/sd.c xfer() and sd_cmd(), run here: one SPI byte through SH_SPI_XFER;
 * a command frame and its R1 (-1 = none or failure). */
static int sd_x(uint8_t out, bool *fault)
{
    uint32_t r;
    return shell_ok(0x11u << 24 | out, 2000, &r, fault) ? (int)((r >> 8) & 0xFF) : -1;
}

static int sd_cmd_local(uint8_t cmd, uint32_t arg, uint8_t crc, bool *fault)
{
    if (sd_x(0xFF, fault) < 0) return -1;
    const uint8_t f[6] = { (uint8_t)(0x40 | cmd), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8),
                           (uint8_t)arg, crc };
    for (int i = 0; i < 6; i++)
        if (sd_x(f[i], fault) < 0) return -1;
    if (cmd == 12 && sd_x(0xFF, fault) < 0) return -1; /* stuff byte */
    for (int i = 0; i < 10; i++) {
        int r = sd_x(0xFF, fault);
        if (r < 0) return -1;
        if (!(r & 0x80)) return r;
    }
    return -1;
}

/* A constant run needs only the clock edges after the data pin is set. */
ATTR_TCM_SECTION static void stream_fill(uint8_t value, unsigned n)
{
    PIN_LO(TCK);
    if (value) PIN_HI(TDI); else PIN_LO(TDI);
    if (fast_delay) {
        while (n--)
            for (unsigned bit = 0; bit < 8; bit++) fast_bit(value != 0);
        return;
    }
    while (n--) {
        #pragma GCC unroll 8
        for (unsigned bit = 0; bit < 8; bit++) {
            PIN_HI(TCK);
            PIN_LO(TCK);
        }
    }
}

static void packed_stream(const uint8_t *p, const uint8_t *end, bool last, uint32_t gen)
{
    PIN_LO(TMS);
    while (p < end && session == gen) {
        uint8_t token = *p++;
        unsigned n = usbjtag_span(token);
        if (token < 128) {
            stream(p, n, last && p + n == end);
            p += n;
        } else {
            uint8_t value = token < 192 ? 0 : 255;
            bool finish = last && p == end;
            stream_fill(value, n - finish);
            if (finish) stream(&value, 1, true);
        }
    }
}

/* ---------------- batch interpreter ---------------- */

/* Two receive and two reply buffers: the host may have two batches in
 * flight, so the next one arrives while this one runs. */
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t rx_buf[2][BUF];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t tx_buf[2][BUF];
static uint8_t zeros[BUF];
static volatile int speed_request = -1; /* OP_SPEED: 1 full speed, 0 high speed; done in main() */

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* Runs one batch; returns the reply length in tx. */
/* status 0xFD: a bus reset arrived while the batch ran; it stopped there. */
static uint32_t run_batch(const uint8_t *p, uint32_t n, uint8_t *tx, uint32_t gen)
{
    const uint8_t *end = p + n;
    uint8_t *out = tx + 1, *out_end = tx + BUF;
    uint8_t status = 0;
#define NEED(k) do { if ((uint32_t)(end - p) < (k)) goto bad; } while (0)
#define ROOM(k) do { if ((uint32_t)(out_end - out) < (k)) goto bad; } while (0)
    while (p < end) {
        if (session != gen) {
            tx[0] = 0xFD;
            return (uint32_t)(out - tx);
        }
        uint8_t op = *p++;
        status = op;
        if (op != OP_NOP && op != OP_PING && op != OP_INFO && op != OP_ATTACH && op != OP_SET_DELAY &&
            op != OP_SET_USER_NS && op != OP_SPEED && op != OP_RELEASE && !attached)
            goto bad;
        switch (op) {
        case OP_NOP: break;
        case OP_PING:
            ROOM(8);
            memcpy(out, "TLB1", 4); put32(out + 4, (uint32_t)bflb_mtimer_get_time_ms()); out += 8;
            break;
        case OP_INFO:
            ROOM(24);
            put32(out, 8); put32(out + 4, BUF); put32(out + 8, fast_delay); put32(out + 12, cyc_per_us);
            put32(out + 16, attached | releases << 8); put32(out + 20, (uint32_t)bflb_mtimer_get_time_ms()); out += 24;
            break;
        case OP_RESET: jtag_reset(); break;
        case OP_IR: NEED(5); shift_ir(get32(p + 1), p[0]); p += 5; break;
        case OP_DR32:
            NEED(5); ROOM(4);
            put32(out, shift_dr(get32(p + 1), p[0])); out += 4; p += 5;
            break;
        case OP_IDLE: { NEED(2); uint16_t k = get16(p); p += 2; while (k--) clock_bit(0, 1); break; }
        case OP_STREAM_BEGIN: clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1); break;
        case OP_STREAM: {
            NEED(3); uint8_t fl = p[0]; uint16_t k = get16(p + 1); p += 3;
            NEED(k); stream(p, k, fl & 1); p += k;
            break;
        }
        case USBJTAG_PACKED_OP: {
            NEED(5);
            uint8_t flags = p[0];
            unsigned expanded = get16(p + 1), size = get16(p + 3);
            p += 5;
            NEED(size);
            if (flags > 1 || !usbjtag_packed_valid(p, size, expanded)) goto bad;
            packed_stream(p, p + size, flags, gen);
            p += size;
            break;
        }
        case OP_XFER_EXIT2: {
            NEED(3); uint8_t fl = p[0]; uint16_t k = get16(p + 1); p += 3;
            NEED(k);
            if (fl & 1) ROOM(k);
            /* flags: bit0 capture, bit1 continuation (no entry), bit2 more follows (no exit) */
            xfer_exit2(p, (fl & 1) ? out : NULL, k, !(fl & 2), !(fl & 4));
            if (fl & 1) out += k;
            p += k;
            break;
        }
        case OP_SCAN_FAST: {
            NEED(3); uint8_t fl = p[0]; uint16_t bits = get16(p + 1); p += 3;
            uint32_t k = (bits + 7u) / 8u;
            const uint8_t *tx = zeros;
            if (fl & 2) { NEED(k); tx = p; p += k; }  /* bit1: tx data present */
            else if (k > BUF) goto bad;
            if (fl & 1) ROOM(k);
            scan_fast(tx, (fl & 1) ? out : NULL, bits);
            if (fl & 1) out += k;
            break;
        }
        case OP_SET_DELAY: NEED(2); fast_delay = get16(p); p += 2; break;
        case OP_SET_USER_NS: {
            NEED(2); uint32_t ns = get16(p); p += 2;
            if (ns < 50) ns = 50;
            user_cyc = ns * cyc_per_us / 1000;
            break;
        }
        case OP_SHELL_CMD: { /* word(4) timeout_ms(2) -> resp(4) polls(4) */
            NEED(6); ROOM(8);
            uint32_t polls, r = shell_cmd(get32(p), get16(p + 4), &polls);
            put32(out, r); put32(out + 4, polls); out += 8; p += 6;
            break;
        }
        case OP_SD_CMD: { /* cmd(1) arg(4) crc(1) -> r1(2, signed) fault(1) */
            NEED(6); ROOM(3);
            bool fault = false;
            int r1 = sd_cmd_local(p[0], get32(p + 1), p[5], &fault);
            out[0] = (uint8_t)r1; out[1] = (uint8_t)(r1 >> 8); out[2] = fault; out += 3; p += 6;
            break;
        }
        case OP_SD_READ: { /* addr(4) -> r1(2) rdblk resp(4) fault(1) ok(1) data(512) */
            NEED(4); ROOM(520);
            bool fault = false, ok = false;
            uint32_t resp = 0, tmp;
            int r1 = sd_cmd_local(17, get32(p), 0xFF, &fault);
            if (r1 == 0 && shell_ok(0x12u << 24, 2000, &resp, &fault) && shell_ok(0x13u << 24, 2000, &tmp, &fault)) {
                shift_ir(0x43, 8);
                scan_fast(zeros, out + 8, 4096);
                ok = true;
            } else {
                memset(out + 8, 0, 512);
            }
            out[0] = (uint8_t)r1; out[1] = (uint8_t)(r1 >> 8); put32(out + 2, resp); out[6] = fault; out[7] = ok;
            out += 520; p += 4;
            break;
        }
        case OP_SHELL_REPEAT: { /* word(4) count(2) timeout(2) -> done(2) last resp(4) fault(1) */
            NEED(8); ROOM(7);
            uint32_t word = get32(p), resp = 0;
            uint16_t count = get16(p + 4), tmo = get16(p + 6), done = 0;
            bool fault = false;
            while (done < count && shell_ok(word, tmo, &resp, &fault)) done++;
            out[0] = (uint8_t)done; out[1] = (uint8_t)(done >> 8); put32(out + 2, resp); out[6] = fault;
            out += 7; p += 8;
            break;
        }
        case OP_STATS: /* -> batches, OUT callbacks, run time us, replies that waited for IN, 0 (4 each) */
            ROOM(20);
            put32(out, st_batches); put32(out + 4, st_out_cbs); put32(out + 8, st_run_cyc / cyc_per_us);
            put32(out + 12, st_wait_in); put32(out + 16, 0); out += 20;
            st_batches = st_out_cbs = st_run_cyc = st_wait_in = 0;
            break;
        case OP_SPEED: NEED(1); speed_request = p[0] ? 1 : 0; p += 1; break; /* after the reply */
        case OP_RELEASE: release(); break;
        case OP_ATTACH: if (!attach(gen)) { tx[0] = 0xFD; return (uint32_t)(out - tx); } break;
        default: goto bad;
        }
    }
    tx[0] = 0;
    return (uint32_t)(out - tx);
bad:
    tx[0] = status ? status : 0xFF;
    return (uint32_t)(out - tx);
#undef NEED
#undef ROOM
}

/* ---------------- USB ---------------- */

static const uint8_t device_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, USBD_VID, USBD_PID, 0x0100, 0x01)
};
static const uint8_t config_descriptor[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 100),
    USB_INTERFACE_DESCRIPTOR_INIT(0x00, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x02),
    USB_ENDPOINT_DESCRIPTOR_INIT(OUT_EP, USB_ENDPOINT_TYPE_BULK, MPS, 0x00),
    USB_ENDPOINT_DESCRIPTOR_INIT(IN_EP, USB_ENDPOINT_TYPE_BULK, MPS, 0x00),
};
static const uint8_t config_descriptor_fs[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 100),
    USB_INTERFACE_DESCRIPTOR_INIT(0x00, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x02),
    USB_ENDPOINT_DESCRIPTOR_INIT(OUT_EP, USB_ENDPOINT_TYPE_BULK, 64, 0x00),
    USB_ENDPOINT_DESCRIPTOR_INIT(IN_EP, USB_ENDPOINT_TYPE_BULK, 64, 0x00),
};
static uint32_t in_mps = MPS;
static const uint8_t device_quality_descriptor[] = {
    0x0a, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00,
};
static const char *string_descriptors[] = {
    (const char[]){ 0x09, 0x04 }, "tangLoader", "tangLoader BL616 USB-JTAG", "0001",
};
static const uint8_t *dev_cb(uint8_t speed) { return device_descriptor; }
/* Full speed (an ESP32-S3 host, or the P4 forced to full speed) needs 64-byte
 * bulk packets. */
static const uint8_t *cfg_cb(uint8_t speed)
{
    in_mps = speed == USB_SPEED_HIGH ? MPS : 64;
    return speed == USB_SPEED_HIGH ? config_descriptor : config_descriptor_fs;
}
static const uint8_t *qual_cb(uint8_t speed) { return device_quality_descriptor; }
static const char *str_cb(uint8_t speed, uint8_t index) { return index < 4 ? string_descriptors[index] : NULL; }
static const struct usb_descriptor desc = {
    .device_descriptor_callback = dev_cb,
    .config_descriptor_callback = cfg_cb,
    .device_quality_descriptor_callback = qual_cb,
    .string_descriptor_callback = str_cb,
};

/* Batches run in the main loop, not in the USB interrupt: at full speed the
 * driver completes a read per 64-byte packet, and while a batch ran inside
 * the interrupt no packets were taken, so the next batch could not arrive
 * during the JTAG work (bench 9: 59 callbacks per batch, nothing overlapped).
 * The interrupt only collects packets; driver calls from the main loop run
 * with interrupts off. */
static uint32_t rx_got;
static uint8_t rx_cur;                 /* receive buffer being filled */
static bool rx_armed;                  /* a read is armed into rx_buf[rx_cur] */
static volatile uint32_t ready_len[2]; /* complete batch waiting in rx_buf[i] (length incl. header) */
static volatile int ready_order[2], ready_n; /* FIFO of ready buffers */
static bool in_busy;                   /* an IN transfer (reply or ZLP) is on the wire */
static int pend_len = -1, pend_buf;    /* a finished reply waiting for the IN endpoint */

static void send_reply(int b, uint32_t len) /* interrupts off or in the interrupt */
{
    if (in_busy) {
        st_wait_in++;
        pend_buf = b;
        pend_len = (int)len;
    } else {
        in_busy = true;
        usbd_ep_start_write(0, IN_EP, tx_buf[b], len);
    }
}

/* Arm the next read into the other buffer if it is free (interrupts off or
 * in the interrupt). */
static void arm_next(void)
{
    if (rx_armed) return;
    if (ready_len[rx_cur]) return;     /* still queued or running */
    rx_got = 0;
    rx_armed = true;
    usbd_ep_start_read(0, OUT_EP, rx_buf[rx_cur], BUF);
}

static void bulk_out(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    uint8_t *rb = rx_buf[rx_cur];
    st_out_cbs++;
    rx_got += nbytes;
    uint32_t want = rx_got >= 2 ? 2u + get16(rb) : BUF;
    if (want > BUF) {                  /* not a batch header: report and resync */
        tx_buf[rx_cur][0] = 0xFE;
        rx_got = 0;
        send_reply(rx_cur, 1);
        usbd_ep_start_read(0, OUT_EP, rb, BUF);
    } else if (rx_got >= want) {
        ready_len[rx_cur] = want;
        ready_order[ready_n++] = rx_cur;
        rx_cur ^= 1;
        rx_armed = false;
        arm_next();                    /* the next batch can arrive while this one runs */
    } else {
        usbd_ep_start_read(0, OUT_EP, rb + rx_got, BUF - rx_got);
    }
}

static void bulk_in(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    if (nbytes && nbytes % in_mps == 0) {
        usbd_ep_start_write(0, IN_EP, NULL, 0); /* end the transfer */
    } else if (pend_len >= 0) {
        int len = pend_len;
        pend_len = -1;
        usbd_ep_start_write(0, IN_EP, tx_buf[pend_buf], (uint32_t)len);
    } else {
        in_busy = false;
    }
}

/* Main loop: run the oldest ready batch, then reply and free its buffer. */
static void service_batches(void)
{
    uintptr_t f = bflb_irq_save(); /* claim: queue, length and session read together */
    if (!ready_n) {
        bflb_irq_restore(f);
        return;
    }
    int b = ready_order[0];
    uint32_t want = ready_len[b], gen = session;
    bflb_irq_restore(f);
    uint32_t c0 = cycles();
    uint32_t len = run_batch(rx_buf[b] + 2, want - 2, tx_buf[b], gen);
    st_run_cyc += cycles() - c0;
    st_batches++;
    f = bflb_irq_save();
    if (gen != session) { /* the host went away while it ran: its queue is gone */
        bflb_irq_restore(f);
        return;
    }
    ready_order[0] = ready_order[1];
    ready_n--;
    ready_len[b] = 0;
    send_reply(b, len);
    arm_next();
    bflb_irq_restore(f);
}

static struct usbd_endpoint out_ep = { .ep_addr = OUT_EP, .ep_cb = bulk_out };
static struct usbd_endpoint in_ep = { .ep_addr = IN_EP, .ep_cb = bulk_in };
static struct usbd_interface intf;

static void usbd_event_handler(uint8_t busid, uint8_t event)
{
    if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_SUSPEND) {
        /* The host went away or restarted: never keep driving the FPGA's JTAG
         * lines, and drop any half-received batch. */
        session++;              /* first: a running batch stops at its next op */
        bool was = attached;
        release();              /* always, also after an interrupted ATTACH */
        if (was) releases++;
        rx_got = 0;
        rx_cur = 0;
        rx_armed = false;
        ready_n = 0;
        ready_len[0] = ready_len[1] = 0;
        in_busy = false;
        pend_len = -1;
    }
    if (event == USBD_EVENT_CONFIGURED) {
        session++;
        rx_got = 0;
        rx_cur = 0;
        ready_n = 0;
        ready_len[0] = ready_len[1] = 0;
        in_busy = false;
        pend_len = -1;
        rx_armed = true;
        usbd_ep_start_read(0, OUT_EP, rx_buf[0], BUF);
    }
}

/* Lean replacement for the SDK's board_init(): only the clocks this app
 * needs. board_init() also brings console, heap, banners and printf with
 * double math (~10 KB) into an image that must stay under ~64 KB. Runs from
 * RAM (clock section) because it retunes the system clock. */
static void ATTR_CLOCK_SECTION __attribute__((noinline)) lean_clock_init(void)
{
    GLB_Power_On_XTAL_And_PLL_CLK(GLB_XTAL_40M, GLB_PLL_WIFIPLL);
    GLB_Set_MCU_System_CLK(GLB_MCU_SYS_CLK_TOP_WIFIPLL_320M);
    HBN_Set_MCU_XCLK_Sel(HBN_MCU_XCLK_XTAL);
    CPU_Set_MTimer_CLK(ENABLE, BL_MTIMER_SOURCE_CLOCK_MCU_XCLK, 40 - 1); /* XCLK 40 MHz -> 1 MHz */
}

static void lean_init(void)
{
    uintptr_t flag = bflb_irq_save();
    lean_clock_init();
    PERIPHERAL_CLOCK_USB_ENABLE();
    GLB_Set_USB_CLK_From_WIFIPLL(1);
    bflb_irq_initialize();
    bflb_irq_restore(flag);
}

int main(void)
{
#ifdef USE_BOARD_INIT
    board_init();
#else
    lean_init();
#endif
    gpio = bflb_device_get_by_name("gpio");
    glb = gpio->reg_base;
    release(); /* lines stay free until the host attaches */

    uint32_t c0 = cycles(), t0 = (uint32_t)bflb_mtimer_get_time_us();
    while ((uint32_t)bflb_mtimer_get_time_us() - t0 < 10000) {
    }
    cyc_per_us = (cycles() - c0) / 10000;
    user_cyc = cyc_per_us; /* 1000 ns until the host sets it */

    usbd_desc_register(0, &desc);
    usbd_add_interface(0, &intf);
    usbd_add_endpoint(0, &out_ep);
    usbd_add_endpoint(0, &in_ep);
    usbd_initialize(0, 0x20072000, usbd_event_handler);
    for (;;) {
        service_batches();
        if (speed_request >= 0) {
            /* Re-attach at the requested speed: drop the pull-up, set or clear
             * force-full-speed, attach again. The host sees a replug; at full
             * speed the 64-byte descriptors apply (bench: S3-like link). */
            int fs = speed_request;
            speed_request = -1;
            bflb_mtimer_delay_ms(20); /* let the reply go out */
            volatile uint32_t *ctl = (volatile uint32_t *)(0x20072000 + USB_DEV_CTL_OFFSET);
            volatile uint32_t *phy = (volatile uint32_t *)(0x20072000 + USB_PHY_TST_OFFSET);
            *phy |= USB_UNPLUG;
            bflb_mtimer_delay_ms(200);
            if (fs) *ctl |= USB_FORCE_FS; else *ctl &= ~USB_FORCE_FS;
            *phy &= ~USB_UNPLUG;
        }
    }
}
