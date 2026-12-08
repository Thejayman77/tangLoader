/* Save-state previews: the handshake with the core (statepv.h). */
#include "statepv.h"

stpv_io_t stpv_io;

bool stpv_wait(int mask, int want)
{
    if (!stpv_io.rd8) return false; /* no register access set up */
    for (int i = 0; i < 50; i++) {
        int st = stpv_io.rd8(R_PV_ST);
        if (st >= 0 && (st & mask) == want) return true;
        stpv_io.pause();
    }
    return false;
}

bool stpv_release(void)
{
    if (!stpv_io.wr8) return false;
    stpv_io.wr8(R_PV_CTL, 0);
    return stpv_wait(PV_ACQUIRING | PV_ACQUIRED | PV_SWITCHING, 0);
}

bool stpv_acquire(void)
{
    if (!stpv_io.rd8) return false;
    int st = stpv_io.rd8(R_PV_ST);
    if (st >= 0 && (st & PV_ACQUIRED)) return true;
    if (stpv_io.wr8(R_PV_CTL, 1) && stpv_wait(PV_ACQUIRING | PV_ACQUIRED, PV_ACQUIRED)) return true;
    stpv_release(); /* every failure gives the buffers back */
    return false;
}

/* The command is always sent: besides switching back it clears the core's
 * dropped-byte flag, so the next upload is judged on its own bytes only. */
bool stpv_show_game(void)
{
    if (!stpv_io.rd8) return false;
    int st = stpv_io.rd8(R_PV_ST);
    if (st < 0 || !(st & PV_ACQUIRED)) return false;
    stpv_io.wr8(R_PV_CTL, 2);
    return stpv_wait(PV_WRITABLE | PV_DROPPED, PV_WRITABLE);
}
