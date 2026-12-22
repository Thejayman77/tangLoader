#include "gowin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_image.h"
#include "storage.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jtag.h"

#define IR_BITS          8
#define CMD_NOOP         0x02
#define CMD_ERASE_SRAM   0x05
#define CMD_XFER_DONE    0x09
#define CMD_READ_IDCODE  0x11
#define CMD_INIT_ADDR    0x12
#define CMD_READ_USERCODE 0x13
#define CMD_CONFIG_ENABLE 0x15
#define CMD_XFER_WRITE   0x17
#define CMD_CONFIG_DISABLE 0x3A
#define CMD_RELOAD       0x3C
#define CMD_STATUS       0x41
#define CMD_WRITE_CHECKSUM_BEGIN 0x0A /* openFPGALoader writeSRAM */
#define CMD_WRITE_CHECKSUM_END   0x08

void gw_cmd(uint8_t c)
{
    jtag_shift_ir(c, IR_BITS);
    jtag_idle_clocks(6); /* openFPGALoader send_command: toggleClk(6) */
}
#define cmd gw_cmd

static uint32_t reg32(uint8_t c)
{
    cmd(c);
    return jtag_shift_dr(0xFFFFFFFF, 32);
}

uint32_t gw_idcode(void) { return reg32(CMD_READ_IDCODE); }
uint32_t gw_status(void) { return reg32(CMD_STATUS); }
uint32_t gw_usercode(void) { return reg32(CMD_READ_USERCODE); }

void gw_print_status(uint32_t s)
{
    printf("status 0x%08lX:%s%s%s%s%s%s%s%s\n", (unsigned long)s,
           s & GW_STATUS_CRC_ERROR ? " CRC_ERROR" : "", s & GW_STATUS_BAD_COMMAND ? " BAD_CMD" : "",
           s & GW_STATUS_ID_FAIL ? " ID_FAIL" : "", s & GW_STATUS_TIMEOUT ? " TIMEOUT" : "",
           s & GW_STATUS_MEMORY_ERASE ? " MEM_ERASE" : "", s & GW_STATUS_EDIT_MODE ? " EDIT_MODE" : "",
           s & GW_STATUS_DONE_FINAL ? " DONE" : "", s & GW_STATUS_READY ? " READY" : "");
}

void gw_reload(void)
{
    cmd(CMD_RELOAD);
    cmd(CMD_NOOP);
}

bool gw_wait_done(int ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    do {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (gw_status() & GW_STATUS_DONE_FINAL) return true;
    } while (esp_timer_get_time() < end);
    return false;
}

static bool poll(uint32_t mask, uint32_t value, int ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    uint32_t s;
    do {
        s = gw_status();
        if ((s & mask) == value) return true;
    } while (esp_timer_get_time() < end);
    printf("poll timeout: mask 0x%lX want 0x%lX, ", (unsigned long)mask, (unsigned long)value);
    gw_print_status(s);
    return false;
}

/* openFPGALoader gw2a_force_state(): undocumented recovery used when the
 * status register shows a CRC error (e.g. after a failed flash boot). */
static void gw2a_force_state(void)
{
    if (!(gw_status() & GW_STATUS_CRC_ERROR)) return;
    printf("status has CRC_ERROR: running GW2A recovery sequence\n");
    cmd(CMD_CONFIG_DISABLE);
    cmd(0);
    gw_idcode();
    gw_status();
    cmd(CMD_CONFIG_DISABLE);
    cmd(0);
    gw_status();
    gw_idcode();
    cmd(CMD_CONFIG_ENABLE);
    gw_reload();
    cmd(CMD_CONFIG_DISABLE);
    cmd(CMD_NOOP);
    gw_idcode();
    cmd(CMD_NOOP);
    gw_idcode();
}

bool gw_erase_sram(void)
{
    gw2a_force_state();
    cmd(CMD_CONFIG_ENABLE);
    if (!poll(GW_STATUS_EDIT_MODE, GW_STATUS_EDIT_MODE, 500)) return false;
    cmd(CMD_ERASE_SRAM);
    cmd(CMD_NOOP);
    if (!poll(GW_STATUS_MEMORY_ERASE, GW_STATUS_MEMORY_ERASE, 1000)) return false;
    cmd(CMD_XFER_DONE);
    cmd(CMD_NOOP);
    cmd(CMD_CONFIG_DISABLE);
    cmd(CMD_NOOP);
    return poll(GW_STATUS_EDIT_MODE, 0, 500);
}

/* Pre-pass: decompress everything and check length + CRC before the FPGA is
 * touched, so a damaged file never leaves the board unconfigured. */
static bool core_check(int id, core_reader_t *r, const core_header_t *h, uint8_t *image)
{
    uint32_t crc = 0, total = 0;
    const uint8_t *d;
    int n;
    while ((n = core_next(r, &d)) > 0) {
        if ((uint32_t)n > h->data_len - total) break;
        if (image) memcpy(image + total, d, n);
        crc = esp_rom_crc32_le(crc, d, n);
        total += n;
    }
    core_close(r);
    if (n != 0 || total != h->data_len || crc != h->data_crc32) {
        printf("load: core %d failed its integrity check (%lu/%lu bytes, crc 0x%08lX/0x%08lX)\n", id,
               (unsigned long)total, (unsigned long)h->data_len, (unsigned long)crc,
               (unsigned long)h->data_crc32);
        return false;
    }
    return true;
}

/* Accessed under the loader's JTAG lock. Only the shipped menu is retained.
 * Compare the header read from the actual file, independent of slot labels. */
static struct {
    uint8_t *bytes;
    core_header_t header;
    uint32_t generation;
    int slot;
} menu_cache;

static void drop_menu_image(void)
{
    free(menu_cache.bytes);
    menu_cache.bytes = NULL;
}

static bool prepare_image(int id, bool usb, core_header_t *h, uint8_t **out)
{
    uint32_t gen = storage_gen();
    if (menu_cache.bytes && gen != menu_cache.generation) drop_menu_image();
    core_reader_t *r = core_open(id, h);
    if (!r) return false;
    if (menu_cache.bytes && id == menu_cache.slot) {
        if (!memcmp(h, &menu_cache.header, sizeof *h) &&
            esp_rom_crc32_le(0, menu_cache.bytes, h->data_len) == h->data_crc32) {
            core_close(r);
            *out = menu_cache.bytes;
            return true;
        }
        drop_menu_image();
    }
    bool menu = !strcmp(h->name, "tangLoader menu");
    uint8_t *image = (usb || menu) ? heap_caps_malloc(h->data_len, MALLOC_CAP_SPIRAM) : NULL;
    if (usb && !image && menu_cache.bytes) {
        drop_menu_image();
        image = heap_caps_malloc(h->data_len, MALLOC_CAP_SPIRAM);
    }
    if (!core_check(id, r, h, image)) {
        free(image);
        return false;
    }
    if (image && menu && storage_gen() == gen) {
        drop_menu_image();
        menu_cache.bytes = image;
        menu_cache.header = *h;
        menu_cache.generation = gen;
        menu_cache.slot = id;
    }
    *out = image;
    return true;
}

bool gw_load_core(int id, bool usb)
{
    core_header_t h;
    if (!storage_header(id, &h)) {
        printf("load: no core %d\n", id);
        return false;
    }
    printf("load: core %d '%s' %lu bytes, checksum 0x%04lX usercode 0x%08lX\n", id, h.name,
           (unsigned long)h.data_len, (unsigned long)h.checksum, (unsigned long)h.usercode);
    int64_t tc = esp_timer_get_time();
    /* Both transports can stream the verified menu from PSRAM. */
    uint8_t *image;
    if (!prepare_image(id, usb, &h, &image)) return false;
    uint8_t *temporary = image == menu_cache.bytes ? NULL : image;
    core_reader_t *r = NULL;

    uint32_t idc = gw_idcode();
    if (idc != GW2AR18_IDCODE || (h.idcode && h.idcode != idc)) {
        printf("load: IDCODE 0x%08lX does not match (image 0x%08lX)\n", (unsigned long)idc,
               (unsigned long)h.idcode);
        free(temporary);
        return false;
    }

    if (!image) {
        core_header_t reopened;
        r = core_open(id, &reopened);
        if (!r) return false;
        if (memcmp(&reopened, &h, sizeof h) != 0) {
            core_close(r);
            return false;
        }
    }

    int64_t t0 = esp_timer_get_time();
    if (!gw_erase_sram()) {
        printf("load: SRAM erase failed\n");
        if (r) core_close(r);
        free(temporary);
        return false;
    }
    int64_t t1 = esp_timer_get_time();

    cmd(CMD_CONFIG_ENABLE);
    cmd(CMD_INIT_ADDR);
    cmd(CMD_XFER_WRITE);
    jtag_dr_stream_begin();
    uint32_t sent = 0, since_yield = 0;
    int64_t last_yield = esp_timer_get_time();
    /* Give IDLE a tick during long streams, including bit-banged fallback. */
    while (sent < h.data_len) {
        const uint8_t *d;
        int n;
        if (image) {
            d = image + sent;
            uint32_t left = h.data_len - sent;
            n = left < 0x10000 ? (int)left : 0x10000;
        } else {
            n = core_next(r, &d);
            if (n <= 0 || (uint32_t)n > h.data_len - sent) break;
        }
        sent += n;
        jtag_dr_stream(d, n, sent >= h.data_len);
        since_yield += n;
        if (since_yield >= 0x10000 && esp_timer_get_time() - last_yield >= 250000) { /* let IDLE run; the TAP holds in Shift-DR */
            since_yield = 0;
            vTaskDelay(1);
            last_yield = esp_timer_get_time();
        }
    }
    if (r) core_close(r);
    free(temporary);
    int64_t t2 = esp_timer_get_time();
    if (sent != h.data_len) {
        printf("load: stream ended early (%lu/%lu bytes)\n", (unsigned long)sent,
               (unsigned long)h.data_len);
        return false;
    }

    cmd(CMD_WRITE_CHECKSUM_BEGIN);
    jtag_shift_dr(h.checksum, 32);
    cmd(CMD_WRITE_CHECKSUM_END);
    cmd(CMD_CONFIG_DISABLE);
    cmd(CMD_NOOP);

    uint32_t s = gw_status();
    uint32_t uc = gw_usercode();
    gw_print_status(s);
    printf("load: check %lld ms, erase %lld ms, stream %lld ms (%.2f Mbit/s, %s %d), "
           "usercode 0x%08lX (expect 0x%08lX)\n",
           (t0 - tc) / 1000, (t1 - t0) / 1000, (t2 - t1) / 1000, h.data_len * 8.0 / (double)(t2 - t1),
           jtag_get_spi_khz() ? "SPI kHz" : "bit-bang delay", jtag_get_spi_khz() ? jtag_get_spi_khz() : jtag_get_fast_delay(),
           (unsigned long)uc,
           (unsigned long)h.usercode);
    /* usercode 0 = unknown (raw flash backups) */
    bool ok = (s & GW_STATUS_DONE_FINAL) && (h.usercode == 0 || uc == h.usercode);
    /* DONE precedes shell reset release. Cores using tl_pll_qualify
     * require 2 ms of stable LOCK before their pixel clock even starts.
     * Allow 10 ms after USB loading before discovery or the first SD
     * command. The extra tick covers waking on a tick boundary. */
    if (ok && usb) vTaskDelay(pdMS_TO_TICKS(10) + 1);
    printf(ok ? "load: DONE, core running from SRAM\n" : "load: FAILED\n");
    return ok;
}
