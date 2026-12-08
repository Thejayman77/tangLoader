/* Exercise real ops.c session/reconnect paths with simulated time, pins and lock.
 * cc -std=c11 -Wall -Wextra -I tools/stubs -I main -ffunction-sections
 * -fdata-sections tools/ops_reconnect_test.c -Wl,-dead_strip -o /tmp/ops_reconnect_test
 * (Linux linker: use --gc-sections instead of -dead_strip.) */
#include <assert.h>
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "nvs.h"
static int64_t now_us = 1;
static int64_t test_time(void) { return now_us; }
#define esp_timer_get_time test_time
#define pdTRUE 1
static int lock_ok = 1;
#undef xSemaphoreTake
#define xSemaphoreTake(m,t) ((void)(m),(void)(t),lock_ok)
/* Unused NVS operations are discarded along with their callers at link time. */
esp_err_t nvs_set_i32(nvs_handle_t, const char *, int32_t);
esp_err_t nvs_set_u32(nvs_handle_t, const char *, uint32_t);
esp_err_t nvs_get_i32(nvs_handle_t, const char *, int32_t *);
esp_err_t nvs_get_u32(nvs_handle_t, const char *, uint32_t *);
#include "../main/ops.c"
static bool safe = true;
static int attaches;
bool probe_lines(bool verbose) { (void)verbose; return safe; }
void jtag_attach(void) { attaches++; }
void jtag_release(void) { }
void jtag_reset(void) { }
int main(void)
{
    char msg[160];
    ops_init();
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end();
    assert(ops_generation()==0 && attaches==1);
    /* Losing the lock is not a target power loss. */
    now_us+=600000; lock_ok=0;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==0);
    lock_ok=1; safe=false;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==1);
    assert(attaches==1); /* never drive a failed probe */
    now_us+=600000;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==1);
    safe=true;
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end();
    assert(ops_generation()==1 && attaches==2);
    now_us+=600000; safe=false;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==2);
    puts("PASS: outage invalidates FPGA caches once; busy lock does not; unsafe probe never attaches");
}
