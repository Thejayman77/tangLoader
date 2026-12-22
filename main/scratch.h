#pragma once
/* CPU-only workspaces. Keep stacks, DMA buffers and cache-off data internal.
 * The S3 linker reserves these in PSRAM at boot, without heap fragmentation. */
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define TL_SCRATCH EXT_RAM_BSS_ATTR
#else
#define TL_SCRATCH
#endif
