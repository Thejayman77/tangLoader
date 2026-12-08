/* The Nano 20K's configuration SPI flash, reached through the GW2A's JTAG SPI
 * pass-through (IR 0x16), following openFPGALoader src/gowin.cpp spi_put/
 * spi_wait for is_gw2a:
 *  - the FPGA's SRAM must be erased first (MSPI pins released), and the FPGA
 *    is reloaded from flash afterwards;
 *  - one DR scan entered via Exit2-DR = one SPI transaction (CS low during
 *    Shift-DR, TCK = SCLK, TDI = MOSI), bytes MSB first;
 *  - MISO arrives one TCK late on TDO, so the response to byte p is
 *    (rx[p] << 1) | (rx[p+1] >> 7) and reads need one extra trailing byte.
 */
#include "spiflash.h"

#include <stdio.h>
#include <string.h>

#include "core_image.h"
#include "storage.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gowin.h"
#include "jtag.h"

#define IR_SPI_PASSTHRU 0x16

#define F_WREN  0x06
#define F_RDSR  0x05
#define F_READ  0x03
#define F_PP    0x02
#define F_BE64  0xD8
#define F_RDID  0x9F
#define SR_WIP  0x01
#define SR_WEL  0x02
#define SR_BP   0x7C /* BP0-BP3/TB (block protect) */

#define XFER_MAX (4 + 4096 + 1)
static uint8_t s_tx[XFER_MAX], s_rx[XFER_MAX];

/* out[0..n-1] is the SPI transaction (command first). If in != NULL, in[p] is
 * MISO during byte p. */
static void spi_xfer(const uint8_t *out, uint8_t *in, size_t n)
{
    size_t len = n + (in ? 1 : 0);
    memcpy(s_tx, out, n);
    if (in) s_tx[n] = 0;
    gw_cmd(IR_SPI_PASSTHRU);
    jtag_dr_xfer_exit2(s_tx, in ? s_rx : NULL, len);
    if (in)
        for (size_t p = 0; p < n; p++) in[p] = (uint8_t)((s_rx[p] << 1) | (s_rx[p + 1] >> 7));
}

static uint8_t sf_status(void)
{
    uint8_t o[2] = {F_RDSR, 0}, i[2];
    spi_xfer(o, i, 2);
    return i[1];
}

static bool sf_wait(int timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    uint8_t s;
    do {
        s = sf_status();
        if (!(s & SR_WIP)) return true;
        if (timeout_ms > 50) vTaskDelay(1);
    } while (esp_timer_get_time() < end);
    printf("flash: busy timeout (SR 0x%02X)\n", s);
    return false;
}

static bool sf_wren(void)
{
    uint8_t o = F_WREN;
    spi_xfer(&o, NULL, 1);
    if (sf_status() & SR_WEL) return true;
    printf("flash: write enable did not stick\n");
    return false;
}

static void sf_read(uint32_t addr, uint8_t *buf, size_t len)
{
    static uint8_t o[4 + 4096], i[4 + 4096];
    o[0] = F_READ;
    o[1] = addr >> 16;
    o[2] = addr >> 8;
    o[3] = addr;
    memset(o + 4, 0, len);
    spi_xfer(o, i, 4 + len);
    memcpy(buf, i + 4, len);
}

static bool begin(void)
{
    jtag_attach();
    jtag_reset();
    if (!gw_erase_sram()) {
        printf("flash: SRAM erase failed\n");
        return false;
    }
    return true;
}

static bool s_booted;
bool spiflash_booted(void) { return s_booted; }

static void end(void)
{
    gw_reload(); /* FPGA boots from its SPI flash again (~3 s at 2.5 MHz) */
    s_booted = gw_wait_done(5000);
    if (!s_booted) printf("flash: FPGA did not report DONE after reload\n");
    jtag_release();
}

static bool id_and_status(uint8_t *sr_out)
{
    uint8_t o[4] = {F_RDID, 0, 0, 0}, i[4];
    spi_xfer(o, i, 4);
    uint8_t sr = sf_status();
    printf("flash: JEDEC ID %02X %02X %02X, status 0x%02X%s\n", i[1], i[2], i[3], sr,
           sr & SR_BP ? " (block protect bits SET)" : "");
    if (sr_out) *sr_out = sr;
    bool plausible = !(i[1] == 0x00 && i[2] == 0x00) && !(i[1] == 0xFF && i[2] == 0xFF);
    if (!plausible) printf("flash: ID looks wrong (no SPI pass-through?)\n");
    return plausible;
}

bool spiflash_id(void)
{
    bool ok = begin() && id_and_status(NULL);
    end();
    return ok;
}

/* Bytes of flash past the image, up to the end of its last 64 KiB block, that
 * are not erased (a block erase would also remove them). */
static uint32_t tail_used(uint32_t len)
{
    static uint8_t fbuf[4096];
    uint32_t end = (len + 0xFFFF) & ~0xFFFFu, used = 0;
    for (uint32_t off = len; off < end; off += sizeof fbuf) {
        size_t n = end - off < sizeof fbuf ? end - off : sizeof fbuf;
        sf_read(off, fbuf, n);
        for (size_t k = 0; k < n; k++) used += fbuf[k] != 0xFF;
    }
    return used;
}

/* Compare flash[0..data_len) with the decompressed core. */
static bool compare(int id)
{
    core_header_t h;
    core_reader_t *r = core_open(id, &h);
    if (!r) {
        printf("flash: no core %d\n", id);
        return false;
    }
    static uint8_t fbuf[4096];
    uint32_t off = 0, crc = 0, mismatches = 0;
    bool first = true;
    int64_t t0 = esp_timer_get_time();
    const uint8_t *d;
    int n;
    while ((n = core_next(r, &d)) > 0 && off < h.data_len) {
        if (off + n > h.data_len) n = h.data_len - off;
        for (int done = 0; done < n;) {
            int m = n - done < (int)sizeof fbuf ? n - done : (int)sizeof fbuf;
            sf_read(off, fbuf, m);
            crc = esp_rom_crc32_le(crc, fbuf, m);
            for (int k = 0; k < m; k++)
                if (fbuf[k] != d[done + k]) {
                    if (first) {
                        printf("flash: first difference at 0x%06lX: flash %02X core %02X\n",
                               (unsigned long)(off + k), fbuf[k], d[done + k]);
                        first = false;
                    }
                    mismatches++;
                }
            off += m;
            done += m;
        }
        vTaskDelay(1);
    }
    core_close(r);
    if (n < 0 || off != h.data_len) {
        printf("flash: core %d could not be read back (%lu/%lu bytes)\n", id, (unsigned long)off,
               (unsigned long)h.data_len);
        return false;
    }
    printf("flash: compared %lu bytes in %lld ms, flash crc32 0x%08lX (core 0x%08lX), %lu bytes "
           "differ; %lu non-FF bytes after the image\n",
           (unsigned long)h.data_len, (esp_timer_get_time() - t0) / 1000, (unsigned long)crc,
           (unsigned long)h.data_crc32, (unsigned long)mismatches,
           (unsigned long)tail_used(h.data_len));
    return mismatches == 0;
}

bool spiflash_verify(int id)
{
    core_header_t h;
    if (!storage_header(id, &h)) {
        printf("flash: no core %d\n", id);
        return false;
    }
    printf("flash: comparing flash @0 with core %d '%s' (%lu bytes)\n", id, h.name,
           (unsigned long)h.data_len);
    bool ok = false;
    if (begin() && id_and_status(NULL)) ok = compare(id);
    end();
    printf(ok ? "flash: MATCH\n" : "flash: DIFFERENT\n");
    return ok;
}

bool spiflash_write(int id, bool allow_tail)
{
    core_header_t h;
    if (!storage_header(id, &h)) {
        printf("flash: no core %d\n", id);
        return false;
    }
    bool ok = false;
    uint8_t sr;
    core_reader_t *r = NULL;
    if (!begin() || !id_and_status(&sr)) goto out;
    if (sr & SR_BP) {
        printf("flash: block protection is set; not writing\n");
        goto out;
    }
    uint32_t erase_end = (h.data_len + 0xFFFF) & ~0xFFFFu;
    uint32_t used = tail_used(h.data_len);
    if (used && !allow_tail) {
        printf("flash: %lu non-FF bytes after the image (up to 0x%06lX) would be erased; "
               "add 'tail' to allow\n", (unsigned long)used, (unsigned long)erase_end);
        goto out;
    }
    r = core_open(id, &h);
    if (!r) goto out;

    printf("flash: writing core %d '%s' (%lu bytes) to flash @0\n", id, h.name,
           (unsigned long)h.data_len);
    int64_t t0 = esp_timer_get_time();
    for (uint32_t a = 0; a < erase_end; a += 0x10000) {
        uint8_t o[4] = {F_BE64, a >> 16, a >> 8, a};
        if (!sf_wren()) goto out;
        spi_xfer(o, NULL, 4);
        if (!sf_wait(3000)) goto out;
    }
    int64_t t1 = esp_timer_get_time();
    printf("flash: erased 0x%06lX bytes in %lld ms\n", (unsigned long)erase_end, (t1 - t0) / 1000);

    /* Page program from the decompressed stream: gather 256-byte pages. */
    static uint8_t page[4 + 256];
    uint32_t addr = 0, fill = 0;
    const uint8_t *d;
    int n;
    while ((n = core_next(r, &d)) > 0 && addr + fill < h.data_len) {
        if (addr + fill + n > h.data_len) n = h.data_len - addr - fill;
        for (int k = 0; k < n;) {
            int room = 256 - (int)fill;
            int m = room < n - k ? room : n - k;
            memcpy(page + 4 + fill, d + k, m);
            fill += m;
            k += m;
            if (fill == 256 || addr + fill == h.data_len) {
                page[0] = F_PP;
                page[1] = addr >> 16;
                page[2] = addr >> 8;
                page[3] = addr;
                if (!sf_wren()) goto out;
                spi_xfer(page, NULL, 4 + fill);
                if (!sf_wait(50)) goto out;
                addr += fill;
                fill = 0;
                if ((addr & 0xFFFF) == 0) vTaskDelay(1);
            }
        }
    }
    if (n < 0 || addr != h.data_len) {
        printf("flash: core stream failed (%lu/%lu bytes programmed)\n", (unsigned long)addr,
               (unsigned long)h.data_len);
        goto out;
    }
    core_close(r);
    r = NULL;
    int64_t t2 = esp_timer_get_time();
    printf("flash: programmed in %lld ms; verifying\n", (t2 - t1) / 1000);
    ok = compare(id);
out:
    core_close(r);
    end();
    printf(ok ? "flash: WRITE OK, FPGA reloading from flash\n" : "flash: WRITE FAILED\n");
    return ok;
}

typedef struct {
    uint32_t off;
} backup_ctx_t;

static int backup_src(uint8_t *buf, size_t len, void *ctx)
{
    backup_ctx_t *c = ctx;
    sf_read(c->off, buf, len);
    c->off += len;
    if ((c->off & 0xFFFF) == 0) vTaskDelay(1);
    return 0;
}

int spiflash_backup(int id, uint32_t len)
{
    int got = -1;
    if (begin() && id_and_status(NULL)) {
        backup_ctx_t c = {0};
        char err[96];
        int64_t t0 = esp_timer_get_time();
        got = storage_store_raw(id, "flash backup", len, backup_src, &c, err, sizeof err);
        if (got < 0) printf("flash: backup failed: %s\n", err);
        else
            printf("flash: copied %lu bytes of FPGA flash to core %d in %lld ms\n",
                   (unsigned long)len, got, (esp_timer_get_time() - t0) / 1000);
    }
    end();
    return got;
}
