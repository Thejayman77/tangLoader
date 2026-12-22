/* Real shell.c with an accelerated transport (jtag_accel, the USB/BL616 path):
 * the same verdicts and session-fault rules as the scan path, and
 * shell_cmd_repeat in chunks of at most 256.
 * Build with the same host flags as sd_stream_test.c. */
#include <assert.h>
#include <stdio.h>
#include "esp_timer.h"
static int64_t test_time(void) { return 0; }
#define esp_timer_get_time test_time
#include "../main/shell.c"

static int faults, mode, calls, chunks[8], nchunks;
void ops_session_fault(void) { faults++; }
void jtag_set_user_ns(uint32_t ns) { (void)ns; }
void jtag_shift_ir(uint32_t ir, int bits) { (void)ir; (void)bits; assert(0); }
void jtag_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int bits) { (void)tx; (void)rx; (void)bits; assert(0); }

static bool a_cmd(uint32_t word, uint32_t tmo, uint32_t *resp)
{
    (void)tmo;
    calls++;
    uint32_t op = word >> 24;
    if (mode == 1) return false;                        /* transport failed */
    *resp = mode == 2 ? 1 :                             /* still busy */
            mode == 3 ? 0x70 :                          /* answered for another op */
            ((op & 15) << 4) | (mode == 4 ? SH_RESP_ERR : 0);
    return true;
}
static bool a_sd_cmd(uint8_t c, uint32_t a, uint8_t crc, int *r1, bool *f)
{
    (void)c; (void)a; (void)crc;
    *r1 = mode == 5 ? -1 : 0;
    *f = mode == 5;
    return true;
}
static bool a_sd_read(uint32_t a, uint8_t *b, int *r1, uint32_t *r, bool *f, bool *ok)
{
    (void)a; (void)b;
    *r1 = 0, *r = 0, *f = false, *ok = mode != 6;
    return true;
}
static bool a_rep(uint32_t w, uint16_t n, uint16_t t, uint16_t *done, uint32_t *r, bool *f)
{
    (void)w; (void)t;
    chunks[nchunks++] = n;
    *done = mode == 7 && nchunks == 2 ? 10 : n;         /* an error inside the second chunk */
    *r = 0, *f = false;
    return true;
}
static const jtag_accel_t accel = { a_cmd, a_sd_cmd, a_sd_read, a_rep };
const jtag_accel_t *jtag_accel(void) { return &accel; }

static void session(void) { shell_reset_state(); }

int main(void)
{
    uint32_t r;
    session(); mode = 0;
    assert(shell_cmd(SH_STATUS, 0, &r) && faults == 0);
    session(); mode = 4;                                 /* error bit: false, no fault */
    assert(!shell_cmd(SH_STATUS, 0, &r) && faults == 0);
    session(); mode = 1;                                 /* transport failure: fault, latched */
    assert(!shell_cmd(SH_STATUS, 0, &r) && faults == 1);
    calls = 0;
    assert(!shell_cmd(SH_STATUS, 0, &r) && calls == 0 && faults == 1);
    session(); mode = 2;                                 /* busy after the timeout: fault */
    assert(!shell_cmd(SH_STATUS, 0, &r) && faults == 2);
    session(); mode = 3;                                 /* reply for another op: fault */
    assert(!shell_cmd(SH_STATUS, 0, &r) && faults == 3);
    session(); mode = 5;                                 /* SD command fault */
    assert(shell_sd_cmd(17, 0, 0xFF) == -1 && faults == 4);
    session(); mode = 6;                                 /* SD read: card-level failure, no fault */
    uint8_t buf[512]; int r1; uint32_t rr;
    assert(!shell_sd_read_block(0, buf, &r1, &rr) && faults == 4);
    session(); mode = 0; nchunks = 0;                    /* chunks of 256 */
    assert(shell_cmd_repeat(SH_SD_RDBLK, 1, 600, &r) == 600);
    assert(nchunks == 3 && chunks[0] == 256 && chunks[1] == 256 && chunks[2] == 88);
    session(); mode = 7; nchunks = 0;                    /* stops at the failing chunk */
    assert(shell_cmd_repeat(SH_SD_RDBLK, 1, 600, &r) == 266 && nchunks == 2 && faults == 4);
    printf("PASS: accelerated shell verdicts, fault latching, SD faults, repeat chunking\n");
    return 0;
}
