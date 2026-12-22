#include "lease.h"
#include "journal.h"
#include "ops.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "gowin.h"
#include "jtag.h"
#include "link.h"
#include "nvs.h"
#include "probe.h"
#include "spiflash.h"
#include "linux_slot.h"

static SemaphoreHandle_t s_lock;
static volatile uint32_t s_gen; /* bumped by anything that reconfigures or erases the FPGA */
uint32_t ops_generation(void) { return s_gen; }
/* A shell protocol/transport failure is not a reload: saves and other
 * generation-keyed state must not end on a glitch. The menu redraws on it. */
static volatile uint32_t s_fault_gen;
void ops_session_fault(void) { s_fault_gen++; }
uint32_t ops_fault_generation(void) { return s_fault_gen; }
static volatile bool s_bus_lost;
bool ops_bus_lost(void) { return s_bus_lost; }
static void (*s_on_replace)(void);
void ops_on_replace(void (*cb)(void)) { s_on_replace = cb; }

static volatile bool s_busy;

void ops_init(void) { s_lock = xSemaphoreCreateMutex(); }
bool ops_busy(void) { return s_busy; }

typedef struct {
    uint32_t count, timeouts;
    int64_t wait_us, max_wait_us, max_hold_us;
} lock_stat_t;
static portMUX_TYPE s_stat_lock = portMUX_INITIALIZER_UNLOCKED;
static lock_stat_t s_stats[OPS_USERS];
static ops_user_t s_owner;  /* protected by s_lock */
static int64_t s_acquired;
static unsigned s_epoch, s_hold_epoch;
/* Only this task can reuse its reservation. Never make the mutex recursive
 * for uploads, saves, launches or any other operation. */
static _Thread_local bool s_reserved, s_inside;

void ops_lock_reset(void)
{
    portENTER_CRITICAL(&s_stat_lock);
    ++s_epoch;
    memset(s_stats, 0, sizeof s_stats);
    portEXIT_CRITICAL(&s_stat_lock);
}

void ops_lock_times(char *out, size_t n)
{
    static const char *const names[OPS_USERS] = {
        "other", "poll", "web_write", "crc", "art", "background", "info", "library", "save"
    };
    lock_stat_t copy[OPS_USERS];
    portENTER_CRITICAL(&s_stat_lock);
    memcpy(copy, s_stats, sizeof copy);
    portEXIT_CRITICAL(&s_stat_lock);
    size_t pos = 0;
    for (int i = 0; i < OPS_USERS && pos < n; i++) {
        const lock_stat_t *v = &copy[i];
        pos += snprintf(out + pos, n - pos,
            "%s\"%s\":{\"count\":%lu,\"timeouts\":%lu,\"wait_us\":%lld,"
            "\"max_wait_us\":%lld,\"max_hold_us\":%lld}%s",
            i ? "," : "{", names[i], (unsigned long)v->count, (unsigned long)v->timeouts,
            (long long)v->wait_us, (long long)v->max_wait_us, (long long)v->max_hold_us,
            i == OPS_USERS - 1 ? "}" : "");
    }
}

static bool take_for(ops_user_t user, unsigned ms, char *msg, size_t n)
{
    int64_t start = esp_timer_get_time();
    bool ok = xSemaphoreTake(s_lock, pdMS_TO_TICKS(ms)) == pdTRUE;
    int64_t now = esp_timer_get_time(), wait = now - start;
    portENTER_CRITICAL(&s_stat_lock);
    lock_stat_t *v = &s_stats[user];
    v->wait_us += wait;
    if (wait > v->max_wait_us) v->max_wait_us = wait;
    if (ok) {
        v->count++;
        s_owner = user;
        s_hold_epoch = s_epoch;
        s_acquired = now;
    } else v->timeouts++;
    portEXIT_CRITICAL(&s_stat_lock);
    if (ok && user!=OPS_POLL && lease_active()) {
        xSemaphoreGive(s_lock);
        if (msg) snprintf(msg,n,"Exit Linux on the device first");
        return false;
    }
    if (!ok) {
        if (msg) snprintf(msg, n, "busy: another JTAG operation is running");
        return false;
    }
    s_busy = true;
    return true;
}

static bool take(char *msg, size_t n) { return take_for(OPS_OTHER, 1500, msg, n); }

static void unlock_ops(void)
{
    int64_t held = esp_timer_get_time() - s_acquired;
    portENTER_CRITICAL(&s_stat_lock);
    lock_stat_t *v = &s_stats[s_owner];
    if (s_hold_epoch == s_epoch && held > v->max_hold_us) v->max_hold_us = held;
    portEXIT_CRITICAL(&s_stat_lock);
    s_busy = false;
    xSemaphoreGive(s_lock);
}

static void give(void)
{
    jtag_release();
    unlock_ops();
}

bool ops_menu_reserve(ops_user_t user)
{
    if (s_reserved || !take_for(user, 0, NULL, 0)) return false;
    s_reserved = true;
    return true;
}

void ops_menu_release(void)
{
    configASSERT(s_reserved && !s_inside);
    s_reserved = false;
    unlock_ops();
}

static void session_release(void)
{
    jtag_release();
    s_inside = false;
    if (!s_reserved) unlock_ops();
}

/* Right before driving: the active transport's own check (link.c). Direct
 * JTAG re-probes the lines (the BL616 drives them whenever the Nano is on PC
 * USB); the USB bridge must have a working session. */
static bool bus_ok(bool force, char *msg, size_t n) { return link_ready(force, msg, n); }

/* link.c opens and closes USB bridge sessions with the lock held, so no
 * operation is using the transport meanwhile. */
void ops_link_lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_busy = true;
}
void ops_link_unlock(void)
{
    jtag_release();
    s_busy = false;
    xSemaphoreGive(s_lock);
}

/* Save and restart: only when no JTAG work is running (a flash write must not
 * be cut). On success the lock stays held until the restart. */
bool ops_try_hold(int ms)
{
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(ms)) != pdTRUE) return false;
    if (lease_active()) { xSemaphoreGive(s_lock); return false; }
    s_busy = true;
    return true;
}

static void flash_record_set(int core, uint32_t crc)
{
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "flash_core", core);
    nvs_set_u32(h, "flash_crc", crc);
    nvs_commit(h);
    nvs_close(h);
}

void ops_flash_record(int *core, uint32_t *crc)
{
    *core = -1;
    *crc = 0;
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READONLY, &h) != ESP_OK) return;
    int32_t c = -1;
    nvs_get_i32(h, "flash_core", &c);
    nvs_get_u32(h, "flash_crc", crc);
    *core = c;
    nvs_close(h);
}

bool ops_probe(bool verbose)
{
    if (strcmp(jtag_backend()->name, "direct")) { /* the probe is about the direct wires */
        link_status_t st;
        link_status(&st);
        if (verbose) printf("probe: JTAG path is %s (%s); the line probe applies to direct wiring\n", st.active, st.state);
        return false;
    }
    if (!take(NULL, 0)) return false;
    bool ok = probe_lines(verbose);
    give();
    return ok;
}

bool ops_idcode(bool force, uint32_t *id)
{
    if (!take(NULL, 0)) return false;
    bool ok = bus_ok(force, NULL, 0);
    if (!ok) link_direct_lines_busy();
    if (ok) {
        jtag_attach();
        jtag_reset();
        *id = gw_idcode();
        link_direct_sample(*id);
        /* a transport that failed on the way yields 0, an open line 0xFFFFFFFF */
        ok = *id != 0 && *id != 0xFFFFFFFFu;
    }
    give();
    return ok;
}

bool ops_status(bool force, ops_state_t *st)
{
    st->busy = s_busy;
    ops_flash_record(&st->flash_core, &st->flash_crc);
    if (!take(NULL, 0)) return false;
    st->sampled = true;
    st->bus_clear = bus_ok(force, NULL, 0);
    if (!st->bus_clear) link_direct_lines_busy(); /* (a lock timeout returned above: not this) */
    if (st->bus_clear) {
        jtag_attach();
        jtag_reset();
        st->idcode = gw_idcode();
        link_direct_sample(st->idcode);
        st->status = gw_status();
        st->usercode = gw_usercode();
    }
    give();
    return st->bus_clear;
}

static uint32_t linux_gen;
static bool pinned_load;
bool linux_image_live(void){return pinned_load && linux_gen==s_gen;}
static bool load_impl(int id, bool force, char *msg, size_t n, bool recovery, bool blank, unsigned silent)
{
    if (recovery) {
        if (!take_for(OPS_POLL,1500,msg,n)) return false;
        if ((!blank && !silent && !lease_take_force()) || !session_menu(id)) { give();return false; }
    } else if (!take(msg, n)) return false;
    if (journal_pending()) {
        snprintf(msg, n, "SD recovery pending");
        give();
        return false;
    }
    bool ok = false;
    if (bus_ok(force, msg, n)) {
        jtag_attach();
        jtag_reset();
        if (silent && !silent_confirm(silent,(unsigned)(esp_timer_get_time()/1000))) { give();return false; }
        if (blank && !session_blank()) { give();return false; }
        s_gen++; /* invalidate only after the previous shell session has finished */
        if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
        ok = gw_load_core(id, jtag_backend() == &jtag_usb_backend);
        core_header_t lh;
        linux_gen=s_gen;
        pinned_load=ok && storage_header(id,&lh) &&
           linux_slot(id, &lh);
        snprintf(msg, n, ok ? "core %d running from SRAM" : "load of core %d failed (see console)", id);
    }
    if (recovery && ok) { int flags=0; ok=session_recover(1,&flags,false); }
    give();
    return ok;
}

bool ops_load(int id,bool force,char *msg,size_t n)
{
    return load_impl(id,force,msg,n,false,false,0);
}
bool ops_force_menu(int id,char *msg,size_t n)
{
    return load_impl(id,false,msg,n,true,false,0);
}
bool ops_blank_menu(char *msg,size_t n)
{
    return load_impl(0,false,msg,n,true,true,0);
}

bool ops_flash_write(int id, bool tail, bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    if (journal_pending()) {
        snprintf(msg, n, "SD recovery pending");
        give();
        return false;
    }
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = false;
    if (bus_ok(force, msg, n)) {
        ok = spiflash_write(id, tail);
        if (ok) {
            core_header_t h;
            storage_header(id, &h);
            flash_record_set(id, h.data_crc32);
        }
        if (!ok) snprintf(msg, n, "flash write of core %d failed (see console)", id);
        else if (spiflash_booted()) snprintf(msg, n, "core %d written to flash and verified; FPGA booted it", id);
        else snprintf(msg, n, "core %d written to flash and verified, but the FPGA did not boot it (bad image?)", id);
    }
    give();
    return ok;
}

bool ops_flash_verify(int id, bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = false;
    if (bus_ok(force, msg, n)) {
        ok = spiflash_verify(id);
        if (ok) {
            core_header_t h;
            storage_header(id, &h);
            flash_record_set(id, h.data_crc32);
        }
        snprintf(msg, n, ok ? "flash matches core %d" : "flash differs from core %d", id);
    }
    give();
    return ok;
}

bool ops_flash_id(bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = bus_ok(force, msg, n) && spiflash_id();
    give();
    return ok;
}

int ops_flash_backup(int id, uint32_t len, bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return -1;
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    int got = -1;
    if (bus_ok(force, msg, n)) {
        got = spiflash_backup(id, len);
        if (got >= 0) snprintf(msg, n, "flash copied to core %d", got);
        else snprintf(msg, n, "flash backup failed");
    }
    give();
    return got;
}

bool ops_reload(bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    if (journal_pending()) {
        snprintf(msg, n, "SD recovery pending");
        give();
        return false;
    }
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = bus_ok(force, msg, n);
    if (ok) {
        jtag_attach();
        jtag_reset();
        gw_reload();
        ok = gw_wait_done(5000);
        snprintf(msg, n, ok ? "FPGA reloaded from its SPI flash" : "reload sent, but FPGA did not report DONE");
    }
    give();
    return ok;
}

bool ops_erase(bool force, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    if (journal_pending()) {
        snprintf(msg, n, "SD recovery pending");
        give();
        return false;
    }
    s_gen++; /* invalidate only after the previous shell session has finished */
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = bus_ok(force, msg, n);
    if (ok) {
        jtag_attach();
        jtag_reset();
        ok = gw_erase_sram();
        snprintf(msg, n, ok ? "FPGA SRAM erased: the FPGA is blank until a load or reload" : "SRAM erase failed (see console)");
    }
    give();
    return ok;
}

bool ops_swap(int a, int b, char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    core_header_t ha, hb;
    bool has_a = storage_header(a, &ha), has_b = storage_header(b, &hb);
    bool ok = storage_swap(a, b);
    if (ok) {
        /* the flash record follows its core */
        int fc;
        uint32_t crc;
        ops_flash_record(&fc, &crc);
        if (fc == a) flash_record_set(b, crc);
        else if (fc == b) flash_record_set(a, crc);
        snprintf(msg, n, "%s%s%s", has_a ? ha.name : "", has_a && has_b ? " <-> " : "", has_b ? hb.name : "");
        size_t L = strlen(msg);
        snprintf(msg + L, n - L, " (cores %d and %d)", a, b);
    } else
        snprintf(msg, n, "could not swap cores %d and %d", a, b);
    give();
    return ok;
}

bool ops_promote(int id, char *msg, size_t n)
{
    /* ops_flash_write advances the FPGA generation under the lock. */
    if (id == 0) return ops_flash_write(0, false, false, msg, n);
    if (ops_busy()) {
        snprintf(msg, n, "busy: another JTAG operation is running");
        return false;
    }
    core_header_t h;
    if (!storage_header(id, &h)) {
        snprintf(msg, n, "no core %d", id);
        return false;
    }
    core_header_t old0;
    bool had0 = storage_header(0, &old0);
    char m1[160];
    if (!ops_swap(id, 0, m1, sizeof m1)) {
        snprintf(msg, n, "could not swap core %d into slot 0", id);
        return false;
    }
    printf("promote: '%s' is now core 0%s%s%s\n", h.name, had0 ? "; '" : "", had0 ? old0.name : "", had0 ? "' moved to its old slot" : "");
    char m2[160];
    bool ok = ops_flash_write(0, false, false, m2, sizeof m2);
    snprintf(msg, n, ok ? "'%s' is now core 0 and the boot default (flash written + verified); the old core 0 is now core %d"
                        : "'%s' moved to core 0 (old core 0 is now core %d), but the flash write failed (see console)",
             h.name, id);
    return ok;
}

bool ops_user_scan(uint8_t ir, const uint32_t *out, uint32_t *in, int n, int bits, char *msg, size_t len)
{
    if (ir != 0x42 && ir != 0x43) {
        snprintf(msg, len, "only IR 0x42 (ER1) and 0x43 (ER2) are allowed");
        return false;
    }
    if (bits < 1 || bits > 32 || n < 1) {
        snprintf(msg, len, "bad bits/count");
        return false;
    }
    if (!take(msg, len)) return false;
    if (journal_pending()) {
        snprintf(msg, len, "SD recovery pending");
        give();
        return false;
    }
    bool ok = bus_ok(false, msg, len);
    if (ok) {
        jtag_attach();
        jtag_reset();
        jtag_shift_ir(ir, 8);
        for (int i = 0; i < n; i++) in[i] = jtag_shift_dr(out[i], bits);
        jtag_reset();
        snprintf(msg, len, "%d scan(s) on IR 0x%02X", n, ir);
    }
    give();
    return ok;
}

/* Shell sessions come many times a second (menu poll). The passive probe takes
 * ~15 ms, so a session reuses a clear probe from the last 500 ms. Loads, flash
 * work and everything else still probe every time. */
static int64_t s_probe_ok_t;
static uint32_t s_probe_ok_gen; /* link generation of that probe: a USB bridge change ends it */

ops_result_t ops_session_try(ops_user_t user, unsigned timeout_ms, char *msg, size_t n)
{
    if (s_inside) {
        if (msg) snprintf(msg, n, "busy: JTAG session already active");
        return OPS_BUSY;
    }
    if (!s_reserved && !take_for(user, timeout_ms, msg, n)) return OPS_BUSY;
    s_inside = true;
    int64_t now = esp_timer_get_time();
    if (s_probe_ok_t && now - s_probe_ok_t < 500000 && s_probe_ok_gen == link_generation()) {
        jtag_attach();
        jtag_reset();
        return OPS_OK;
    }
    if (!bus_ok(false, msg, n)) {
        s_bus_lost = true;
        /* A powered-down target can fail the passive check before menu poll
         * reaches shell detection. Invalidate the previous FPGA lifetime once
         * so a returning menu redraws and SDRAM/USB/volume caches restart.
         * A busy mutex is not evidence of loss and does not reach this path. */
        if (s_probe_ok_t) s_gen++;
        s_probe_ok_t = 0;
        session_release();
        return OPS_BUS;
    }
    s_probe_ok_t = now;
    s_probe_ok_gen = link_generation();
    s_bus_lost = false;
    jtag_attach();
    jtag_reset();
    return OPS_OK;
}

bool ops_session_begin(char *msg, size_t n)
{
    return ops_session_try(OPS_OTHER, 1500, msg, n) == OPS_OK;
}

void ops_session_end(void)
{
    jtag_reset();
    session_release();
}

bool ops_silent_menu(unsigned offer,char *msg,size_t n)
{
    bool ok=offer && load_impl(0,false,msg,n,true,false,offer);
    lease_end_turn();
    return ok;
}
