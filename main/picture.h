#pragma once
#include <stdbool.h>

/* Picture options of the running core (core register 0xB00; docs/OSD.md):
 * bit 0 = fill 4:3 (NES: instead of 8:7), bit 1 = sharp (nearest) instead of
 * smooth, bit 2 = stretch to the full width (over bit 0), bit 3 = hide the
 * overscan. Saved in NVS per core id. All calls inside an ops session. */
#define PIC_43 0x1
#define PIC_SHARP 0x2
#define PIC_WIDE 0x4
#define PIC_HIDE_OS 0x8 /* bit 3: overscan hidden (NES: the 8-pixel border black on all four sides) */

void picture_service(int core_id); /* menu poll, game cores: apply the saved choice */
bool picture_present(void);        /* the running core has the register */
int picture_get(void);
void picture_set(int v);           /* apply now and save for this core */
