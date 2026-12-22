/* Exercise real ops.c session/reconnect paths with simulated time, pins and lock.
 * cc -std=c11 -Wall -Wextra -I tools/stubs -I main -ffunction-sections
 * -fdata-sections tools/ops_reconnect_test.c -Wl,-dead_strip -o /tmp/ops_reconnect_test
 * (Linux linker: use --gc-sections instead of -dead_strip.) */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
/* Reconnect tests run with idle storage. */
bool journal_pending(void) { return false; }
bool lease_active(void) { return false; }
#define configASSERT assert
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "nvs.h"
static int64_t now_us = 1;
static int64_t test_time(void) { return now_us; }
#define esp_timer_get_time test_time
#define pdTRUE 1
static int lock_ok = 1;
#undef xSemaphoreTake
static int timeout, test_held;
static int test_take(int ms) {
    timeout = ms;
    if (test_held || !lock_ok) { now_us += ms * 1000; return 0; }
    test_held = 1;
    return 1;
}
#undef xSemaphoreGive
#define xSemaphoreTake(m,t) ((void)(m),test_take(t))
#define xSemaphoreGive(m) ((void)(m),assert(test_held),test_held=0)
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
static int releases;
void jtag_release(void) { releases++; }
void jtag_reset(void) { }
/* used by ops_status() */
uint32_t gw_idcode(void) { return 0; }
uint32_t gw_status(void) { return 0; }
uint32_t gw_usercode(void) { return 0; }
void gw_reload(void) { }
bool gw_wait_done(int ms) { (void)ms; return true; }
esp_err_t nvs_open(const char *n, nvs_open_mode_t m, nvs_handle_t *h) { (void)n; (void)m; (void)h; return ESP_FAIL; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_get_i32(nvs_handle_t h, const char *k, int32_t *v) { (void)h; (void)k; (void)v; return ESP_FAIL; }
esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v) { (void)h; (void)k; (void)v; return ESP_FAIL; }
/* link.c stand-ins: the direct path's gate is the line probe (V1 behavior) */
static uint32_t link_gen;
bool link_ready(bool force, char *msg, size_t n) { (void)msg; (void)n; return force || probe_lines(false); }
uint32_t link_generation(void) { return link_gen; }
void link_direct_sample(uint32_t id) { (void)id; }
static int lines_busy;
void link_direct_lines_busy(void) { lines_busy++; }
void link_status(link_status_t *st) { st->active = "direct"; st->state[0] = st->reason[0] = 0; }
const jtag_backend_t *jtag_backend(void) { static const jtag_backend_t b = { .name = "direct" }; return &b; }
static void *other_task(void *arg)
{
    (void)arg;
    assert(ops_session_try(OPS_WEB_WRITE, 0, NULL, 0)==OPS_BUSY);
    return NULL;
}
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
    assert(ops_session_try(OPS_POLL,200,msg,sizeof msg)==OPS_BUS && ops_bus_lost());
    lock_ok=0;
    assert(ops_session_try(OPS_POLL,200,msg,sizeof msg)==OPS_BUSY && timeout==200);
    assert(ops_bus_lost() && ops_generation()==1 && !ops_busy());
    assert(!ops_menu_reserve(OPS_ART) && timeout==0);
    assert(!ops_session_begin(msg,sizeof msg) && timeout==1500);
    lock_ok=1;
    now_us+=600000;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==1);
    safe=true;
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end();
    assert(ops_generation()==1 && attaches==2);
    now_us+=600000; safe=false;
    assert(!ops_session_begin(msg,sizeof msg)); assert(ops_generation()==2);
    /* A link change (USB bridge came or went) ends the 500 ms readiness cache at once. */
    now_us+=600000; safe=true;
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end();
    safe=false; now_us+=1000;
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end(); /* cached: no new check */
    link_gen++; now_us+=1000;
    assert(!ops_session_begin(msg,sizeof msg));                 /* re-checked after the link change */
    /* Status: a lock timeout says nothing about the lines; a driven-lines probe does */
    ops_state_t st;
    now_us+=600000; safe=false; lock_ok=0; lines_busy=0;
    assert(!ops_status(false, &st) && lines_busy==0);
    lock_ok=1;
    assert(!ops_status(false, &st) && lines_busy==1);
    safe=true; now_us+=600000;
    /* A blocked reload must not label the current core as a new generation. */
    uint32_t before = ops_generation();
    lock_ok = 0;
    assert(!ops_reload(false, msg, sizeof msg));
    assert(ops_generation() == before);
    lock_ok = 1;
    assert(ops_reload(false, msg, sizeof msg));
    assert(ops_generation() == before + 1);
    safe=true;
    ops_lock_reset();
    assert(ops_menu_reserve(OPS_INFO) && timeout==0 && ops_busy());
    int prev=releases;
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,other_task,NULL));
    assert(!pthread_join(worker,NULL));
    assert(ops_session_begin(msg,sizeof msg));
    assert(!ops_session_begin(msg,sizeof msg)); /* never nest active sessions */
    ops_session_end();
    assert(test_held && ops_busy() && releases==prev+1);
    assert(ops_session_begin(msg,sizeof msg)); ops_session_end();
    now_us+=3400;
    ops_menu_release();
    assert(!test_held && !ops_busy() && releases==prev+2);
    assert(s_stats[OPS_INFO].count==1 && s_stats[OPS_INFO].max_hold_us==3400);
    assert(s_stats[OPS_WEB_WRITE].timeouts==1);
    lock_ok=0;
    assert(ops_session_try(OPS_POLL,200,msg,sizeof msg)==OPS_BUSY);
    lock_ok=1;
    assert(s_stats[OPS_POLL].wait_us==200000 && s_stats[OPS_POLL].max_wait_us==200000);
    assert(ops_session_try(OPS_SAVE,1500,msg,sizeof msg)==OPS_OK);
    now_us+=9000; ops_lock_reset(); ops_session_end();
    assert(!s_stats[OPS_SAVE].max_hold_us && !s_stats[OPS_POLL].timeouts);
    safe=false; now_us+=600000;
    assert(ops_menu_reserve(OPS_ART));
    assert(ops_session_try(OPS_OTHER,1500,msg,sizeof msg)==OPS_BUS && test_held);
    ops_menu_release();
    assert(!test_held && !ops_busy());
    char json[4096]; ops_lock_times(json,sizeof json);
    assert(strstr(json,"\"art\":{\"count\":1,") && strstr(json,"\"crc\":") && strstr(json,"\"background\":"));
    puts("PASS explicit busy after loss, caller counters, reset, reservation ownership and JTAG release");
    /* Save and restart waits for the lock: busy -> no restart */
    lock_ok = 0; assert(!ops_try_hold(10));
    lock_ok = 1; assert(ops_try_hold(10));
    puts("PASS: outage invalidates FPGA caches once; busy lock does not; driven lines (not a lock timeout) mark direct busy; unsafe probe never attaches;\n"
         "      a link change ends the readiness cache");
}
