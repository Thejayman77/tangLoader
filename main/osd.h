#pragma once
#include <stdbool.h>
#include <stdint.h>

/* In-game menu (fabric/osd, docs/OSD.md). Call inside an ops session. */
typedef enum { OSD_NONE, OSD_RESET, OSD_EXIT, OSD_SAVE_EXIT, OSD_WORK, OSD_CLEARHS } osd_action_t; /* OSD_CLEARHS: Clear high scores */

bool osd_present(void);                          /* the running core has an in-game menu */
bool osd_open(const char *core, const char *rom); /* pause + show */
void osd_close(void);                            /* resume */
bool osd_is_open(void);
bool osd_can_capture(void); /* main OSD, paused on the game frame */
void osd_forget(void);                           /* the core went away */
osd_action_t osd_service(bool hotkey_again);     /* one poll: input + redraw */
/* After the session, when osd_service returned OSD_WORK: the save-state
 * screens' card work (scan, preview, save, load). */
void osd_work(const char *rom);
bool osd_has_work(void);
void osd_save_exit_failed(void); /* keep the game paused for retry */

/* console testing: presses (pad bits) for the next poll; open = the hotkey */
void osd_inject(uint16_t bits, bool open);
bool osd_take_open(void);
void osd_dump(void); /* the window as text on the console */

bool osd_linux_boot(unsigned percent);
void osd_sd_watch(void);
bool osd_sd_active(void);
osd_action_t osd_sd_tick(osd_action_t act);
