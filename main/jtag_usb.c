/* USB transport for main/jtag.h (jtag_usb_backend): the BL616 usb_jtag app (protocol v4+,
 * bl616/usb_jtag/main.c, docs/USB_JTAG.md) runs the primitives. Writes are
 * queued into one batch; anything that needs data back sends the batch and
 * waits for its reply. With pipelining on, a batch without captures (bitstream
 * pieces) does not wait: up to two are in flight, so USB transfer overlaps the
 * BL616's JTAG work. ju_accel() offers the BL616's shell/SD operations.
 */
#include "usbjtag_stream.h"
#include "jtag_usb.h"
#include "jtag.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"

#define BUF 4096
#define QMAX 4093 /* ops per batch: 2-byte length header + ops + maybe one pad NOP <= 4096 */

enum {
    OP_NOP = 0x00, OP_PING = 0x01, OP_RESET = 0x02, OP_IR = 0x03, OP_DR32 = 0x04,
    OP_IDLE = 0x05, OP_STREAM_BEGIN = 0x06, OP_STREAM = 0x07, OP_XFER_EXIT2 = 0x08,
    OP_SCAN_FAST = 0x09, OP_SET_DELAY = 0x0A, OP_SET_USER_NS = 0x0B, OP_RELEASE = 0x0C,
    OP_ATTACH = 0x0D, OP_INFO = 0x0E, OP_SHELL_CMD = 0x0F, OP_SPEED = 0x10, OP_SD_CMD = 0x11,
    OP_SD_READ = 0x12, OP_SHELL_REPEAT = 0x13, OP_STATS = 0x14,
};

typedef struct {
    usb_transfer_t *out, *in;
    int expect;    /* reply bytes expected (status + captures) */
    bool caps;     /* this batch's reply fills s_cap[] */
    int64_t t0;
} slot_t;
static slot_t s_slot[2];
static int s_head, s_nout; /* oldest batch in flight, batches in flight */
static bool s_pipeline = true, s_accel_on = true;
static uint8_t s_q[BUF];
static int s_qlen;
static struct { uint8_t *dst; uint16_t len; } s_cap[128];
static int s_ncap, s_caplen;
static bool s_ok = true;
/* Who drives the FPGA's JTAG lines (Codex review of v6): released only once
 * the BL616 acknowledged RELEASE or a bus reset made it release. */
enum { LINES_RELEASED, LINES_ATTACHED, LINES_UNKNOWN };
static int s_lines = LINES_UNKNOWN;
/* A batch reached the BL616 but its reply was not read (or read short): the
 * next reply may belong to it, so an acknowledgement cannot be trusted until
 * a bus reset starts a fresh session (Codex review of v7). */
static bool s_desync;
static int s_inject;   /* bench: 1 = link marked failed, 2 = also the next batch fails */
static int s_delay;
static uint32_t s_user_ns = 1000;
static usbjtag_stats_t s_st;
static uint32_t s_open_info[6];
static bool s_wrong_signature;
bool usbjtag_wrong_signature(void) { return s_wrong_signature; }
static uint32_t s_abort_after; /* bench: restart the P4 after this many batches (0 = off) */

static void cb(usb_transfer_t *t) { xSemaphoreGive((SemaphoreHandle_t)t->context); }

/* Transfers the host stack never handed back (no completion even after an
 * endpoint flush): never freed or reused, and each keeps its own completion
 * semaphore, so a late callback can only signal that abandoned semaphore
 * (Codex review of a3bcb2d). A session holds at most 4 transfers; open
 * refuses when the list could not take another session's worth. */
#define STUCK_MAX 8
static usb_transfer_t *s_stuck[STUCK_MAX];
static int s_nstuck;
static bool is_stuck(usb_transfer_t *t)
{
    for (int i = 0; i < s_nstuck; i++)
        if (s_stuck[i] == t) return true;
    return false;
}

/* Wait for a submitted transfer. One that times out is still owned by the
 * host stack: halt and flush its endpoint so it completes (cancelled) now, not
 * later into a reused transfer, then clear the endpoint. */
static int wait_xfer(usb_transfer_t *t)
{
    SemaphoreHandle_t sem = t->context;
    if (xSemaphoreTake(sem, pdMS_TO_TICKS(4000)) != pdTRUE) {
        usb_host_endpoint_halt(t->device_handle, t->bEndpointAddress);
        usb_host_endpoint_flush(t->device_handle, t->bEndpointAddress);
        bool came = xSemaphoreTake(sem, pdMS_TO_TICKS(1000)) == pdTRUE;
        usb_host_endpoint_clear(t->device_handle, t->bEndpointAddress);
        printf("usbjtag: transfer on 0x%02x timed out; %s\n", t->bEndpointAddress,
               came ? "cancelled" : "NO completion after flush");
        if (!came) s_stuck[s_nstuck++] = t; /* room guaranteed by usbjtag_open() */
        s_desync = true; /* whatever it carried, its reply is not in hand */
        return came ? -2 : -4;
    }
    return t->status == USB_TRANSFER_STATUS_COMPLETED ? t->actual_num_bytes : -3;
}

static bool submit(usb_transfer_t *t, int len)
{
    t->num_bytes = len;
    t->callback = cb;
    t->timeout_ms = 3000;
    return usb_host_transfer_submit(t) == ESP_OK;
}

void usbjtag_abort_after(uint32_t batches) { s_abort_after = batches; }
void usbjtag_set_pipeline(bool on) { s_pipeline = on; }
void usbjtag_set_accel(bool on) { s_accel_on = on; }

/* A transfer and its own completion semaphore live and die together. */
static bool alloc_xfer(usb_transfer_t **t, usb_device_handle_t dev, uint8_t ep)
{
    if (usb_host_transfer_alloc(BUF, 0, t) != ESP_OK) {
        *t = NULL;
        return false;
    }
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    if (!sem) {
        usb_host_transfer_free(*t);
        *t = NULL;
        return false;
    }
    (*t)->context = sem;
    (*t)->device_handle = dev;
    (*t)->bEndpointAddress = ep;
    return true;
}

static void free_xfer(usb_transfer_t **t)
{
    if (!*t) return;
    if (!is_stuck(*t)) { /* an abandoned one keeps both, forever */
        vSemaphoreDelete((SemaphoreHandle_t)(*t)->context);
        usb_host_transfer_free(*t);
    }
    *t = NULL;
}

static void complete_oldest(void);
void usbjtag_close(void)
{
    while (s_nout) complete_oldest(); /* never free a transfer the host stack still owns */
    for (int i = 0; i < 2; i++) {
        free_xfer(&s_slot[i].out);
        free_xfer(&s_slot[i].in);
    }
}

/* Fails (and cleans up) unless the first INFO answers: a session starts with
 * a working link and known line ownership, or not at all. */
bool usbjtag_open(usb_device_handle_t dev)
{
    s_wrong_signature = false;
    usbjtag_close(); /* fresh transfers and semaphores every session; may itself abandon one */
    if (s_nstuck > STUCK_MAX - 4) { /* checked after the close (Codex review of 36f2008) */
        printf("usbjtag: %d abandoned transfers held; no new session\n", s_nstuck);
        return false;
    }
    for (int i = 0; i < 2; i++) {
        if (!alloc_xfer(&s_slot[i].out, dev, 0x01) || !alloc_xfer(&s_slot[i].in, dev, 0x82)) {
            usbjtag_close();
            return false;
        }
    }
    s_head = s_nout = 0;
    s_qlen = s_ncap = s_caplen = 0;
    s_ok = true;
    s_desync = false; /* a new device session (enumeration began with a bus reset) */
    s_lines = LINES_UNKNOWN;
    /* Handshake: PING must answer "TLB1" before anything else is sent. */
    bool ping = usbjtag_ping(NULL);
    if (!ping || !usbjtag_info(s_open_info)) {
        /* Only a complete, in-step PING reply with different magic rules
         * out the bridge. A timeout or lost INFO leaves ownership unknown. */
        s_wrong_signature = !ping && s_ok;
        printf("usbjtag: no INFO from the BL616; session not opened\n");
        usbjtag_close();
        return false;
    }
    s_lines = (s_open_info[4] & 1) ? LINES_ATTACHED : LINES_RELEASED;
    return true;
}

/* The INFO of the handshake that opened this session (version, buffer, delay,
 * cycles/us, attached | releases << 8, uptime ms). */
void usbjtag_open_info(uint32_t info[6]) { memcpy(info, s_open_info, sizeof s_open_info); }

int usbjtag_abandoned(void) { return s_nstuck; }

bool usbjtag_ok(void) { return s_ok; }
/* A desynchronized link stays failed until a new session (usbjtag_open). */
void usbjtag_clear_error(void)
{
    if (!s_desync) s_ok = true;
}
void usbjtag_stats(usbjtag_stats_t *st) { *st = s_st; }
void usbjtag_stats_reset(void) { memset(&s_st, 0, sizeof s_st); }

/* Failure is sticky until usbjtag_clear_error()/usbjtag_open(): later batches
 * are not sent, so an operation never continues on a broken link. Capture
 * buffers of failed batches get 0x00, never stale data; for the SPI flash
 * tail check 0x00 reads as "not erased", so a failure refuses an erase. */
static void poison(void)
{
    for (int i = 0; i < s_ncap; i++) memset(s_cap[i].dst, 0x00, s_cap[i].len);
    s_ncap = s_caplen = 0;
}

/* Finish the oldest batch in flight: its reply, status, captures. */
static void complete_oldest(void)
{
    slot_t *sl = &s_slot[s_head];
    int r = wait_xfer(sl->in);
    int64_t dt = esp_timer_get_time() - sl->t0;
    s_st.us_total += dt;
    if (dt > s_st.us_max) s_st.us_max = dt;
    bool ok = r >= 1 && sl->in->data_buffer[0] == 0 && r == sl->expect;
    /* A BL616 error reply is in step: status + the captures made before the
     * failing op, so never longer than expected. Anything else (lost,
     * cancelled, longer than possible, short without an error status) is not. */
    bool error_reply = r >= 1 && sl->in->data_buffer[0] != 0 && r <= sl->expect;
    if (!ok && !error_reply) s_desync = true;
    if (!ok) {
        if (s_ok)
            printf("usbjtag: batch failed (in %d, status 0x%02x, expected %d)\n", r,
                   r >= 1 ? sl->in->data_buffer[0] : 0, sl->expect);
        s_ok = false;
        if (sl->caps) poison();
    } else if (sl->caps && !s_ok) {
        poison(); /* an earlier batch in flight failed: this data must not be used */
    } else if (sl->caps) {
        const uint8_t *p = sl->in->data_buffer + 1;
        for (int i = 0; i < s_ncap; i++) {
            memcpy(s_cap[i].dst, p, s_cap[i].len);
            p += s_cap[i].len;
        }
        s_ncap = s_caplen = 0;
    }
    s_head ^= 1;
    s_nout--;
}

static void drain(void)
{
    while (s_nout) complete_oldest();
}

/* Send the queued ops as one batch. Batches with captures, and every batch
 * when pipelining is off, are waited for (with everything before them). */
static bool is_open(void) { return s_slot[0].out != NULL; }

static void send_batch(void)
{
    if (!is_open()) { /* no bridge session: nothing can be sent */
        s_ok = false;
        poison();
        s_qlen = 0;
        return;
    }
    if (s_nout == 2) complete_oldest();
    if (!s_ok) {
        poison();
        s_qlen = 0;
        return;
    }
    if (s_abort_after && s_st.batches + 1 >= s_abort_after) {
        printf("usbjtag: ABORT TEST: restarting the P4 in the middle of an operation\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
    }
    if ((s_qlen + 2) % 64 == 0) s_q[s_qlen++] = OP_NOP; /* never a whole number of packets */
    slot_t *sl = &s_slot[(s_head + s_nout) & 1];
    sl->t0 = esp_timer_get_time();
    sl->out->data_buffer[0] = s_qlen;
    sl->out->data_buffer[1] = s_qlen >> 8;
    memcpy(sl->out->data_buffer + 2, s_q, s_qlen);
    sl->expect = 1 + s_caplen;
    sl->caps = s_ncap > 0;
    s_st.batches++;
    s_st.bytes_out += s_qlen + 2;
    int len = s_qlen + 2;
    s_qlen = 0;
    int n = submit(sl->out, len) ? wait_xfer(sl->out) : -1;
    if (n != len || !submit(sl->in, BUF)) {
        printf("usbjtag: batch of %d bytes not sent (out %d)\n", len, n);
        if (n != -1) s_desync = true; /* some or all of it may have reached the BL616 */
        s_ok = false;
        if (sl->caps) poison();
        drain();
        return;
    }
    s_nout++;
    if (sl->caps || !s_pipeline) drain();
}

bool usbjtag_flush(void)
{
    if (s_qlen) send_batch();
    drain();
    if (!s_ok) poison();
    return s_ok;
}

/* Room for k more batch bytes and cap more reply bytes, else send first. */
static void need(int k, int cap)
{
    if (s_qlen + k > QMAX - 1 || 1 + s_caplen + cap > BUF || s_ncap >= 128) {
        if (s_ncap) usbjtag_flush();
        else send_batch(); /* no captures: may stay in flight */
    }
}

static void put(uint8_t b) { s_q[s_qlen++] = b; }
static void put16(uint16_t v) { put(v); put(v >> 8); }
static void put32(uint32_t v) { put16(v); put16(v >> 16); }
static void capture(uint8_t *dst, int len)
{
    s_cap[s_ncap].dst = dst;
    s_cap[s_ncap].len = len;
    s_ncap++;
    s_caplen += len;
}

/* ---- jtag.h ---- */

static void ju_attach(void) { need(1, 0); put(OP_ATTACH); s_lines = LINES_ATTACHED; }
bool usbjtag_desync(void) { return s_desync; }

/* Release the lines (Codex reviews of v6 and v7):
 * - healthy link: queued work runs first, RELEASE follows in the same flush;
 * - after a failure: queued work is discarded, RELEASE goes alone and must be
 *   acknowledged; the earlier failure stays sticky (ownership and operation
 *   outcome are separate facts);
 * - replies out of step (s_desync) or no acknowledgement: ownership is
 *   unknown and a bus reset (root port power off/on) makes the BL616
 *   release; the next session's INFO establishes the state. */
static void lines_unknown_reset(void)
{
    s_lines = LINES_UNKNOWN;
    s_ok = false;
    printf("usbjtag: line ownership unknown, resetting the USB port\n");
    usbjtag_port_reset();
}

static void ju_release(void)
{
    if (s_lines == LINES_RELEASED) return;
    if (!is_open()) return; /* no session: the bridge was reset or is gone, and released on that */
    if (s_desync) { /* nothing sent into an out-of-step link */
        lines_unknown_reset();
        return;
    }
    if (s_ok && s_inject < 2) {
        need(1, 0);
        put(OP_RELEASE);
        if (usbjtag_flush()) {
            s_lines = LINES_RELEASED;
            return;
        }
    }
    if (s_desync) {
        lines_unknown_reset();
        return;
    }
    if (s_qlen) { /* work queued after the failure is not sent */
        poison();
        s_qlen = 0;
    }
    s_ok = true;
    if (s_inject >= 2) { /* bench: the RELEASE batch itself fails */
        s_inject = 0;
        s_ok = false;
    } else {
        need(1, 0);
        put(OP_RELEASE);
    }
    if (s_ok && usbjtag_flush() && !s_desync) {
        s_lines = LINES_RELEASED;
        s_ok = false; /* the earlier failure stays sticky */
        return;
    }
    lines_unknown_reset();
}

/* Root port power off; on again once the device is closed (main.c). The
 * lines stay UNKNOWN until a new session's INFO shows them released. */
static volatile bool s_power_on_pending;
void usbjtag_port_reset(void)
{
    esp_err_t e = usb_host_lib_set_root_port_power(false);
    printf("usbjtag: root port power off: %s\n", esp_err_to_name(e));
    s_lines = LINES_UNKNOWN;
    if (e == ESP_OK) s_power_on_pending = true;
}

/* Called by the USB client task when no device is open. */
void usbjtag_port_power_restore(void)
{
    if (!s_power_on_pending) return;
    s_power_on_pending = false;
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_err_t e = usb_host_lib_set_root_port_power(true);
    printf("usbjtag: root port power on: %s\n", esp_err_to_name(e));
}

int usbjtag_lines_state(void) { return s_lines; }
void usbjtag_inject(int mode)
{
    s_inject = mode;
    if (mode >= 1) s_ok = false;
}

/* Bench: send what is queued without waiting for the reply. */
void usbjtag_send_async(void) { if (s_qlen) send_batch(); }
void usbjtag_queue_attach_idle(int idles)
{
    need(1, 0);
    put(OP_ATTACH);
    for (int i = 0; i < idles; i++) {
        need(3, 0);
        put(OP_IDLE); put16(65535);
    }
    need(1, 0);
    put(OP_ATTACH); /* must not run after a reset that arrives during the idles */
}
static bool ju_attached(void) { return s_lines != LINES_RELEASED; }
static void ju_reset(void) { need(1, 0); put(OP_RESET); }

static void ju_shift_ir(uint32_t ir, int bits)
{
    need(6, 0);
    put(OP_IR); put(bits); put32(ir);
}

static uint32_t ju_shift_dr(uint32_t out, int bits)
{
    uint8_t r[4] = {0};
    need(6, 4);
    put(OP_DR32); put(bits); put32(out);
    capture(r, 4);
    usbjtag_flush();
    return r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24;
}

static void ju_idle_clocks(int n)
{
    while (n > 0) {
        int k = n > 65535 ? 65535 : n;
        need(3, 0);
        put(OP_IDLE); put16(k);
        n -= k;
    }
}

static void ju_dr_stream_begin(void) { need(1, 0); put(OP_STREAM_BEGIN); }
static void ju_set_fast_delay(int n) { s_delay = n < 0 ? 0 : n; need(3, 0); put(OP_SET_DELAY); put16(s_delay); }
static int ju_get_fast_delay(void) { return s_delay; }

static void ju_dr_stream(const uint8_t *data, size_t nbytes, bool last)
{
    while (nbytes) {
        need(4 + 256, 0); /* start a new batch rather than send tiny pieces */
        size_t room = QMAX - 1 - s_qlen - 4, k = nbytes < room ? nbytes : room;
        bool end = last && k == nbytes;
        size_t packed = 0;
        if (s_open_info[0] >= 8 && s_delay == 0 && k > 3)
            packed = usbjtag_pack(data, k, s_q + s_qlen + 6, k - 3);
        if (packed) {
            put(USBJTAG_PACKED_OP); put(end); put16(k); put16(packed);
            s_qlen += packed;
        } else {
            put(OP_STREAM); put(end); put16(k);
            memcpy(s_q + s_qlen, data, k);
            s_qlen += k;
        }
        data += k;
        nbytes -= k;
        if (s_qlen >= QMAX - 1 - 260) send_batch(); /* in flight while the next piece is queued */
    }
    if (last) usbjtag_flush();
}

static void ju_set_spi_khz(int khz) { (void)khz; }
static int ju_get_spi_khz(void) { return 0; }

/* One SPI pass-through transaction of any length: pieces that fit a batch,
 * the first entering through Exit2-DR, the last leaving (protocol v3 flags);
 * the BL616 holds the TAP in Shift-DR in between. The flash reader's 4,101-
 * byte transactions (4 + 4096 + 1) need this. */
static void ju_dr_xfer_exit2(const uint8_t *tx, uint8_t *rx, size_t nbytes)
{
    static const uint8_t zeros[BUF];
    size_t done = 0;
    while (done < nbytes) {
        size_t room = QMAX - 1 - s_qlen - 4, rroom = BUF - 1 - s_caplen;
        if (room < 64 || (rx && rroom < 64) || s_ncap >= 128) {
            if (s_ncap) usbjtag_flush();
            else send_batch();
            continue;
        }
        size_t k = nbytes - done;
        if (k > room) k = room;
        if (rx && k > rroom) k = rroom;
        bool first = done == 0, last = done + k == nbytes;
        put(OP_XFER_EXIT2);
        put((rx ? 1 : 0) | (first ? 0 : 2) | (last ? 0 : 4));
        put16(k);
        memcpy(s_q + s_qlen, tx ? tx + done : zeros, k);
        s_qlen += k;
        if (rx) capture(rx + done, k);
        done += k;
    }
    if (rx) usbjtag_flush();
}

static void ju_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int nbits)
{
    int k = (nbits + 7) / 8;
    need(4 + (tx ? k : 0), rx ? k : 0);
    put(OP_SCAN_FAST); put((rx ? 1 : 0) | (tx ? 2 : 0)); put16(nbits);
    if (tx) {
        memcpy(s_q + s_qlen, tx, k);
        s_qlen += k;
    }
    if (rx) {
        capture(rx, k);
        usbjtag_flush();
    }
}

static void ju_set_user_ns(uint32_t ns)
{
    s_user_ns = ns < 50 ? 50 : ns;
    need(3, 0);
    put(OP_SET_USER_NS); put16(s_user_ns > 65535 ? 65535 : s_user_ns);
}
static uint32_t ju_get_user_ns(void) { return s_user_ns; }
static void ju_set_user_noirq(bool on) { (void)on; }
static bool ju_get_user_noirq(void) { return false; }
static uint32_t ju_user_migrations(void) { return 0; }
static void ju_set_drive(int cap) { (void)cap; }
static int ju_get_drive(void) { return 1; }
static void ju_set_user_sync(bool on) { (void)on; }
static bool ju_get_user_sync(void) { return true; }

/* ---- protocol extras ---- */

bool usbjtag_ping(uint32_t *uptime_ms)
{
    uint8_t r[8];
    need(1, 8);
    put(OP_PING);
    capture(r, 8);
    if (!usbjtag_flush() || memcmp(r, "TLB1", 4)) return false;
    if (uptime_ms) *uptime_ms = r[4] | r[5] << 8 | r[6] << 16 | (uint32_t)r[7] << 24;
    return true;
}

bool usbjtag_info(uint32_t info[6])
{
    uint8_t r[24];
    need(1, 24);
    put(OP_INFO);
    capture(r, 24);
    if (!usbjtag_flush()) return false;
    for (int i = 0; i < 6; i++) info[i] = r[4 * i] | r[4 * i + 1] << 8 | r[4 * i + 2] << 16 | (uint32_t)r[4 * i + 3] << 24;
    return true;
}

bool usbjtag_nops(int n)
{
    need(n, 0);
    memset(s_q + s_qlen, OP_NOP, n);
    s_qlen += n;
    return usbjtag_flush();
}

bool usbjtag_shell_cmd(uint8_t op, uint32_t arg, uint32_t *resp, uint32_t *polls)
{
    uint8_t r[8];
    need(7, 8);
    put(OP_SHELL_CMD); put32((uint32_t)op << 24 | (arg & 0xFFFFFF)); put16(2000);
    capture(r, 8);
    if (!usbjtag_flush()) return false;
    uint32_t w = r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24;
    if (resp) *resp = w;
    if (polls) *polls = r[4] | r[5] << 8 | r[6] << 16 | (uint32_t)r[7] << 24;
    return !(w & 1) && !(w & 2) && (op == 0 || ((w >> 4) & 0xF) == (op & 0xF));
}

bool usbjtag_request_speed(bool full_speed)
{
    /* ATTACH first: BL616 builds up to a650382 refuse SPEED while released. */
    need(4, 0);
    put(OP_ATTACH); put(OP_SPEED); put(full_speed ? 1 : 0); put(OP_RELEASE);
    return usbjtag_flush();
}

/* ---- accelerated operations for shell.c / sd.c (jtag.h jtag_accel) ---- */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static bool a_shell_cmd(uint32_t word, uint32_t timeout_ms, uint32_t *resp)
{
    uint8_t r[8];
    need(7, 8);
    put(OP_SHELL_CMD); put32(word); put16(timeout_ms > 65535 ? 65535 : timeout_ms);
    capture(r, 8);
    if (!usbjtag_flush()) return false;
    *resp = le32(r);
    return true;
}

static bool a_sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc, int *r1, bool *fault)
{
    uint8_t r[3];
    need(7, 3);
    put(OP_SD_CMD); put(cmd); put32(arg); put(crc);
    capture(r, 3);
    if (!usbjtag_flush()) return false;
    *r1 = (int16_t)(r[0] | r[1] << 8);
    *fault = r[2] != 0;
    return true;
}

static bool a_sd_read(uint32_t card_addr, uint8_t *buf, int *r1, uint32_t *rdblk_resp, bool *fault, bool *ok)
{
    uint8_t h[8];
    need(5, 520);
    put(OP_SD_READ); put32(card_addr);
    capture(h, 8);
    capture(buf, 512);
    if (!usbjtag_flush()) return false;
    *r1 = (int16_t)(h[0] | h[1] << 8);
    *rdblk_resp = le32(h + 2);
    *fault = h[6] != 0;
    *ok = h[7] != 0;
    return true;
}

static bool a_shell_repeat(uint32_t word, uint16_t count, uint16_t timeout_ms, uint16_t *done, uint32_t *resp,
                           bool *fault)
{
    uint8_t r[7];
    need(9, 7);
    put(OP_SHELL_REPEAT); put32(word); put16(count); put16(timeout_ms);
    capture(r, 7);
    if (!usbjtag_flush()) return false;
    *done = r[0] | r[1] << 8;
    *resp = le32(r + 2);
    *fault = r[6] != 0;
    return true;
}

static const jtag_accel_t s_accel = {
    .shell_cmd = a_shell_cmd, .sd_cmd = a_sd_cmd, .sd_read = a_sd_read, .shell_repeat = a_shell_repeat,
};

static const jtag_accel_t *ju_accel(void) { return s_accel_on ? &s_accel : NULL; }

bool usbjtag_device_stats(uint32_t st[5])
{
    uint8_t r[20];
    need(1, 20);
    put(OP_STATS);
    capture(r, 20);
    if (!usbjtag_flush()) return false;
    for (int i = 0; i < 5; i++) st[i] = le32(r + 4 * i);
    return true;
}

const jtag_backend_t jtag_usb_backend = {
    .name = "usb",
    .attach = ju_attach,
    .release = ju_release,
    .attached = ju_attached,
    .reset = ju_reset,
    .shift_ir = ju_shift_ir,
    .shift_dr = ju_shift_dr,
    .idle_clocks = ju_idle_clocks,
    .dr_stream_begin = ju_dr_stream_begin,
    .set_fast_delay = ju_set_fast_delay,
    .get_fast_delay = ju_get_fast_delay,
    .dr_stream = ju_dr_stream,
    .set_spi_khz = ju_set_spi_khz,
    .get_spi_khz = ju_get_spi_khz,
    .dr_xfer_exit2 = ju_dr_xfer_exit2,
    .dr_scan_fast = ju_dr_scan_fast,
    .set_user_ns = ju_set_user_ns,
    .get_user_ns = ju_get_user_ns,
    .set_user_noirq = ju_set_user_noirq,
    .get_user_noirq = ju_get_user_noirq,
    .user_migrations = ju_user_migrations,
    .set_drive = ju_set_drive,
    .get_drive = ju_get_drive,
    .set_user_sync = ju_set_user_sync,
    .get_user_sync = ju_get_user_sync,
    .accel = ju_accel,
};
