/* cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -I main
 * tools/probe_policy_test.c -o /tmp/probe_policy_test && /tmp/probe_policy_test */
#include <assert.h>
#include <stdio.h>
#include "probe_policy.h"

int main(void)
{
    /* Actual stuck-board measurements: no S3 output conflicts, but the old
     * check rejected the FPGA's TDO at 116-123 mV. */
    assert(!probe_blocks_attach(false, 330));   /* TCK pulldown */
    assert(!probe_blocks_attach(false, 1350));  /* TMS */
    assert(!probe_blocks_attach(false, 1353));  /* TDI */
    for (int delta = -3300; delta <= 3300; delta++) {
        assert(!probe_blocks_attach(true, delta));
        /* Preserve rejection of both driven and uncertain S3 output pins,
         * including negative ADC deltas and the threshold boundary. */
        assert(probe_blocks_attach(false, delta) == (delta < 150));
    }
    puts("PASS: observed power-cycle case; TDO input-only; driven/uncertain output protection retained");
}
