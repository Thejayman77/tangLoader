/* host test stub (tools/save_test.c): a clock the test moves */
#pragma once
#include <stdint.h>
extern int64_t g_now_us;
static inline int64_t esp_timer_get_time(void) { return g_now_us; }
