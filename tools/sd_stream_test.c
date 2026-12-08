/* Real sd.c: bounded stop recovery, including a lost FPGA during background IO.
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined
 * -I tools/stubs -I main -ffunction-sections -fdata-sections
 * tools/sd_stream_test.c -Wl,-dead_strip -o /tmp/sd_stream_test */
#include <assert.h>
#include "esp_timer.h"
static int64_t now_us;
static int64_t test_time(void) { return now_us += 100000; }
#define esp_timer_get_time test_time
#include "../main/sd.c"
static int transfers, mode;
bool shell_cmd(uint8_t op, uint32_t arg, uint32_t *resp)
{
    (void)arg;
    if (resp) *resp = 0;
    if (op == SH_SD_RDBLK) return mode != 4;
    if (op != SH_SPI_XFER) return true;
    transfers++;
    assert(transfers < 40); /* old 100000-retry loop fails here */
    if (mode == 3 && transfers == 17) { if (resp) *resp = 4 << 8; return true; }
    if (transfers >= 18) {
        if (mode == 1) return false;
        if (resp) *resp = (mode == 2 ? 0 : 0xFF) << 8;
    }
    return true;
}
int main(void)
{
    for (mode = 0; mode <= 4; mode++) {
        transfers = 0; now_us = 0;
        assert(sd_stream(100, 2, 0) == (mode == 0));
        if (mode == 1) assert(transfers == 18);
        if (mode == 2) assert(now_us <= 1200000);
        if (mode == 3) assert(transfers == 17);
    }
    puts("PASS: stream success, lost transport, busy timeout, failed stop, failed block");
}
