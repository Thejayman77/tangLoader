/* Real shell.c with a simulated TAP reset to IDCODE during a transfer.
 * Build with the same host flags as sd_stream_test.c. */
#include <assert.h>
#include "esp_timer.h"
static int64_t now_us;
static int64_t test_time(void) { return now_us += 600000; }
#define esp_timer_get_time test_time
#include "../main/shell.c"
static int scans, faults, mode;
static uint32_t command;
void ops_session_fault(void) { faults++; }
void jtag_set_user_ns(uint32_t ns) { (void)ns; }
const jtag_accel_t *jtag_accel(void) { return NULL; } /* direct JTAG */
void jtag_shift_ir(uint32_t ir, int bits) { (void)ir; (void)bits; }
void jtag_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int bits)
{
    (void)bits;
    scans++;
    if (tx[3]) command = tx[3];
    uint32_t r = mode == 1 ? 0x81B : mode == 2 ? 0x70 :
                 ((command & 15) << 4) | (mode == 3 ? SH_RESP_ERR : 0);
    for (int i = 0; i < 4; i++) rx[i] = (uint8_t)(r >> (8 * i));
}
int main(void)
{
    uint32_t r;
    shell_reset_state(); mode = 1;
    assert(!shell_cmd(SH_SPI_XFER, 0xFF, &r));
    assert(r == 0x81B && faults == 1);
    int before = scans;
    for (int i = 0; i < 10; i++) assert(!shell_cmd(SH_SPI_XFER, 0xFF, &r));
    assert(scans == before && faults == 1 && r == 0);
    shell_reset_state(); mode = 0;
    assert(shell_cmd(SH_SPI_XFER, 0xFF, &r));
    shell_reset_state(); mode = 2;
    assert(!shell_cmd(SH_SPI_XFER, 0xFF, &r) && faults == 2);
    shell_reset_state(); mode = 3;
    assert(!shell_cmd(SH_SPI_XFER, 0xFF, &r) && faults == 2);
    mode = 0;
    assert(shell_cmd(SH_SPI_XFER, 0xFF, &r));
    puts("PASS: IDCODE timeout latches once, next session recovers, card errors do not poison link");
}
