/* host test stub (tools/usbjtag_test.c): binary semaphores as counters, no blocking */
#pragma once
#include <stdlib.h>
typedef int *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateBinary(void) { return calloc(1, sizeof(int)); }
static inline int xSemaphoreTake(SemaphoreHandle_t s, int t) { (void)t; if (*s) { *s = 0; return 1; } return 0; }
static inline int xSemaphoreGive(SemaphoreHandle_t s) { *s = 1; return 1; }
static inline void vSemaphoreDelete(SemaphoreHandle_t s) { free(s); }
