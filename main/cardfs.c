#include "scratch.h"
#include "lease.h"
#include "cardfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "arcade.h"
#include "coreopt.h"
#include "diskio_impl.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "jtag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ff.h"
#include "ops.h"
#include "save.h"
#include "savefile.h"
#include "sd.h"
#include "extent.h"
#include "shell.h"
#include "tl_bridge.h"
#include "storage.h"
#include "state.h"
#include "sysrom.h"
#include "volume.h"

#define PDRV 0
static void gameopt_paths(const char *rom, int core, char *dir, size_t dn, char *file, size_t fn);
static void gameopt_read_mounted(const char *rom, int core, char *out, size_t cap);
static sd_info_t s_sd;
static bool s_ready;

static DSTATUS d_init(BYTE p) { return s_ready ? 0 : STA_NOINIT; }
/* writable only with shell v4 (SD_WRBLK), and only from card_save_write */
#include "menu.h"
static bool s_writable;
#include <stdatomic.h>
static atomic_bool s_importing;
bool card_importing(void) { return atomic_load(&s_importing); }
static int64_t s_import_next;
static void import_tick(void)
{
    if (!s_import_next || esp_timer_get_time() < s_import_next) return;
    menu_import_pulse();
    s_import_next = esp_timer_get_time() + 25000;
}
static DSTATUS d_status(BYTE p) { return !s_ready ? STA_NOINIT : s_writable ? 0 : STA_PROTECT; }
static DRESULT d_read(BYTE p, BYTE *buf, DWORD sector, UINT count)
{
    for (UINT i = 0; i < count; i++) {
        if (!sd_read(sector + i, buf + 512 * i)) return RES_ERROR;
        import_tick();
    }
    return RES_OK;
}
static DRESULT d_write(BYTE p, const BYTE *buf, DWORD sector, UINT count)
{
    if (!s_writable) return RES_WRPRT;
    for (UINT i = 0; i < count; i++) {
        if (!sd_write(sector + i, buf + 512 * i)) return RES_ERROR;
        import_tick();
    }
    return RES_OK;
}
static DRESULT d_ioctl(BYTE p, BYTE cmd, void *buf)
{
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buf = 512; return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)buf = s_sd.sectors; return s_sd.sectors ? RES_OK : RES_ERROR;
    case GET_BLOCK_SIZE: *(DWORD *)buf = 1; return RES_OK;
    }
    return RES_PARERR;
}
static const ff_diskio_impl_t s_impl = {d_init, d_status, d_read, d_write, d_ioctl};

int card_check(void)
{
    char msg[80];
    if (!ops_session_begin(msg, sizeof msg)) return -1;
    shell_reset_state();
    int r = shell_present(NULL) ? sd_check() : -1;
    ops_session_end();
    return r;
}

/* Session + shell check + card init. */
#include "osd.h"
#include "native.inc"
#include "binding.h"
#include "bundles.inc"
#include "check_file.inc"
#include "extent_trial.inc"
static const char *trial_file(struct extent *e, FATFS *fs, const char *vol)
{
    if (strcmp(vol, "0:") || fs->fs_type != FS_FAT32 || !native_begin(e, s_sd.sectors) ||
        fs->volbase != sd_plan(&initial).start[0]) return "native partition or identity";
    return NULL;
}

static void ensure_disk_registered(void)
{
    static bool registered;
    if (!registered) {
        ff_diskio_register(PDRV, &s_impl);
        VolToPart[0] = (PARTITION){PDRV, 0}; /* first FAT partition */
        VolToPart[1] = (PARTITION){PDRV, 2}; /* partition 2 (ROMs, optional) */
        registered = true;
    }
}

static bool begin_session(ops_user_t user, char *msg, size_t n, struct extent *trial)
{
    if (ops_session_try(user, 1500, msg, n) != OPS_OK) return false;
    ensure_disk_registered();
    shell_reset_state();
    uint32_t id = 0;
    if (!shell_present(&id)) {
        snprintf(msg, n, "the running core has no tangLoader shell (ID 0x%06lX)", (unsigned long)id);
        ops_session_end();
        return false;
    }
    if(lease_active() || journal_pending()){
        snprintf(msg,n,"SD recovery pending");
        ops_session_end();
        return false;
    }
    if (trial && !trial_hold()) {
        snprintf(msg,n,"TLRO handoff unavailable");
        ops_session_end();
        return false;
    }
    if (!sd_init(&s_sd)) {
        snprintf(msg, n, "SD card init failed (see console)");
        ops_session_end();
        return false;
    }
    if (trial && !sd_extent_identity(trial->cid)) {
        snprintf(msg,n,"TLRO needs a verified SDHC/SDXC card");
        shell_cmd(SH_SPI_CFG, 255 << 8 | 1, NULL);
        ops_session_end();
        return false;
    }
    atomic_store(&s_importing, user == OPS_WEB_WRITE);
    s_import_next = user == OPS_WEB_WRITE ? esp_timer_get_time() : 0;
    s_ready = true;
    return true;
}

bool card_begin_for(ops_user_t user, char *msg, size_t n)
{
    return begin_session(user,msg,n,NULL);
}

static bool begin(char *msg, size_t n) { return card_begin_for(OPS_OTHER, msg, n); }

static void end(void)
{
    atomic_store(&s_importing, false);
    s_import_next = 0;
    s_ready = false;
    s_writable = false;
    shell_cmd(SH_SPI_CFG, 255 << 8 | 1, NULL); /* CS high, slowest: leave the card idle */
    ops_session_end();
}

/* For other card writers (state.c): the same session, write gate and messages. */
bool card_begin(char *msg, size_t n) { return begin(msg, n); }
void card_end(void) { end(); }
void card_write_enable(bool on) { s_writable = on && shell_version() >= 4; }
const char *card_fr_str(int r);

int card_file_exists(const char *path, char *msg, size_t n)
{
    if (!(path[0] >= '0' && path[0] <= '1' && path[1] == ':')) {
        snprintf(msg, n, "not a card path");
        return -1;
    }
    if (!begin(msg, n)) return -1;
    static FATFS fs;
    static FILINFO fi;
    char vol[3] = {path[0], ':', 0};
    int r = -1;
    FRESULT fr = f_mount(&fs, vol, 1);
    if (fr == FR_OK) {
        fr = f_stat(path, &fi);
        r = fr == FR_OK ? !(fi.fattrib & AM_DIR) : fr == FR_NO_FILE || fr == FR_NO_PATH ? 0 : -1;
        f_mount(NULL, vol, 0);
    }
    if (r < 0) snprintf(msg, n, "card read error: %s", card_fr_str(fr));
    end();
    return r;
}

bool card_info(char *out, size_t n)
{
    if (!begin(out, n)) return false;
    snprintf(out, n, "SD v%d %s, OCR 0x%08lX, %lu sectors (%.1f GB), SPI div %d",
             s_sd.v2 ? 2 : 1, s_sd.ccs ? "block-addressed (SDHC/SDXC)" : "byte-addressed (SDSC)",
             (unsigned long)s_sd.ocr, (unsigned long)s_sd.sectors, s_sd.sectors / 2097152.0,
             sd_get_fast_div());
    end();
    return true;
}

static const char *fr_str(FRESULT r)
{
    static const char *s[] = {"OK", "DISK_ERR", "INT_ERR", "NOT_READY", "NO_FILE", "NO_PATH",
                              "INVALID_NAME", "DENIED", "EXIST", "INVALID_OBJECT", "WRITE_PROTECTED",
                              "INVALID_DRIVE", "NOT_ENABLED", "NO_FILESYSTEM", "MKFS_ABORTED",
                              "TIMEOUT", "LOCKED", "NOT_ENOUGH_CORE", "TOO_MANY_OPEN_FILES",
                              "INVALID_PARAMETER"};
    return r < sizeof s / sizeof s[0] ? s[r] : "?";
}

bool card_ls(const char *path, card_ls_cb cb, void *ctx, char *msg, size_t n)
{
    if (!begin(msg, n)) return false;
    char vol[3] = {path[0], ':', 0};
    if (!(path[0] >= '0' && path[0] <= '1' && path[1] == ':')) {
        snprintf(msg, n, "path must start with 0: or 1:");
        end();
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    static FATFS fs;
    static FF_DIR dir;
    static FILINFO fi;
    FRESULT r = f_mount(&fs, vol, 1);
    int count = 0;
    if (r == FR_OK) r = f_opendir(&dir, path);
    if (r == FR_OK) {
        while ((r = f_readdir(&dir, &fi)) == FR_OK && fi.fname[0]) {
            if (cb) cb(fi.fname, (uint32_t)fi.fsize, fi.fattrib & AM_DIR, ctx);
            count++;
        }
        f_closedir(&dir);
    }
    f_mount(NULL, vol, 0);
    if (r == FR_OK)
        snprintf(msg, n, "%d entries in %s (%lld ms)", count, path, (esp_timer_get_time() - t0) / 1000);
    else
        snprintf(msg, n, "%s: %s", path, fr_str(r));
    end();
    return r == FR_OK;
}

bool card_dump(uint32_t lba, char *msg, size_t n)
{
    if (!begin(msg, n)) return false;
    static uint8_t b[512];
    int64_t t0 = esp_timer_get_time();
    bool ok = sd_read(lba, b);
    int64_t us = esp_timer_get_time() - t0;
    end();
    if (!ok) {
        snprintf(msg, n, "read of sector %lu failed", (unsigned long)lba);
        return false;
    }
    for (int i = 0; i < 512; i += 16) {
        if (i >= 64 && i < 432) continue; /* head and tail (partition table / signature) */
        printf("%03X:", i);
        for (int j = 0; j < 16; j++) printf(" %02X", b[i + j]);
        printf("  ");
        for (int j = 0; j < 16; j++) putchar(b[i + j] >= 32 && b[i + j] < 127 ? b[i + j] : '.');
        printf("\n");
    }
    snprintf(msg, n, "sector %lu read in %lld us", (unsigned long)lba, us);
    return true;
}

bool card_stream_test(uint32_t lba, uint32_t count, char *msg, size_t n)
{
    msg[0] = 0;
    if (count < 1 || count > 127) {
        snprintf(msg, n, "count must be 1..127 (16-bit byte counter)");
        return false;
    }
    if (!begin(msg, n)) return false;
    static uint8_t b[512];
    uint32_t sum = 0;
    bool ok = true;
    int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < count && ok; i++) {
        ok = sd_read(lba + i, b);
        for (int j = 0; j < 512; j++) sum += b[j];
    }
    int64_t t_buf = esp_timer_get_time() - t0;
    uint32_t lo = 0;
    if (ok) {
        shell_cmd(SH_CORE_CTRL, 1, NULL); /* hold: clear the sink */
        shell_cmd(SH_CORE_CTRL, 0, NULL);
        t0 = esp_timer_get_time();
        ok = sd_stream(lba, count, 0);
        int64_t t_str = esp_timer_get_time() - t0;
        if (ok) ok = shell_cmd(SH_INFO_LO, 0, &lo);
        uint32_t hi = 0;
        if (ok) ok = shell_cmd(SH_INFO_HI, 0, &hi);
        uint32_t c_sum = (lo >> 8) & 0xFFFF, c_cnt = (hi >> 8) & 0xFFFF;
        if (ok)
            snprintf(msg, n,
                     "%lu blocks: buffer path %lld ms, stream %lld ms (%.0f KB/s); core saw %lu bytes sum 0x%04lX, "
                     "expected %lu sum 0x%04lX: %s",
                     (unsigned long)count, t_buf / 1000, t_str / 1000, count * 512.0 / 1024 / (t_str / 1e6),
                     (unsigned long)c_cnt, (unsigned long)c_sum, (unsigned long)(count * 512 & 0xFFFF),
                     (unsigned long)(sum & 0xFFFF),
                     c_cnt == (count * 512 & 0xFFFF) && c_sum == (sum & 0xFFFF) ? "MATCH" : "MISMATCH");
    }
    if (!ok && !msg[0]) snprintf(msg, n, "stream test failed (see console)");
    end();
    return ok;
}

bool card_shell_status(char *msg, size_t n)
{
    if (!ops_session_begin(msg, n)) return false;
    shell_reset_state();
    uint32_t id = 0, st = 0, lo = 0, hi = 0;
    bool ok = shell_present(&id);
    if (ok) ok = shell_cmd(SH_STATUS, 0, &st) && shell_cmd(SH_INFO_LO, 0, &lo) && shell_cmd(SH_INFO_HI, 0, &hi);
    if (ok)
        snprintf(msg, n, "shell v%lu (%lu kHz), core id 0x%02lX, core status 0x%04lX, info 0x%04lX%04lX, menu request %s",
                 (unsigned long)(id & 0xFF), (unsigned long)shell_clk_khz(), (unsigned long)(st >> 24), (unsigned long)((st >> 8) & 0xFFFF),
                 (unsigned long)((hi >> 8) & 0xFFFF), (unsigned long)((lo >> 8) & 0xFFFF),
                 (st & SH_RESP_MENU) ? "SET" : "clear");
    else
        snprintf(msg, n, "no tangLoader shell in the running core (ID answer 0x%06lX)", (unsigned long)id);
    ops_session_end();
    return ok;
}

bool card_menu_clear(char *msg, size_t n)
{
    if (!ops_session_begin(msg, n)) return false;
    shell_reset_state();
    bool ok = shell_present(NULL) && shell_cmd(SH_FLAGS_CLR, 1, NULL);
    snprintf(msg, n, ok ? "menu request cleared" : "no shell");
    ops_session_end();
    return ok;
}

bool card_shell_stress(int n, char *msg, size_t len)
{
    if (!ops_session_begin(msg, len)) return false;
    shell_reset_state();
    if (!shell_present(NULL)) {
        snprintf(msg, len, "no shell");
        ops_session_end();
        return false;
    }
    static uint8_t b[512];
    uint32_t bad0, fix0, bad1, fix1, mig0 = jtag_user_migrations();
    shell_write_errors(&bad0, &fix0);
    int failed = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < 512; j++) b[j] = (uint8_t)esp_random();
        if (!shell_buf_write(0, b, 512)) failed++;
    }
    int64_t us = esp_timer_get_time() - t0;
    shell_write_errors(&bad1, &fix1);
    /* each attempt = one 4096-bit write scan + one 4096-bit read scan */
    uint32_t scans = 2 * (n + (bad1 - bad0));
    snprintf(msg, len,
             "%d x 512-byte writes at %lu ns TCK phase (%lu kHz shell, drive %d, irq %s, sync %s): %lu mismatches, %d failed 3x; "
             "%lu scans changed CPU core; %.2f us per bit",
             n, (unsigned long)jtag_get_user_ns(), (unsigned long)shell_clk_khz(), jtag_get_drive(), jtag_get_user_noirq() ? "off" : "on", jtag_get_user_sync() ? "on" : "off",
             (unsigned long)(bad1 - bad0), failed, (unsigned long)(jtag_user_migrations() - mig0), us / (scans * 4096.0));
    ops_session_end();
    return true;
}

/* Boards with more than 8 KB of save RAM (docs/SAVES.md). The NES 2.0 header
 * says so; older iNES headers do not, so those few games are known by the
 * CRC32 of the ROM data after the header (Mesen's game database, NesCartDB).
 * North American releases only (nes-scope). */
static const struct {
    uint32_t crc;
    uint8_t board;
} k_boards[] = {
    {0x2225C20F, SAVE_SOROM}, {0x4642DDA6, SAVE_SOROM}, {0xC6182024, SAVE_SOROM}, /* MMC1 SOROM, 16 KB */
    {0xF011E490, SAVE_32K},                                                       /* MMC5 EWROM, 32 KB */
};

static int board_of(FIL *f, const uint8_t *hdr, bool trainer)
{
    int mapper = (hdr[6] >> 4) | (hdr[7] & 0xF0);
    if ((hdr[7] & 0x0C) == 0x08) { /* NES 2.0: byte 10 = PRG-RAM / PRG-NVRAM shift counts */
        mapper |= (hdr[8] & 0x0F) << 8;
        int vol = hdr[10] & 15 ? 64 << (hdr[10] & 15) : 0, nv = hdr[10] >> 4 ? 64 << (hdr[10] >> 4) : 0;
        if (mapper == 1 && vol == 8192 && nv == 8192 && hdr[5] == 0) return SAVE_SOROM; /* CHR RAM: not SZROM */
        if (mapper == 5 && nv >= 32768) return SAVE_32K;
        return SAVE_PLAIN;
    }
    /* iNES: only the sizes those boards have are worth a CRC (256 KB PRG; SOROM CHR RAM, EWROM 256 KB CHR) */
    if (hdr[4] != 16 || !((mapper == 1 && hdr[5] == 0) || (mapper == 5 && hdr[5] == 32))) return SAVE_PLAIN;
    static TL_SCRATCH uint8_t b[4096];
    uint32_t crc = 0;
    UINT n = 0;
    int64_t t0 = esp_timer_get_time();
    if (f_lseek(f, 16 + (trainer ? 512 : 0)) != FR_OK) return SAVE_PLAIN;
    while (f_read(f, b, sizeof b, &n) == FR_OK && n) crc = esp_rom_crc32_le(crc, b, n);
    printf("save: ROM CRC32 %08lX (%lld ms)\n", (unsigned long)crc, (esp_timer_get_time() - t0) / 1000);
    for (int i = 0; i < (int)(sizeof k_boards / sizeof k_boards[0]); i++)
        if (k_boards[i].crc == crc) return k_boards[i].board;
    return SAVE_PLAIN;
}

/* Battery save restore, inside card_launch (ROM streamed, core still held).
 * iNES byte 6: bit 1 battery, bit 2 trainer (at $7000, inside the save RAM).
 * Also sets the core's cart options (0xB02) for every game, so a SOROM flag
 * never carries over to the next one. All of this is the NES core's (core id
 * 0x02): other cores have no battery saves yet, and 0xB02 means something
 * else to them (docs/CORE_PROTOCOL.md), so it is left alone. */
static uint8_t *s_sav; /* SAVE_MAX, PSRAM */
static void restore_save(const char *rom, const uint8_t *hdr, UINT got, int core_id)
{
    if (core_id != CORE_ID_NES) {
        save_launch(rom, false, SAVE_PLAIN, NULL);
        return;
    }
    bool ines = got == 16 && !memcmp(hdr, "NES\x1A", 4);
    bool battery = ines && (hdr[6] & 2), trainer = ines && (hdr[6] & 4);
    bool v4 = shell_version() >= 4;
    int board = SAVE_PLAIN;
    if (battery && v4) {
        static FIL bf;
        if (f_open(&bf, rom, FA_READ) == FR_OK) {
            board = board_of(&bf, hdr, trainer);
            f_close(&bf);
        }
    }
    /* cart options: [0] SOROM banking, [1] 32 KB battery RAM; a core without them keeps 8 KB */
    uint8_t opt = board == SAVE_SOROM ? 1 : board == SAVE_32K ? 2 : 0;
    if (v4 && shell_creg_w8(0xB02, opt) && shell_creg_r8(0xB02) != opt && board != SAVE_PLAIN) {
        printf("save: this core has no cart options: saving the first 8 KB only\n");
        board = SAVE_PLAIN;
    }
    if (!s_sav) s_sav = heap_caps_malloc(SAVE_MAX, MALLOC_CAP_SPIRAM);
    if (!battery || !v4 || !s_sav || shell_creg_r8(0xA00) != SAVE_SIZE / 1024) {
        save_launch(rom, false, SAVE_PLAIN, NULL);
        return;
    }
    int size = save_bytes(board);
    char dir[260], file[300];
    save_paths(rom, dir, sizeof dir, file, sizeof file);
    memset(s_sav, 0, SAVE_MAX);
    char src[300]; /* an interrupted write: the old save (NAME.BAK) when NAME.SAV is missing */
    static FIL sf;
    UINT n = 0;
    bool found = savefile_source(file, src, sizeof src) && f_open(&sf, src, FA_READ) == FR_OK;
    if (found) {
        f_read(&sf, s_sav, size, &n);
        f_close(&sf);
    }
    /* no file: start from zeros (as the mirror does), unless a trainer is there */
    bool ok = true;
    if (found || !trainer)
        for (int off = 0; off < size && ok; off += 512)
            ok = shell_stream_to_core(0x400000 + off, s_sav + off, 512);
    printf("save: %s: %s%s%s\n", file, found ? "restored" : "no save yet",
           board == SAVE_SOROM ? " (SOROM)" : board == SAVE_32K ? " (32 KB)" : "", ok ? "" : " (stream FAILED)");
    save_launch(rom, ok, board, s_sav);
}

/* Write a save: <dir>/SAVES/NAME.SAV replaced through NAME.TMP and NAME.BAK
 * (savefile.c), so a failure or a power cut at any point leaves the old save
 * or the new one. */
bool card_save_write(const char *rom, const uint8_t *data, int len, char *msg, size_t n)
{
    msg[0] = 0;
    if (!card_begin_for(OPS_SAVE, msg, n)) return false;
    if (shell_version() < 4) {
        snprintf(msg, n, "the running core's shell cannot write the card (v%d)", shell_version());
        end();
        return false;
    }
    s_writable = true;
    char vol[3] = {rom[0], ':', 0};
    char dir[260], file[300];
    save_paths(rom, dir, sizeof dir, file, sizeof file);
    static FATFS fs;
    FRESULT r = f_mount(&fs, vol, 1);
    if (r == FR_OK) {
        r = f_mkdir(dir);
        if (r == FR_EXIST) r = FR_OK;
    }
    if (r == FR_OK) r = savefile_replace(file, data, (UINT)len);
    f_mount(NULL, vol, 0);
    if (r == FR_OK) snprintf(msg, n, "saved %s", file);
    else snprintf(msg, n, "%s: %s", file, fr_str(r));
    end();
    return r == FR_OK;
}

bool card_gameopt_read(const char *rom, int core, char *out, size_t cap, char *msg, size_t n)
{
    out[0] = 0;
    msg[0] = 0;
    if (!(rom[0] >= '0' && rom[0] <= '1' && rom[1] == ':')) return snprintf(msg, n, "bad path"), false;
    if (!begin(msg, n)) return false;
    char vol[3] = {rom[0], ':', 0};
    static FATFS fs;
    bool ok = f_mount(&fs, vol, 1) == FR_OK;
    if (ok) gameopt_read_mounted(rom, core, out, cap);
    else snprintf(msg, n, "card not readable");
    f_mount(NULL, vol, 0);
    end();
    return ok;
}

/* text "" deletes the file (every per-game option on Auto); otherwise
 * NAME.TMP, then renamed over the old file, as battery saves are */
bool card_gameopt_write(const char *rom, int core, const char *text, char *msg, size_t n)
{
    msg[0] = 0;
    if (core < 0 || !(rom[0] >= '0' && rom[0] <= '1' && rom[1] == ':')) return snprintf(msg, n, "bad path or core"), false;
    if (!begin(msg, n)) return false;
    if (shell_version() < 4) {
        snprintf(msg, n, "the running core's shell cannot write the card (v%d)", shell_version());
        end();
        return false;
    }
    s_writable = true;
    char vol[3] = {rom[0], ':', 0};
    char dir[260], file[300], tmp[300];
    gameopt_paths(rom, core, dir, sizeof dir, file, sizeof file);
    snprintf(tmp, sizeof tmp, "%s/OPTIONS.TMP", dir);
    static FATFS fs;
    static FIL f;
    FRESULT r = f_mount(&fs, vol, 1);
    size_t len = strlen(text);
    if (r == FR_OK && !len) {
        r = f_unlink(file);
        if (r == FR_NO_FILE || r == FR_NO_PATH) r = FR_OK;
    } else {
        if (r == FR_OK) {
            r = f_mkdir(dir);
            if (r == FR_EXIST) r = FR_OK;
        }
        UINT wr = 0;
        if (r == FR_OK) r = f_open(&f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
        if (r == FR_OK) {
            r = f_write(&f, text, len, &wr);
            FRESULT rc = f_close(&f);
            if (r == FR_OK) r = rc;
            if (r == FR_OK && wr != len) r = FR_DENIED;
        }
        if (r == FR_OK) {
            r = f_unlink(file);
            if (r == FR_NO_FILE) r = FR_OK;
        }
        if (r == FR_OK) r = f_rename(tmp, file);
    }
    f_mount(NULL, vol, 0);
    if (r == FR_OK) snprintf(msg, n, len ? "saved %s" : "%s: back to Auto", file);
    else snprintf(msg, n, "%s: %s", file, fr_str(r));
    printf("cardfs: game options: %s\n", msg);
    end();
    return r == FR_OK;
}

/* Console self-test of the card write path: random 8 KB to
 * 0:/ROMS/NES/SAVES/TLTEST.SAV, read back, compare, delete. */
bool card_save_test(char *msg, size_t n)
{
    static TL_SCRATCH uint8_t pat[SAVE_SIZE], chk[SAVE_SIZE];
    const char *rom = "0:/ROMS/NES/TLTEST.NES";
    for (int i = 0; i < SAVE_SIZE; i += 4) {
        uint32_t r = esp_random();
        memcpy(pat + i, &r, 4);
    }
    int64_t t0 = esp_timer_get_time();
    if (!card_save_write(rom, pat, SAVE_SIZE, msg, n)) return false;
    int64_t t_w = esp_timer_get_time() - t0;
    if (!begin(msg, n)) return false;
    s_writable = true;
    char dir[260], file[300];
    save_paths(rom, dir, sizeof dir, file, sizeof file);
    static FATFS fs;
    static FIL f;
    UINT got = 0;
    FRESULT r = f_mount(&fs, "0:", 1);
    if (r == FR_OK) r = f_open(&f, file, FA_READ);
    if (r == FR_OK) {
        r = f_read(&f, chk, SAVE_SIZE, &got);
        f_close(&f);
    }
    bool same = r == FR_OK && got == SAVE_SIZE && !memcmp(pat, chk, SAVE_SIZE);
    FRESULT ru = r == FR_OK ? f_unlink(file) : r;
    f_mount(NULL, "0:", 0);
    snprintf(msg, n, "%s: write %lld ms, read back %u bytes: %s; deleted: %s", file, t_w / 1000, got,
             same ? "MATCH" : "MISMATCH", fr_str(ru));
    end();
    return same && ru == FR_OK;
}

/* Stream a file from the card into the running core (shell stream port, from
 * address 0), with core_ctrl[0] held while it streams. The file's cluster runs
 * come from FatFs fast seek, so the ROM data never crosses the JTAG link.
 * Afterwards core_status is read back; status_ok_mask bits must all be set. */
static uint32_t s_launch_status, s_launch_info;
static int s_launch_core = -1;
static bool s_launch_streamed;
bool card_launch_streamed(void) { return s_launch_streamed; }
uint32_t card_launch_status(void) { return s_launch_status; }
uint32_t card_launch_info(void) { return s_launch_info; }
int card_launch_core_id(void) { return s_launch_core; }

/* The load contract (docs/CORE_PROTOCOL.md, "Loading a file"): core_ctrl[0]
 * held; the exact file length at 0xB04-0xB07 (little-endian) before the
 * first byte, for cores that answer there; the file streamed from address 0
 * in whole sectors (bytes past the length are padding); per-core settings;
 * release. The core's options (its own, coreopt.c, included) and its
 * verdict on the file are final at the release, and core_status says it
 * 20 ms later. */
#define R_MEDIA_LEN 0xB04
#define R_FAIL_MSG 0xB20 /* the core's own reason a file cannot run, NUL-terminated */

/* <rom dir>/OPTS/NAME.Cnn (nn: the shell core id in hex) */
static void gameopt_paths(const char *rom, int core, char *dir, size_t dn, char *file, size_t fn)
{
    const char *sl = strrchr(rom, '/');
    int dl = sl ? (int)(sl - rom) : 0;
    const char *name = sl ? sl + 1 : rom;
    const char *dot = strrchr(name, '.');
    int nl = dot ? (int)(dot - name) : (int)strlen(name);
    snprintf(dir, dn, "%.*s/OPTS", dl, rom);
    snprintf(file, fn, "%.*s/OPTS/%.*s.C%02X", dl, rom, nl, name, core & 0xFF);
}

/* the file's text (volume mounted); "" when there is none or it cannot be read */
static void gameopt_read_mounted(const char *rom, int core, char *out, size_t cap)
{
    char dir[260], file[300];
    static FIL f;
    out[0] = 0;
    if (core < 0) return;
    gameopt_paths(rom, core, dir, sizeof dir, file, sizeof file);
    UINT got = 0;
    if (f_open(&f, file, FA_READ) != FR_OK) return;
    if (f_read(&f, out, cap - 1, &got) != FR_OK) got = 0;
    f_close(&f);
    out[got] = 0;
}

static char s_fail_msg[32];
const char *card_launch_core_msg(void) { return s_fail_msg; }

/* bit 1 ("cannot run"): the core's own message, printable ASCII up to the
 * first NUL, or "" (the generic message then) */
static void read_fail_msg(void)
{
    uint8_t m[32];
    s_fail_msg[0] = 0;
    if (shell_version() < 3 || !shell_creg_read(R_FAIL_MSG, m, 31)) return;
    m[31] = 0;
    int k = 0;
    while (m[k] && k < 31) {
        if (m[k] < 0x20 || m[k] > 0x7E) return;
        k++;
    }
    memcpy(s_fail_msg, m, k + 1);
}

/* ---- system ROMs (sysrom.h; docs/CORE_PROTOCOL.md, "System ROMs") ---- */
static char s_reason[128];               /* a system ROM's problem, naming the file */
const char *card_launch_reason(void) { return s_reason; }
static uint8_t s_sysdesc[SYSROM_DESC_LEN];
static int s_sys_have;                   /* the last launch's core: 1 has a descriptor, 0 none, -1 unknown */
int card_launch_sysdesc(const uint8_t **d)
{
    if (d) *d = s_sys_have > 0 ? s_sysdesc : NULL;
    return s_sys_have;
}

/* Each ROM on the mounted volume vol, with exactly its size (step 1). */
static bool sys_check(const char *vol, const sysrom_t *r, int nr)
{
    static FILINFO fi;
    char p[SYSROM_PATH + 4];
    for (int i = 0; i < nr; i++) {
        snprintf(p, sizeof p, "%s/%s", vol, r[i].path);
        if (f_stat(p, &fi) != FR_OK || (fi.fattrib & AM_DIR)) {
            snprintf(s_reason, sizeof s_reason, "Missing %s", r[i].path);
            return false;
        }
        if (fi.fsize != r[i].size) {
            const char *nm = strrchr(r[i].path, '/') + 1;
            snprintf(s_reason, sizeof s_reason, "%s: %lu bytes, needs %lu", nm, (unsigned long)fi.fsize,
                     (unsigned long)r[i].size);
            return false;
        }
    }
    return true;
}

/* The volume for the system ROMs: the file's, or with no file the first one
 * that has the first ROM's folder. Mounted into fs on success. */
static bool sys_volume(const char *path, const sysrom_t *r, FATFS *fs, char vol[3])
{
    if (path[0]) {
        vol[0] = path[0], vol[1] = ':', vol[2] = 0;
        return f_mount(fs, vol, 1) == FR_OK;
    }
    static FILINFO fi;
    char d[SYSROM_PATH + 4];
    const char *sl = strrchr(r[0].path, '/');
    for (int v = 0; v < 2; v++) {
        vol[0] = (char)('0' + v), vol[1] = ':', vol[2] = 0;
        if (f_mount(fs, vol, 1) != FR_OK) continue;
        snprintf(d, sizeof d, "%s/%.*s", vol, (int)(sl - r[0].path), r[0].path);
        if (f_stat(d, &fi) == FR_OK && (fi.fattrib & AM_DIR)) return true;
        f_mount(NULL, vol, 0);
    }
    snprintf(s_reason, sizeof s_reason, "Missing %s", r[0].path);
    return false;
}

/* Stream an open file (link map built) whole, in sectors, from stream address addr. */
static bool stream_file(FATFS *fs, const DWORD *clmt, uint32_t sectors, uint32_t addr)
{
    uint32_t left = sectors, done = 0;
    bool ok = true;
    for (int i = 1; ok && left && clmt[i]; i += 2) {
        uint32_t ncl = clmt[i], cl = clmt[i + 1];
        uint32_t lba = fs->database + (cl - 2) * fs->csize, cnt = ncl * fs->csize;
        if (cnt > left) cnt = left;
        ok = sd_stream(lba, cnt, addr + done * 512);
        done += cnt;
        left -= cnt;
    }
    return ok && !left;
}

bool card_sysrom_check(const uint8_t *desc, const char *path, char *msg, size_t n)
{
    static sysrom_t r[SYSROM_MAX];
    s_reason[0] = 0;
    msg[0] = 0;
    int nr = sysrom_parse(desc, SYSROM_DESC_LEN, r, SYSROM_MAX);
    if (nr <= 0) return true; /* none (or broken: the launch itself says so, from the core's own copy) */
    if (!begin(msg, n)) return false;
    static FATFS fs;
    char vol[3];
    bool ok = sys_volume(path, r, &fs, vol);
    if (ok) {
        ok = sys_check(vol, r, nr);
        f_mount(NULL, vol, 0);
    }
    if (!ok) snprintf(msg, n, "%s", s_reason[0] ? s_reason : "the card could not be read");
    end();
    return ok;
}

/* ---- arcade sets from MAME zips (arcade.h; tangCade docs/LOADING.md) ---- */

#define R_SET_NO 0xB09 /* the set number, the index in the running core's own list; 255 none */
#define R_OPT_LOADED 0xB0A /* AS2: bit k = the set's k-th optional file arrived complete (read after release) */

static bool is_zip(const char *p)
{
    size_t l = strlen(p);
    return l > 4 && !strcasecmp(p + l - 4, ".zip");
}

static bool fat_read(void *ctx, uint32_t off, void *dst, uint32_t len)
{
    UINT got = 0;
    return f_lseek((FIL *)ctx, off) == FR_OK && f_read((FIL *)ctx, dst, len, &got) == FR_OK && got == len;
}

int card_sets_read(uint8_t *t)
{
    if (shell_version() < 3) return 0;
    if (shell_creg_r8(AS1_REG) < 0 && shell_creg_r8(AS1_REG) < 0) return 0;
    memset(t, 0, AS1_BYTES);
    for (int off = 0; off < AS1_BYTES; off += 512) {
        if (!shell_creg_block_read(AS1_REG + off, t + off, 512)) return -1;
        if (memchr(t + off, 0, 512)) break;
    }
    return 1;
}

/* The checked files of one set, kept from the check before the core was
 * configured (card_zip_preflight) for the launch, and after it for Reset
 * game: no zip read again while they are the same set lines. */
static struct {
    uint8_t *buf;
    char path[260];
    as1_list_t *list; /* the list the files were checked against */
    int set;
    bool pending;     /* a preflight for the launch to come */
    uint8_t present[AS1_SET_FILES]; /* each file was found (an optional one may be absent): Reset game streams the same */
} s_kb;

/* s_kb is changed by the menu task (launches) and by whichever task
 * replaces the running core (zip_left, from ops.c): one at a time */
static SemaphoreHandle_t kb_mx(void)
{
    static StaticSemaphore_t b;
    static SemaphoreHandle_t m;
    if (!m) m = xSemaphoreCreateMutexStatic(&b);
    return m;
}

void card_zip_forget(void)
{
    xSemaphoreTake(kb_mx(), portMAX_DELAY);
    free(s_kb.buf);
    s_kb.buf = NULL;
    s_kb.path[0] = 0;
    s_kb.pending = false;
    xSemaphoreGive(kb_mx());
}

/* the running core is being replaced (ops_on_replace, inside the ops lock,
 * so no launch is streaming from it): the game is left, its kept files go;
 * a preflight waiting for its own core's load stays */
static void zip_left(void)
{
    xSemaphoreTake(kb_mx(), portMAX_DELAY);
    bool go = !s_kb.pending;
    xSemaphoreGive(kb_mx());
    if (go) card_zip_forget();
}
static void zip_hook(void)
{
    static bool on;
    if (!on) ops_on_replace(zip_left), on = true;
}

/* Set s_reason from a list read and parse; false when no set can be used. */
static bool set_reason(int got, int ns, int bad, int set, const char *zname)
{
    if (got < 0) snprintf(s_reason, sizeof s_reason, "The core's set list could not be read");
    else if (ns == 0) snprintf(s_reason, sizeof s_reason, "This core does not run arcade sets");
    else if (ns < 0 && bad) snprintf(s_reason, sizeof s_reason, "The core's set list is broken: line %d", bad);
    else if (ns < 0) snprintf(s_reason, sizeof s_reason, "The core's set list is broken");
    else if (set < 0) snprintf(s_reason, sizeof s_reason, "%s is not a set this core runs", zname);
    return !s_reason[0];
}

/* The set's files from the zip at path (volume mounted) and the set's other
 * zips in its folder, checked, into a new buffer (*out). False: s_reason. */
static bool zip_extract(const char *path, const as1_list_t *list, int set, uint8_t **out, uint8_t *present)
{
    const as1_set_t *st = &list->set[set];
    const char *sl = strrchr(path, '/');
    const char *zname = sl ? sl + 1 : path;
    static FIL zf[1 + AS1_MAX_ZIPS];
    arc_src_t src[1 + AS1_MAX_ZIPS];
    char znames[1 + AS1_MAX_ZIPS][24];
    const char *zn[1 + AS1_MAX_ZIPS];
    bool open[1 + AS1_MAX_ZIPS] = {false};
    int nz = 1 + st->nzip;
    bool ok = true;
    int64_t t0 = esp_timer_get_time();
    for (int k = 0; ok && k < nz; k++) {
        char p[300];
        if (k == 0) snprintf(p, sizeof p, "%s", path);
        else snprintf(p, sizeof p, "%.*s/%s.zip", (int)(zname - path - 1), path, st->zip[k - 1]);
        snprintf(znames[k], sizeof znames[k], "%s", k ? strrchr(p, '/') + 1 : zname);
        zn[k] = znames[k];
        FRESULT r = f_open(&zf[k], p, FA_READ);
        open[k] = r == FR_OK;
        src[k] = (arc_src_t){&zf[k], open[k] ? (uint32_t)f_size(&zf[k]) : 0, fat_read, open[k]};
        if (k == 0 && !open[k]) {
            ok = false;
            snprintf(s_reason, sizeof s_reason, "%s: %s", zname, r == FR_NO_FILE ? "not on the card" : fr_str(r));
        } else if (k > 0 && !open[k] && r != FR_NO_FILE && r != FR_NO_PATH) {
            /* another zip that is there but cannot be read: never taken as absent (an
             * optional file would quietly fall back); only "not found" is absent */
            ok = false;
            snprintf(s_reason, sizeof s_reason, "%s: %s", znames[k], fr_str(r));
        }
    }
    uint8_t *buf = NULL;
    if (ok && !(buf = heap_caps_malloc(st->bytes, MALLOC_CAP_SPIRAM))) {
        ok = false;
        snprintf(s_reason, sizeof s_reason, "Out of memory for %s (%lu KB)", zname, (unsigned long)(st->bytes / 1024));
    }
    char why[sizeof s_reason];
    if (ok && !arc_extract(list, set, src, zn, nz, buf, present, why, sizeof why)) {
        ok = false;
        snprintf(s_reason, sizeof s_reason, "%s", why);
    }
    for (int k = 0; k < nz; k++)
        if (open[k]) f_close(&zf[k]);
    /* the console record of the S3's own inflate: every file, checked again here */
    for (int i = 0, off = 0; ok && i < st->nfiles; i++) {
        const as1_file_t *f = &list->file[st->first + i];
        if (!present[i]) {
            printf("arcade: %s %s: optional, absent: skipped\n", zname, f->name);
            off += f->size;
            continue;
        }
        uint32_t crc = esp_rom_crc32_le(0, buf + off, f->size);
        printf("arcade: %s %s: %lu bytes at buffer %d, CRC %08lx %s%s\n", zname, f->name, (unsigned long)f->size, off,
               (unsigned long)crc, crc == f->crc ? "OK" : "WRONG", f->opt ? " (optional, loaded)" : "");
        off += f->size;
    }
    if (ok)
        printf("arcade: %s: set %s, %d files, %lu bytes extracted and checked in %lld ms\n", zname, st->name, st->nfiles,
               (unsigned long)st->bytes, (esp_timer_get_time() - t0) / 1000);
    else {
        printf("arcade: %s: %s\n", zname, s_reason);
        free(buf);
        buf = NULL;
    }
    *out = buf;
    return ok;
}

static bool kb_list(void)
{
    if (!s_kb.list) s_kb.list = heap_caps_malloc(sizeof *s_kb.list, MALLOC_CAP_SPIRAM);
    return s_kb.list != NULL;
}

bool card_zip_preflight(const uint8_t *kept, const char *path, char *msg, size_t n)
{
    zip_hook();
    s_reason[0] = 0;
    msg[0] = 0;
    card_zip_forget();
    const char *sl = strrchr(path, '/');
    const char *zname = sl ? sl + 1 : path;
    char set_name[24];
    snprintf(set_name, sizeof set_name, "%.*s", (int)(strlen(zname) - 4), zname);
    if (!kb_list()) {
        snprintf(s_reason, sizeof s_reason, "Out of memory for the set list");
        snprintf(msg, n, "%s: %s", path, s_reason);
        return false;
    }
    int bad = 0, ns = as1_parse(kept, AS1_BYTES, s_kb.list, &bad);
    int set = ns > 0 ? as1_find(s_kb.list, set_name) : -1;
    if (!set_reason(1, ns, bad, set, zname)) {
        snprintf(msg, n, "%s: %s", path, s_reason);
        return false;
    }
    if (!begin(msg, n)) return false;
    static FATFS fs;
    char vol[3] = {path[0], ':', 0};
    bool ok = f_mount(&fs, vol, 1) == FR_OK;
    if (!ok) snprintf(s_reason, sizeof s_reason, "The card could not be read");
    uint8_t *buf = NULL;
    static uint8_t present[AS1_SET_FILES];
    if (ok) ok = zip_extract(path, s_kb.list, set, &buf, present);
    f_mount(NULL, vol, 0);
    if (ok) { /* kept before the session ends: inside the ops lock, as zip_left runs */
        xSemaphoreTake(kb_mx(), portMAX_DELAY);
        s_kb.buf = buf;
        memcpy(s_kb.present, present, sizeof present);
        snprintf(s_kb.path, sizeof s_kb.path, "%s", path);
        s_kb.set = set;
        s_kb.pending = true;
        xSemaphoreGive(kb_mx());
    }
    end();
    if (!ok) {
        snprintf(msg, n, "%s: %s", path, s_reason);
        return false;
    }
    snprintf(msg, n, "%s: every file checked", path);
    return true;
}

/* the running core's list, as the last zip launch read it (for the kept copy) */
static int s_sets_state;
static char s_sets_reason[64];
static uint8_t *s_sets_text; /* AS1_BYTES, PSRAM */
int card_launch_sets(const uint8_t **text, const char **reason)
{
    if (text) *text = s_sets_text;
    if (reason) *reason = s_sets_reason;
    return s_sets_state;
}

/* card_launch for a .zip, in a core already configured (menu.c launch()):
 * the set named by the zip, from the running core's own list. With a
 * preflight for this launch (card_zip_preflight, from the kept list) its
 * set lines must still be the running core's ("The arcade core changed"
 * otherwise, nothing streamed), and its files are used. Without one (a test
 * core, a core never read) the files are found, inflated and checked now,
 * before anything is streamed. Then: hold, stream each file to each of its
 * addresses, the set number at 0xB09, options, volume, release. Any problem
 * with the list or the files goes to card_launch_reason(), so the menu core
 * comes back with the failed-launch screen. The files stay kept for Reset
 * game (card_zip_forget frees them). */
/* An arcade core's save (tangCade digdug/docs/DESIGN.md "On the card"), inside
 * launch_zip with the card mounted and the core held, after the ROMs: the core
 * mirrors an n-byte save when 0xA00 (KB) reads 0 and 0xA03/0xA04 give n
 * (1-1023). The file is <dir>/SAVES/<zip name>.SAV, exactly n bytes; it is
 * streamed to 0x400000 when restore is set (a fresh core). Reset game keeps the
 * core and its chip, so nothing is streamed then (the S3 saved it just before).
 * No file: the core's blank (0xFF) stands. A file of another size is left on
 * the card, not restored, and not overwritten (saving is off for this launch). */
#define ASAV_MAX 1024
static uint8_t *s_asav, *s_blank; /* ASAV_MAX each, PSRAM (internal RAM is short: the console's task needs it) */
static bool s_clear_next;
void card_arcade_clear_next(void) { s_clear_next = true; }
/* clear: Clear high scores, the core's blank streamed whatever the card holds
 * (the file keeps its old contents as the save engine's baseline until
 * save_clear() writes the blank) */
static bool arcade_save(const char *path, bool restore, bool clear)
{
    int kb = shell_creg_r8(0xA00), lo = kb == 0 ? shell_creg_r8(0xA03) : -1, hi = lo >= 0 ? shell_creg_r8(0xA04) : -1;
    int size = lo >= 0 && hi >= 0 ? lo | hi << 8 : 0;
    if (!s_asav) s_asav = heap_caps_malloc(2 * ASAV_MAX, MALLOC_CAP_SPIRAM), s_blank = s_asav ? s_asav + ASAV_MAX : NULL;
    if (size <= 0 || size > ASAV_MAX || !s_asav) {
        if (size > 0 && !s_asav) printf("save: no memory for the arcade save\n");
        save_launch(path, false, SAVE_PLAIN, NULL);
        return true;
    }
    char dir[260], file[300];
    save_paths(path, dir, sizeof dir, file, sizeof file);
    memset(s_asav, 0xFF, size);
    char src[300]; /* an interrupted write: the old save (NAME.BAK) when NAME.SAV is missing */
    static FILINFO fi;
    static FIL sf;
    UINT got = 0;
    bool found = savefile_source(file, src, sizeof src) && f_stat(src, &fi) == FR_OK;
    if (found && fi.fsize != (FSIZE_t)size) {
        printf("save: %s is %lu bytes, the core's save is %d: not restored, left as it is; this game is not saved\n", file,
               (unsigned long)fi.fsize, size);
        save_launch(path, false, SAVE_PLAIN, NULL);
        return true;
    }
    if (found && (f_open(&sf, src, FA_READ) != FR_OK || f_read(&sf, s_asav, size, &got) != FR_OK || got != (UINT)size)) {
        f_close(&sf);
        printf("save: %s could not be read: not restored; this game is not saved\n", file);
        save_launch(path, false, SAVE_PLAIN, NULL);
        return true;
    }
    if (found) f_close(&sf);
    bool ok = true;
    if (clear) {
        memset(s_blank, 0xFF, size);
        ok = shell_stream_to_core(0x400000, s_blank, size);
    } else if (found && restore)
        ok = shell_stream_to_core(0x400000, s_asav, size);
    printf("save: %s: %s (%d bytes)%s\n", file,
           clear ? "cleared in the core (Clear high scores)" : !found ? "no save yet" : restore ? "restored" : "kept in the core (Reset)",
           size, ok ? "" : " (stream FAILED)");
    if (ok) save_launch_arcade(path, s_asav, size);
    else save_launch(path, false, SAVE_PLAIN, NULL);
    return ok;
}

static bool launch_zip(const char *path, uint32_t status_ok_mask, char *msg, size_t n)
{
    static as1_list_t *list;
    zip_hook();
    s_sets_state = STORAGE_SETS_NONE;
    s_sets_reason[0] = 0;
    bool pending = s_kb.pending;
    s_kb.pending = false;
    bool clear = s_clear_next; /* this launch only */
    s_clear_next = false;
    if (!list) list = heap_caps_malloc(sizeof *list, MALLOC_CAP_SPIRAM);
    if (!s_sets_text) s_sets_text = heap_caps_malloc(AS1_BYTES, MALLOC_CAP_SPIRAM);
    if (!list || !s_sets_text || !kb_list()) {
        snprintf(s_reason, sizeof s_reason, "Out of memory for the set list");
        snprintf(msg, n, "%s: %s", path, s_reason);
        return false;
    }
    if (!begin(msg, n)) return false;
    int64_t t0 = esp_timer_get_time();
    uint32_t st0 = 0;
    if (shell_cmd(SH_STATUS, 0, &st0)) s_launch_core = (int)((st0 >> 24) & 0xFF);
    /* the set: the zip's name, without .zip, in the running core's list */
    const char *sl = strrchr(path, '/');
    const char *zname = sl ? sl + 1 : path;
    char set_name[24];
    snprintf(set_name, sizeof set_name, "%.*s", (int)(strlen(zname) - 4), zname);
    int bad = 0, set = -1, got = card_sets_read(s_sets_text);
    int ns = got > 0 ? as1_parse(s_sets_text, AS1_BYTES, list, &bad) : 0;
    if (ns > 0) set = as1_find(list, set_name);
    /* what the running core said, for the kept copy (a read that failed says nothing) */
    if (ns > 0) s_sets_state = STORAGE_SETS_OK;
    else if (got >= 0) {
        s_sets_state = STORAGE_SETS_BAD;
        snprintf(s_sets_reason, sizeof s_sets_reason, ns < 0 ? "set list broken (line %d)" : "no set list", bad);
    }
    bool same = s_kb.buf && set >= 0 && !strcmp(s_kb.path, path) && arc_set_equal(s_kb.list, s_kb.set, list, set);
    if (pending && got >= 0 && !same) { /* the core is not what the kept list said */
        snprintf(s_reason, sizeof s_reason, "The arcade core changed; the library was updated");
        card_zip_forget();
    } else
        set_reason(got, ns, bad, set, zname);
    if (s_reason[0]) {
        snprintf(msg, n, "%s: %s", path, s_reason);
        end();
        return false;
    }
    const as1_set_t *st = &list->set[set];
    static FATFS fs;
    char vol[3] = {path[0], ':', 0};
    bool ok = f_mount(&fs, vol, 1) == FR_OK; /* the per-game options, and the files when not kept */
    if (!ok) snprintf(s_reason, sizeof s_reason, "The card could not be read");
    if (ok && !same) { /* not checked yet (or changed): now, before anything is streamed */
        card_zip_forget();
        uint8_t *buf = NULL;
        static uint8_t present[AS1_SET_FILES];
        ok = zip_extract(path, list, set, &buf, present);
        if (ok) {
            s_kb.buf = buf;
            memcpy(s_kb.present, present, sizeof present);
            snprintf(s_kb.path, sizeof s_kb.path, "%s", path);
            memcpy(s_kb.list, list, sizeof *list);
            s_kb.set = set;
        }
    } else if (ok)
        printf("arcade: %s: set %s, %s\n", zname, st->name, pending ? "the files checked before the core was loaded" : "the files kept from this game's launch");
    int64_t t1 = esp_timer_get_time();
    /* everything checked: hold, stream each file to each of its addresses */
    if (ok) ok = shell_cmd(SH_CORE_CTRL, 1, NULL);
    for (int i = 0, off = 0; ok && i < st->nfiles; i++) {
        const as1_file_t *f = &list->file[st->first + i];
        if (!s_kb.present[i]) { /* an optional file that was absent: nothing to its addresses */
            off += f->size;
            continue;
        }
        for (int a = 0; ok && a < f->naddr; a++)
            for (uint32_t o = 0; ok && o < f->size; o += 512) {
                int k = f->size - o < 512 ? (int)(f->size - o) : 512;
                ok = shell_stream_to_core(f->addr[a] + o, s_kb.buf + off + o, k);
            }
        if (!ok) snprintf(msg, n, "%s: streaming %s failed", path, f->name);
        off += f->size;
    }
    if (ok && shell_version() >= 4 && !arcade_save(path, !(same && !pending), clear)) {
        ok = false;
        snprintf(msg, n, "%s: streaming the save failed", path);
    }
    if (ok) {
        uint8_t sn = (uint8_t)set;
        ok = shell_creg_w8(R_SET_NO, sn) && shell_creg_r8(R_SET_NO) == sn;
        if (!ok) snprintf(msg, n, "%s: the core did not take the set number", path);
    }
    if (ok && shell_version() >= 3) shell_creg_w8(0x800, (uint8_t)volume_get());
    static char gtext[512];
    gtext[0] = 0;
    if (ok) gameopt_read_mounted(path, s_launch_core, gtext, sizeof gtext);
    if (ok && !coreopt_launch(s_launch_core, gtext)) {
        ok = false;
        snprintf(msg, n, "%s: the core's options could not be set", path);
    }
    if (ok && !shell_cmd(SH_CORE_CTRL, 0, NULL)) { /* release: the core checks every region, then starts */
        ok = false;
        snprintf(msg, n, "%s: the release command failed (the core stays held)", path);
    }
    if (s_reason[0]) snprintf(msg, n, "%s: %s", path, s_reason);
    if (ok) {
        uint32_t s = 0;
        s_launch_streamed = true;
        vTaskDelay(pdMS_TO_TICKS(20));
        ok = shell_cmd(SH_STATUS, 0, &s) && (((s >> 8) & status_ok_mask) == status_ok_mask) && !((s >> 8) & 2);
        s_launch_status = (s >> 8) & 0xFFFF;
        if (s_launch_status & 2) read_fail_msg();
        /* optional files: the core's 0xB0A (bit k: the set's k-th optional file
         * loaded) must agree with what was streamed (CORE_PROTOCOL.md "Arcade sets") */
        uint8_t want = 0;
        int nopt = 0;
        for (int i = 0; i < st->nfiles; i++)
            if (list->file[st->first + i].opt) {
                if (s_kb.present[i]) want |= 1u << nopt; /* at most AS2_MAX_OPT (the parser) */
                printf("arcade: %s: optional %s %s\n", zname, list->file[st->first + i].name, s_kb.present[i] ? "loaded" : "absent");
                nopt++;
            }
        if (ok && nopt) {
            int got = shell_creg_r8(R_OPT_LOADED);
            uint8_t mask = (uint8_t)((1u << nopt) - 1);
            if (got < 0 || ((uint8_t)got & mask) != want) {
                ok = false;
                snprintf(s_reason, sizeof s_reason, "the core's optional files (0x%02X) disagree with the stream (0x%02X)",
                         got < 0 ? 0xFF : got & mask, want);
                printf("arcade: %s: %s\n", zname, s_reason);
            }
        }
        uint32_t lo = 0;
        if (shell_cmd(SH_INFO_LO, 0, &lo)) s_launch_info = (lo >> 8) & 0xFFFF;
        snprintf(msg, n, "%s: set %s (%d), %lu bytes %s in %lld ms, streamed in %lld ms; core %s (status 0x%04lX)", path,
                 st->name, set, (unsigned long)st->bytes, same ? "kept" : "checked", (t1 - t0) / 1000,
                 (esp_timer_get_time() - t1) / 1000,
                 ok ? "accepted it" : (s >> 8) & 2 ? "cannot run it" : "did NOT report success", (unsigned long)((s >> 8) & 0xFFFF));
        if (!ok && s_reason[0]) snprintf(msg, n, "%s: %s", path, s_reason);
    } else if (!msg[0])
        snprintf(msg, n, "%s: failed (see console)", path);
    f_mount(NULL, vol, 0);
    end();
    return ok;
}

/* path "" launches the core with no file: only for a core with system ROMs
 * (the length is then 0). */
static bool blank_header(const struct extent *e)
{
    static uint8_t sector[512];
    for(unsigned i=0;i<8;i++)
        if(!sd_native_read(e->base+i,sector) || !setup_blank(sector)) return false;
    return true;
}

#include "reinstall.inc"

// 0 refuses, 1 requires fresh local erase consent, 2 continues normal boot.
static int setup_action(const struct extent *e, bool reinstall)
{
    static uint8_t sb[1024];
    uint8_t saved[16];
    if(lease_active() || (lease_dirty() && !lease_installer()))return 0;
    if(reinstall) return reinstall_allowed(e);
    if(!location_ok(e,false,false))return 0;
    if(setup_new())return !lease_dirty() && blank_header(e);
    if(!setup_pending(saved))return 0;
    if(memcmp(saved,e->cid,16))return blank_header(e);
    if(!sd_native_read(e->base+2,sb) || !sd_native_read(e->base+3,sb+512))return 0;
    if(setup_volume(sb))return 2;
    if(!location_ok(e,false,true))return 0;
    // A foreign ext4 UUID is never an interrupted copy of this image.
    if(sb[56]==0x53 && sb[57]==0xef && memcmp(sb+104,setup_uuid,16))return 0;
    return 1;
}

// Called only after checking all three images and revalidating the layout.
static bool commit_setup(const struct extent *e,const linux_approval *approved)
{
    if (!location_approved(e,approved->key)) return false;
    if (approved->reinstall) return reinstall_begin(e);
    return setup_action(e,false)==1 && location_ok(e,true,false) && setup_stage(approved->key);
}

int card_setup_preview(linux_approval *request,char *msg,size_t n)
{
    struct extent e={0};
    if(!begin(msg,n))return false;
    uint32_t st;
    int ok=0;
    if(shell_cmd(SH_STATUS,0,&st) && st>>24==1 &&
       sd_extent_identity(e.cid) && native_begin(&e,s_sd.sectors)){
        ok=setup_action(&e,request->reinstall);
        if(!native_confirm(&e))ok=0;
    }
    if(ok)location_key(request->key,&e);
    else if(request->reinstall)snprintf(msg,n," Check original Linux card and partition 3");
    else snprintf(msg,n," Need unused 16 GiB Linux partition in slot 3");
    end();
    return ok;
}

static bool launch_file(const char *path,uint32_t status_ok_mask,char *msg,size_t n,
                        const linux_approval *approved);
bool card_launch(const char *path,uint32_t mask,char *msg,size_t n)
{
    return launch_file(path,mask,msg,n,NULL);
}
bool card_setup_install(const linux_approval *request,char *msg,size_t n)
{
    return request && launch_file(TL_INSTALL,1,msg,n,request);
}
static bool launch_file(const char *path,uint32_t status_ok_mask,char *msg,size_t n,
                        const linux_approval *approved)
{
    tl_launch_set("");
    s_launch_status = s_launch_info = 0;
    s_launch_core = -1;
    s_launch_streamed = false;
    s_fail_msg[0] = 0;
    s_reason[0] = 0;
    s_sys_have = -1;
    s_sets_state = STORAGE_SETS_NONE; /* set by a zip launch only */
    coreopt_forget(); /* the descriptor read below is this launch's, or none */
    msg[0] = 0;
    bool nofile = !path[0];
    const char *what = nofile ? "(no file)" : path;
    if (!nofile && !(path[0] >= '0' && path[0] <= '1' && path[1] == ':')) {
        snprintf(msg, n, "path must start with 0: or 1:");
        return false;
    }
    if (is_zip(path)) return launch_zip(path, status_ok_mask, msg, n); /* an arcade set */
    card_zip_forget(); /* another game: the kept arcade files go */
    struct extent trial = {0};
    check_image checked={0};
    bool request_rw=!strcasecmp(path,TL_NORMAL);
    bool checking=request_rw && lease_next_check();
    bool install=!strcasecmp(path,TL_INSTALL);
    if(install != (approved!=NULL)){
        snprintf(msg,n,"Use Linux setup on the TV");return false;
    }
    static uint8_t sb[1024];
    bool writing=install || request_rw;
    bool ro=writing;
    if(writing && !checking && lease_dirty() && !(install && lease_installer())){
        snprintf(msg,n,"Writable launch disabled or manual check needed");
        return false;
    }
    if(checking)path=TL_CHECK;
    if (!begin_session(OPS_OTHER,msg,n,ro ? &trial : NULL)) return false;
    if(writing) printf("Linux launch %s before seal active=%d dirty=%d installer=%d\n",
                       path,lease_active(),lease_dirty(),lease_installer());
    uint32_t st0 = 0;
    if (shell_cmd(SH_STATUS, 0, &st0)) s_launch_core = (int)((st0 >> 24) & 0xFF);
    /* the core's system ROMs: its own descriptor is the authority */
    static sysrom_t sr[SYSROM_MAX];
    int nsr = 0;
    s_sys_have = sysrom_read_core(s_sysdesc);
    if (s_sys_have > 0) {
        nsr = sysrom_parse(s_sysdesc, sizeof s_sysdesc, sr, SYSROM_MAX);
        if (nsr == 0) s_sys_have = 0; /* not SR1: no descriptor (the core refuses to run without its ROMs anyway) */
    }
    static FATFS fs;
    static FIL f;
    static DWORD clmt[64];
    char vol[3] = {path[0], ':', 0};
    int64_t t0 = esp_timer_get_time();
    bool ok = false, mounted = false;
    uint32_t sectors = 0, sys_kb = 0;
    FRESULT r = FR_OK;
    uint8_t hdr[16] = {0};
    UINT got = 0;
    if (s_sys_have < 0) {
        snprintf(msg, n, "%s: the core's system-ROM list could not be read", what);
        snprintf(s_reason, sizeof s_reason, "The core's system-ROM list could not be read");
    } else if (nsr < 0) {
        snprintf(msg, n, "%s: the core's system-ROM list is broken", what);
        snprintf(s_reason, sizeof s_reason, "The core's system-ROM list is broken");
    } else if (nofile && !nsr) {
        snprintf(msg, n, "no file given, and the core needs one");
    } else if (nsr && !sys_volume(path, sr, &fs, vol)) {
        snprintf(msg, n, "%s: %s", what, s_reason);
    } else {
        mounted = true;
        if (!nsr) r = f_mount(&fs, vol, 1);
        if (r == FR_OK && nsr && !sys_check(vol, sr, nsr)) {
            snprintf(msg, n, "%s: %s", what, s_reason);
            r = FR_INVALID_OBJECT; /* stop; the message is set */
        }
        if (r == FR_OK && ro) {
            const char *err = nsr ? "unexpected system ROMs" : trial_file(&trial,&fs,vol);
            if (err) {
                snprintf(msg,n,"TLRO refused: %s",err);
                r = FR_INVALID_OBJECT;
            }
        }
        if (r == FR_OK && writing) r = linux_bundle_path(install,checking,&path);
        if (r == FR_OK && !nofile) r = f_open(&f, path, FA_READ);

        static FILINFO info;
        if(r==FR_OK && writing && (s_launch_core!=10 || !linux_image_live() ||
           f_size(&f)!=(install ? 6401560u : checking ? 3966140u : 4104220u) ||
           (install ? (!location_approved(&trial,approved->key) ||
              setup_action(&trial,approved->reinstall)!=1 || f_stat(TL_NORMAL,&info)!=FR_OK ||
              info.fsize!=4104220u || f_stat(TL_CHECK,&info)!=FR_OK || info.fsize!=3966140u)
            : (!sd_native_read(trial.base+2,sb) || !sd_native_read(trial.base+3,sb+512) ||
               !location_ok(&trial,false,false) || !setup_match(trial.cid,sb,false))))){
            f_close(&f);
            snprintf(msg,n,"Linux card, core or bundle mismatch");
            r=FR_INVALID_OBJECT;
        }
        if (r == FR_OK && !nofile) r = f_read(&f, hdr, sizeof hdr, &got);
        if (r == FR_OK && !nofile) {
            f.cltbl = clmt;
            clmt[0] = sizeof clmt / sizeof clmt[0];
            r = f_lseek(&f, CREATE_LINKMAP);
            if (r == FR_NOT_ENOUGH_CORE) snprintf(msg, n, "%s: file too fragmented (more than 31 pieces)", path);
        }
    }
    if (mounted && r == FR_OK && !msg[0]) {
        uint32_t size = nofile ? 0 : f_size(&f);
        sectors = (size + 511) / 512;
        ok = writing ? osd_linux_boot(100) : shell_cmd(SH_CORE_CTRL, 1, NULL);
        /* system ROMs, each whole to its stream address, before the length */
        static FIL sf;
        static DWORD sclmt[64];
        for (int i = 0; ok && i < nsr; i++) {
            char sp[SYSROM_PATH + 4];
            snprintf(sp, sizeof sp, "%s/%s", vol, sr[i].path);
            FRESULT sr_r = f_open(&sf, sp, FA_READ);
            if (sr_r == FR_OK) {
                sf.cltbl = sclmt;
                sclmt[0] = sizeof sclmt / sizeof sclmt[0];
                sr_r = f_lseek(&sf, CREATE_LINKMAP);
            }
            ok = sr_r == FR_OK && f_size(&sf) == sr[i].size &&
                 stream_file(&fs, sclmt, (sr[i].size + 511) / 512, sr[i].addr);
            f_close(&sf);
            if (!ok) {
                snprintf(s_reason, sizeof s_reason, "%s could not be streamed", strrchr(sr[i].path, '/') + 1);
                snprintf(msg, n, "%s: %s (%s)", what, s_reason, fr_str(sr_r));
            }
            sys_kb += sr[i].size / 1024;
        }
        /* Exact length (0: no file). A core without the register does not
         * answer the read (NES): skipped. One that answers must take all four
         * bytes and read them back, or the launch stops here with the core
         * held. (If the read itself is lost, the core never sees a length
         * this load and refuses the file itself: CORE_PROTOCOL.md, "Loading a
         * file".) */
        if (ok && shell_version() >= 3 && shell_creg_r8(R_MEDIA_LEN) >= 0) {
            uint8_t len[4] = {size & 0xFF, (size >> 8) & 0xFF, (size >> 16) & 0xFF, size >> 24}, back[4];
            ok = shell_creg_write(R_MEDIA_LEN, len, 4) && shell_creg_read(R_MEDIA_LEN, back, 4) && !memcmp(len, back, 4);
            if (!ok) snprintf(msg, n, "%s: the core did not take the file length", what);
        }
        if (!nofile) {
            if (ok && !stream_file(&fs, clmt, sectors, 0)) {
                ok = false;
                snprintf(msg, n, "%s: streaming failed or the cluster map ended early", path);
            }
            f_close(&f);
            if (ok) restore_save(path, hdr, got, s_launch_core);
        }
        /* the saved master volume before the game makes a sound (cores power
         * up at their own default; the menu poll would set it a moment late) */
        if (ok && shell_version() >= 3) shell_creg_w8(0x800, (uint8_t)volume_get());
        static char gtext[512];
        gtext[0] = 0;
        if (ok && !nofile) gameopt_read_mounted(path, s_launch_core, gtext, sizeof gtext);
        if (ok && !coreopt_launch(s_launch_core, gtext)) { /* the core's own options as last chosen, all or nothing */
            ok = false;
            snprintf(msg, n, "%s: the core's options could not be set", what);
        }
        if (ok && writing && !stream_proof(&trial,size,checking,install,&checked)) {
            snprintf(msg,n,"Linux stream verification failed");
            ok=false;
        }
        if (ok && writing && !shell_cmd(SH_FLAGS_CLR,1,NULL)) {
            snprintf(msg,n,"Linux restart flag not cleared");
            ok=false;
        }
        if (ok && writing && (!native_confirm(&trial) ||
            (install ? !commit_setup(&trial,approved)
                     : (!sd_native_read(trial.base+2,sb) || !sd_native_read(trial.base+3,sb+512) ||
                        !location_ok(&trial,true,false) || !setup_match(trial.cid,sb,true))))){
            snprintf(msg,n,"Linux storage identity not confirmed");
            ok=false;
        }
        if(ok && writing) printf("Linux %s bound at LBA %lu before seal\n",
                                 install?"setup":"identity",(unsigned long)trial.base);
        if (ok && ro && !trial_seal(&trial,writing?&checked:NULL)) {
            snprintf(msg,n,"TLRO identity or seal failed");
            ok = false;
        }
        if (ok) {
            bool released = shell_cmd(SH_CORE_CTRL, 0, NULL);
            if (ro && !released) {
                snprintf(msg,n,"TLRO release unconfirmed");
                ok = false;
            }
        }
        /* a failed load leaves the core held: never run on a partial file */
    } else if (mounted && !nofile && r == FR_OK)
        f_close(&f);
    if (r != FR_OK && !msg[0]) snprintf(msg, n, "%s: %s", what, fr_str(r));
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    if (ok) {
        uint32_t st = 0;
        s_launch_streamed = true;
        vTaskDelay(pdMS_TO_TICKS(20));
        /* every bit of the mask, and never bit 1 ("cannot run this file" wins over "loaded") */
        ok = shell_cmd(SH_STATUS, 0, &st) && (((st >> 8) & status_ok_mask) == status_ok_mask) && !((st >> 8) & 2);
        if (ok && ro && shell_creg_r8(0xb12)!=2) ok = false;
        if (ok && ro) {osd_sd_watch();}
        s_launch_status = (st >> 8) & 0xFFFF;
        if (s_launch_status & 2) read_fail_msg(); /* before the menu core replaces this one */
        uint32_t lo = 0;
        if (shell_cmd(SH_INFO_LO, 0, &lo)) s_launch_info = (lo >> 8) & 0xFFFF;
        snprintf(msg, n, "%s: %lu KB streamed (+%lu KB system ROMs) in %lld ms; core %s (status 0x%04lX)", what,
                 (unsigned long)(sectors / 2), (unsigned long)sys_kb, ms,
                 ok ? "accepted it" : (st >> 8) & 2 ? "cannot run this file" : "did NOT report success",
                 (unsigned long)((st >> 8) & 0xFFFF));
    } else if (!msg[0])
        snprintf(msg, n, "%s: streaming failed (see console)", what);
    if (mounted) f_mount(NULL, vol, 0);
    end();
    return ok;
}

const char *card_fr_str(int r) { return fr_str((FRESULT)r); }

#include "remount.inc"
