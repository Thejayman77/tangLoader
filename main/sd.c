#include "lease.h"
#include "journal.h"
#include "sd.h"
#include "extent.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "shell.h"

/* Dividers come from the core's clock (CLKINFO): SCK = clk / (2 * (div + 1)).
 * Init at <= 400 kHz, then <= 20 MHz unless 'sd div' set an override. */
static int s_div_slow = 134, s_div_fast = 2, s_fast_div = 0;
static sd_info_t s_info;

/* Sector cache for one card session (cleared by sd_init): FatFs reads the
 * same directory and FAT sectors again and again (a save's mkdir, open,
 * unlink and rename each walk the STATES folder), and every read crosses
 * JTAG. Write-through: sd_write stores what it wrote, sd_write_buf (data
 * the S3 never saw) drops the sector. Direct-mapped, in PSRAM. */
#define SC_N 256
static uint8_t *s_sc;          /* SC_N x 512 */
static uint32_t s_sc_lba[SC_N];
static bool s_sc_ok[SC_N];
static void sc_clear(void) { memset(s_sc_ok, 0, sizeof s_sc_ok); }
static void sc_put(uint32_t lba, const uint8_t *d)
{
    if (!s_sc) s_sc = heap_caps_malloc(SC_N * 512, MALLOC_CAP_SPIRAM);
    if (!s_sc) return;
    int i = lba % SC_N;
    memcpy(s_sc + i * 512, d, 512);
    s_sc_lba[i] = lba, s_sc_ok[i] = true;
}
static bool sc_get(uint32_t lba, uint8_t *d)
{
    int i = lba % SC_N;
    if (!s_sc || !s_sc_ok[i] || s_sc_lba[i] != lba) return false;
    memcpy(d, s_sc + i * 512, 512);
    return true;
}
static void sc_drop(uint32_t lba)
{
    int i = lba % SC_N;
    if (s_sc_lba[i] == lba) s_sc_ok[i] = false;
}

void sd_set_fast_div(int div) { s_fast_div = div <= 0 ? 0 : div > 255 ? 255 : div; }
int sd_get_fast_div(void) { return s_div_fast; }

static bool spi_cfg(int cs_n, int div) { return shell_cmd(SH_SPI_CFG, (uint32_t)div << 8 | (cs_n & 1), NULL); }

static int xfer(uint8_t out)
{
    uint32_t r;
    if (!shell_cmd(SH_SPI_XFER, out, &r)) return -1;
    return (r >> 8) & 0xFF;
}

/* Send a command frame and return R1 (or -1). */
static int sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc)
{
    if (shell_sd_accel()) return shell_sd_cmd(cmd, arg, crc);
    if (xfer(0xFF) < 0) return -1;
    uint8_t f[6] = {0x40 | cmd, arg >> 24, arg >> 16, arg >> 8, arg, crc};
    for (int i = 0; i < 6; i++)
        if (xfer(f[i]) < 0) return -1;
    if (cmd == 12 && xfer(0xFF) < 0) return -1; /* stuff byte */
    for (int i = 0; i < 10; i++) {
        int r = xfer(0xFF);
        if (r < 0) return -1;
        if (!(r & 0x80)) return r;
    }
    return -1;
}

static bool read_bytes(uint8_t *d, int n)
{
    for (int i = 0; i < n; i++) {
        int r = xfer(0xFF);
        if (r < 0) return false;
        d[i] = (uint8_t)r;
    }
    return true;
}

static uint32_t csd_sectors(void)
{
    if (sd_cmd(9, 0, 0xFF) != 0) return 0;
    int t = 0xFF;
    for (int i = 0; i < 1000 && t == 0xFF; i++) t = xfer(0xFF);
    if (t != 0xFE) return 0;
    uint8_t c[18];
    if (!read_bytes(c, 18)) return 0;
    if ((c[0] >> 6) == 1) { /* CSD v2: C_SIZE [69:48] */
        uint32_t cs = (uint32_t)(c[7] & 0x3F) << 16 | c[8] << 8 | c[9];
        return (cs + 1) * 1024;
    }
    /* CSD v1 */
    uint32_t cs = (uint32_t)(c[6] & 3) << 10 | c[7] << 2 | c[8] >> 6;
    int mult = (c[9] & 3) << 1 | c[10] >> 7, bl = c[5] & 0xF;
    return (cs + 1) << (mult + 2) << bl >> 9;
}

bool sd_init(sd_info_t *info)
{
    sc_clear(); /* a new session: the card may have been changed */
    s_info = (sd_info_t){0};
    uint32_t khz = shell_clk_khz();
    s_div_slow = (int)((khz + 799) / 800) - 1;
    if (s_div_slow > 255) s_div_slow = 255;
    s_div_fast = s_fast_div ? s_fast_div : (int)((khz + 39999) / 40000) - 1;
    if (s_div_fast < 1) s_div_fast = 1;
    if (!spi_cfg(1, s_div_slow)) return false;
    for (int i = 0; i < 10; i++) /* >= 74 clocks with CS high */
        if (xfer(0xFF) < 0) return false;
    if (!spi_cfg(0, s_div_slow)) return false;
    int r = -1;
    for (int i = 0; i < 10 && r != 1; i++) r = sd_cmd(0, 0, 0x95);
    if (r != 1) {
        printf("sd: CMD0 R1 %d (no card, or not idle)\n", r);
        spi_cfg(1, s_div_slow);
        return false;
    }
    r = sd_cmd(8, 0x1AA, 0x87);
    if (r == 1) {
        uint8_t e[4];
        if (!read_bytes(e, 4)) return false;
        if (e[3] != 0xAA) {
            printf("sd: CMD8 echo %02X\n", e[3]);
            return false;
        }
        s_info.v2 = true;
    }
    int64_t t0 = esp_timer_get_time();
    do {
        sd_cmd(55, 0, 0xFF);
        r = sd_cmd(41, s_info.v2 ? 0x40000000 : 0, 0xFF);
    } while (r == 1 && esp_timer_get_time() - t0 < 1500000);
    if (r != 0) {
        printf("sd: ACMD41 R1 %d\n", r);
        return false;
    }
    if (sd_cmd(58, 0, 0xFF) == 0) {
        uint8_t o[4];
        if (!read_bytes(o, 4)) return false;
        s_info.ocr = (uint32_t)o[0] << 24 | o[1] << 16 | o[2] << 8 | o[3];
        s_info.ccs = s_info.v2 && (o[0] & 0x40);
    }
    if (!s_info.ccs) sd_cmd(16, 512, 0xFF);
    spi_cfg(0, s_div_fast);
    s_info.sectors = csd_sectors();
    if (info) *info = s_info;
    return true;
}

int sd_check(void)
{
    if (!spi_cfg(0, s_div_fast)) return -1;
    int r = sd_cmd(13, 0, 0xFF);
    if (r < 0) return xfer(0xFF) < 0 ? -1 : 0; /* no answer: the shell, or no card */
    if (xfer(0xFF) < 0 || xfer(0xFF) < 0) return -1; /* R2's second byte, then a gap */
    return r == 0 ? 1 : 0; /* idle or illegal: a different, uninitialized card */
}

static uint32_t addr(uint32_t lba) { return s_info.ccs ? lba : lba * 512; }

static bool card_read(uint32_t lba, uint8_t *buf);
bool sd_read(uint32_t lba, uint8_t *buf)
{
    if (sc_get(lba, buf)) return true;
    bool ok = card_read(lba, buf);
    if (ok) sc_put(lba, buf);
    return ok;
}
static bool card_read(uint32_t lba, uint8_t *buf)
{
    if (shell_sd_accel()) {
        int r1 = -1;
        uint32_t resp = 0;
        if (shell_sd_read_block(addr(lba), buf, &r1, &resp)) return true;
        if (r1 != 0) printf("sd: CMD17 lba %lu R1 %d\n", (unsigned long)lba, r1);
        else printf("sd: block read lba %lu failed (token 0x%02lX)\n", (unsigned long)lba,
                    (unsigned long)((resp >> 16) & 0xFF));
        return false;
    }
    int r = sd_cmd(17, addr(lba), 0xFF);
    if (r != 0) {
        printf("sd: CMD17 lba %lu R1 %d\n", (unsigned long)lba, r);
        return false;
    }
    uint32_t resp;
    if (!shell_cmd(SH_SD_RDBLK, 0, &resp)) {
        printf("sd: block read lba %lu failed (token 0x%02lX)\n", (unsigned long)lba,
               (unsigned long)((resp >> 16) & 0xFF));
        return false;
    }
    return shell_buf_read(0, buf, 512);
}

static bool wait_not_busy(int ms)
{
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < ms * 1000LL) {
        int r = xfer(0xFF);
        if (r < 0) return false;
        if (r == 0xFF) return true;
    }
    return false;
}

bool sd_write(uint32_t lba, const uint8_t *buf)
{
    if(lease_active() || journal_pending())return false;
    static uint8_t chk[512];
    if (shell_version() < 4) return false;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (!shell_buf_write(0, buf, 512)) return false;
        int r = sd_cmd(24, addr(lba), 0xFF);
        if (r != 0) {
            printf("sd: CMD24 lba %lu R1 %d\n", (unsigned long)lba, r);
            wait_not_busy(500);
            continue;
        }
        uint32_t resp = 0;
        bool ok = shell_cmd(SH_SD_WRBLK, 0, &resp);
        if (!wait_not_busy(1000)) printf("sd: lba %lu still busy after 1 s\n", (unsigned long)lba);
        if (!ok) {
            printf("sd: write lba %lu: data response 0x%02lX\n", (unsigned long)lba, (unsigned long)((resp >> 8) & 0xFF));
            continue;
        }
        sc_drop(lba);
        if (card_read(lba, chk) && !memcmp(chk, buf, 512)) { /* the card, not the cache */
            sc_put(lba, buf);
            return true;
        }
        printf("sd: write lba %lu: read-back differs (attempt %d)\n", (unsigned long)lba, attempt + 1);
    }
    return false;
}

/* Write the shell's buffer (already filled, e.g. by CREG_BLKRD) to block lba.
 * No read-back: the data never crossed JTAG. */
bool sd_write_buf(uint32_t lba)
{
    if(lease_active() || journal_pending())return false;
    if (shell_version() < 4) return false;
    sc_drop(lba);
    for (int attempt = 0; attempt < 3; attempt++) {
        int r = sd_cmd(24, addr(lba), 0xFF);
        if (r != 0) {
            printf("sd: CMD24 lba %lu R1 %d\n", (unsigned long)lba, r);
            wait_not_busy(500);
            continue;
        }
        uint32_t resp = 0;
        bool ok = shell_cmd(SH_SD_WRBLK, 0, &resp);
        if (!wait_not_busy(1000)) printf("sd: lba %lu still busy after 1 s\n", (unsigned long)lba);
        if (ok) return true;
        printf("sd: write lba %lu: data response 0x%02lX\n", (unsigned long)lba, (unsigned long)((resp >> 8) & 0xFF));
    }
    return false;
}

bool sd_stream(uint32_t lba, uint32_t count, uint32_t rom_addr)
{
    if (!shell_cmd(SH_ROM_ADDR, rom_addr, NULL)) return false;
    int r = sd_cmd(18, addr(lba), 0xFF);
    if (r != 0) {
        printf("sd: CMD18 lba %lu R1 %d\n", (unsigned long)lba, r);
        return false;
    }
    bool ok = true;
    if (shell_sd_accel()) { /* blocks run in batches next to the FPGA */
        uint32_t resp = 0;
        int done = shell_cmd_repeat(SH_SD_RDBLK, 1, (int)count, &resp);
        ok = done == (int)count;
        if (!ok) printf("sd: stream block %d failed (token 0x%02lX)\n", done, (unsigned long)((resp >> 16) & 0xFF));
        count = 0; /* the loop below has nothing left */
    }
    for (uint32_t i = 0; i < count && ok; i++) {
        uint32_t resp;
        ok = shell_cmd(SH_SD_RDBLK, 1, &resp);
        if (!ok) printf("sd: stream block %lu failed (token 0x%02lX)\n", (unsigned long)i,
                        (unsigned long)((resp >> 16) & 0xFF));
    }
    /* Stop even after a card-level read failure, but never spin on a lost
     * shell/FPGA. A transport error aborts wait_not_busy immediately. */
    int stop = sd_cmd(12, 0, 0xFF);
    bool ready = stop == 0 && wait_not_busy(1000);
    return ok && ready;
}

#include "extent_sd.inc"

bool sd_native_read(uint32_t lba,uint8_t *buf)
{
    if(!s_info.ccs || !spi_cfg(0,s_div_fast))return false;
    if(lba>=s_info.sectors || sd_cmd(17,lba,0xff)!=0) return false;
    int token=0xff;
    for(int i=0;i<4096 && token==0xff;i++) token=xfer(0xff);
    uint8_t wire[2];
    if(token!=0xfe || !read_bytes(buf,512) || !read_bytes(wire,2)) return false;
    uint16_t crc=0;
    for(int i=0;i<512;i++) {
        crc^=(uint16_t)buf[i]<<8;
        for(int j=0;j<8;j++) crc=(crc<<1)^((crc&0x8000)?0x1021:0);
    }
    return crc==(wire[0]<<8|wire[1]);
}

#include "portable.h"
#include "manage.inc"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "writer.inc"
#include "tools26.inc"

// The installer refuses any intact ext4 superblock. Invalidate only the
// sector containing its magic. No retries or card reinit after checking CID.
bool sd_clear_linux_superblock(uint32_t base,uint32_t count,const uint8_t cid[16])
{
    static const uint8_t zero[512];
    static uint8_t verify[512];
    uint8_t actual[16];
    if (!portable_extent(base,count) || (uint64_t)base+count>s_info.sectors ||
        lease_dirty() || journal_pending() || shell_version()<4 ||
        !shell_buf_write(0,zero,512) || !sd_extent_identity(actual) ||
        memcmp(cid,actual,16) || !shell_buf_read(0,verify,512) ||
        memcmp(verify,zero,512)) return false;
    sc_clear();
    if (sd_cmd(24,base+2,0xff)!=0) return false;
    uint32_t response;
    bool sent=shell_cmd(SH_SD_WRBLK,0,&response);
    return wait_not_busy(1000) && sent && sd_native_read(base+2,verify) &&
           !memcmp(verify,zero,512) && sd_extent_identity(actual) && !memcmp(cid,actual,16);
}
