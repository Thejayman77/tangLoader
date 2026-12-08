#pragma once
#include <stdbool.h>
#include <stdint.h>

/* In-game menu (fabric/osd, docs/OSD.md). Call inside an ops session. */
typedef enum { OSD_NONE, OSD_RESET, OSD_EXIT, OSD_WORK, OSD_CLEARHS } osd_action_t; /* OSD_CLEARHS: Clear high scores */

bool osd_present(void);                          /* the running core has an in-game menu */
bool osd_open(const char *core, const char *rom); /* pause + show */
void osd_close(void);                            /* resume */
bool osd_is_open(void);
void osd_forget(void);                           /* the core went away */
osd_action_t osd_service(bool hotkey_again);     /* one poll: input + redraw */
/* After the session, when osd_service returned OSD_WORK: the save-state
 * screens' card work (scan, preview, save, load). */
void osd_work(const char *rom);
bool osd_has_work(void);
/* Open straight into "Continue where you left off?" (the game's automatic
 * state exists); plain menu if the game has no save states. */
bool osd_open_continue(const char *core, const char *rom);
/* After OSD_EXIT: the game has save states, so write the automatic one (the
 * game is still paused) before leaving. */
bool osd_auto_save_wanted(void);

/* console testing: presses (pad bits) for the next poll; open = the hotkey */
void osd_inject(uint16_t bits, bool open);
bool osd_take_open(void);
void osd_dump(void); /* the window as text on the console */
