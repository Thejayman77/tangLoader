#pragma once
#include <stdbool.h>

/* Turbo rate of the running core (core register 0xB01; docs/OSD.md):
 * 0 off, 1 = 10, 2 = 15, 3 = 30 presses a second (frame-locked). Saved in NVS
 * per core id. All calls inside an ops session. */
void turbo_service(int core_id); /* menu poll, game cores: apply the saved choice */
bool turbo_present(void);
int turbo_get(void);
void turbo_set(int v);
const char *turbo_name(int v);
