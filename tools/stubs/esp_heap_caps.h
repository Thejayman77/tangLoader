/* host test stub (tools/sysrom_test.c) */
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 0
static inline void *heap_caps_malloc(size_t n, int c) { (void)c; return malloc(n); }
static inline void *heap_caps_calloc(size_t n, size_t s, int c) { (void)c; return calloc(n, s); }
