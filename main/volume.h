#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Master volume (fabric/audio, core register 0x800; docs/AUDIO.md).
 * 0 mute, 24 unity, 31 = +14 dB; 2 dB per step. Saved in NVS. */
void volume_init(void);
int volume_get(void);
void volume_label(char *text, size_t size);
void volume_set(int level);       /* save; pushed to the running core on the next poll */
void volume_service(void);        /* inside an ops session with the shell present */

/* Output bit mask: speaker = 1, HDMI = 2, both = 3. */
int audio_route_get(void);
bool audio_route_set(int route);
const char *audio_route_name(int route);
bool audio_route_supported(void);
int audio_route_applied(void); /* zero until a capable core confirms the route */

bool audio_seamless_get(void);
bool audio_seamless_set(bool enabled);
bool audio_seamless_supported(void);
int audio_seamless_applied(void); /* -1 when unconfirmed */
