#pragma once
#include <stdbool.h>

/* Master volume (fabric/audio, core register 0x800; docs/AUDIO.md).
 * 0 mute, 24 unity, 31 = +14 dB; 2 dB per step. Saved in NVS. */
void volume_init(void);
int volume_get(void);
void volume_set(int level);       /* save; pushed to the running core on the next poll */
void volume_service(void);        /* inside an ops session with the shell present */
