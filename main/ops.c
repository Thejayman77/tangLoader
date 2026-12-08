#include "ops.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "gowin.h"
#include "jtag.h"
#include "nvs.h"
#include "probe.h"
#include "spiflash.h"
#include "storage.h"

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

static bool take(char *msg, size_t n)
{
    /* wait briefly: the menu task polls the running core in the background */
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(1500)) != pdTRUE) {
        if (msg) snprintf(msg, n, "busy: another JTAG operation is running");
        return false;
    }
    s_busy = true;
    return true;
}

static void give(void)
{
    jtag_release();
    s_busy = false;
    xSemaphoreGive(s_lock);
}

/* Re-probe right before driving: the BL616 drives the lines whenever the Nano
 * is on PC USB. */
static bool bus_ok(bool force, char *msg, size_t n)
{
    if (force) return true;
    if (probe_lines(false)) return true;
    printf("JTAG lines look driven (BL616 active?). Not attaching; 'force' overrides.\n");
    if (msg) snprintf(msg, n, "JTAG lines are driven by something else (Nano on PC USB?)");
    return false;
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
    if (!take(NULL, 0)) return false;
    bool ok = probe_lines(verbose);
    give();
    return ok;
}

bool ops_idcode(bool force, uint32_t *id)
{
    if (!take(NULL, 0)) return false;
    bool ok = bus_ok(force, NULL, 0);
    if (ok) {
        jtag_attach();
        jtag_reset();
        *id = gw_idcode();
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
    if (st->bus_clear) {
        jtag_attach();
        jtag_reset();
        st->idcode = gw_idcode();
        st->status = gw_status();
        st->usercode = gw_usercode();
    }
    give();
    return st->bus_clear;
}

bool ops_load(int id, bool force, char *msg, size_t n)
{
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return false;
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = false;
    if (bus_ok(force, msg, n)) {
        jtag_attach();
        jtag_reset();
        ok = gw_load_core(id);
        snprintf(msg, n, ok ? "core %d running from SRAM" : "load of core %d failed (see console)", id);
    }
    give();
    return ok;
}

bool ops_flash_write(int id, bool tail, bool force, char *msg, size_t n)
{
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return false;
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
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return false;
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
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return false;
    if (s_on_replace) s_on_replace(); /* inside the lock: no card work is using what it frees */
    bool ok = bus_ok(force, msg, n) && spiflash_id();
    give();
    return ok;
}

int ops_flash_backup(int id, uint32_t len, bool force, char *msg, size_t n)
{
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return -1;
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
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
    if (!take(msg, n)) return false;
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
    s_gen++; /* the running core is erased */
    if (!take(msg, n)) return false;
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
    s_gen++; /* the running core is replaced or erased (SPI access needs an SRAM erase) */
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

bool ops_session_begin(char *msg, size_t n)
{
    if (!take(msg, n)) return false;
    int64_t now = esp_timer_get_time();
    if (s_probe_ok_t && now - s_probe_ok_t < 500000) {
        jtag_attach();
        jtag_reset();
        return true;
    }
    if (!bus_ok(false, msg, n)) {
        s_bus_lost = true;
        /* A powered-down target can fail the passive check before menu poll
         * reaches shell detection. Invalidate the previous FPGA lifetime once
         * so a returning menu redraws and SDRAM/USB/volume caches restart.
         * A busy mutex is not evidence of loss and does not reach this path. */
        if (s_probe_ok_t) s_gen++;
        s_probe_ok_t = 0;
        give();
        return false;
    }
    s_probe_ok_t = now;
    s_bus_lost = false;
    jtag_attach();
    jtag_reset();
    return true;
}

void ops_session_end(void)
{
    jtag_reset();
    give();
}
