#pragma once
/* Save-state previews: the handshake with the core (tangLoaderAtari2600
 * docs/STATES.md section 12.2). Commands on 0xD12 answer at once; what
 * waits for a screen frame boundary shows in 0xD13, polled here with a
 * bounded timeout. Register access goes through stpv_io so the host test
 * (tools/state3_test.c) can run these against a simulated core. */
#include <stdbool.h>

#define R_PV_CTL 0xD12
#define R_PV_ST 0xD13
enum { PV_ACQUIRING = 1, PV_ACQUIRED = 2, PV_SHOWN = 4, PV_SWITCHING = 8, PV_WRITABLE = 16, PV_DROPPED = 32 };

typedef struct {
    int (*rd8)(unsigned addr);           /* -1 on error */
    bool (*wr8)(unsigned addr, unsigned v);
    void (*pause)(void);                 /* a few milliseconds */
} stpv_io_t;
extern stpv_io_t stpv_io;

bool stpv_wait(int mask, int want);      /* (status & mask) == want within ~50 polls */
bool stpv_release(void);                 /* back to the game's frame, roles unpinned */
bool stpv_acquire(void);                 /* hold the picture on screen; a failure releases */
bool stpv_show_game(void);               /* the game's frame on screen, P writable, the
                                            dropped flag of the last upload cleared */
