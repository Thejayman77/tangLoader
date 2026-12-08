/* host test stub (tools/save_test.c) */
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 0
static inline void *heap_caps_malloc(size_t n, int c) { (void)c; return malloc(n); }
static inline void heap_caps_free(void *p) { free(p); }
