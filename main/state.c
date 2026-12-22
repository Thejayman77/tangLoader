/* Save states: see state.h and docs/STATES.md.
 *
 * Two paths, chosen by the running core:
 * - the NES core (core id 0x02): format 2 below, its fixed map, unchanged;
 * - any other core: format 3, built from the region descriptor the core
 *   publishes at 0xD20 (no descriptor, or one that does not check out: no
 *   save states). See "format 3" further down.
 *
 * NES file, format 2 (181 sectors, 92672 bytes), each part on a sector boundary
 * so the memory parts can be streamed from the card straight into the core:
 *   sector 0      header (struct hdr)
 *   sector 1      state chain (up to 256 bytes: SS_BITS bits, bit 0 first)
 *   sector 2      PPU RAMs (320 bytes: OAM, sprite temp, palette)
 *   sectors 3-4   MMC5 expansion RAM (1 KB; zeros for other mappers)
 *   sectors 5-60  SDRAM: CPU RAM, VRAM, cartridge RAM, CHR RAM, extra CHR RAM
 *   sectors 61-180 preview: the screen, 256 x 240 palette indices
 *   sectors 181-  only some mappers: their extra RAM (k_extra)
 * Saving reads everything into PSRAM through the register port, then writes
 * the file (NAME.TMP, then renamed). Loading streams the memory parts from
 * the card into the core (no copy through the S3).
 */
#include "state.h"
#include "gfx.h"
#include "state3.h"
#include "statepv.h"
#define pv_wait stpv_wait
#define pv_release stpv_release
#define pv_acquire stpv_acquire
#define pv_show_game stpv_show_game

#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "cardfs.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "ops.h"
#include "save.h"
#include "sd.h"
#include "shell.h"
#include "rominfo.h"
#include "storage.h"

#define R_CTL 0xD00
#define R_BITS 0xD01
#define R_VER 0xD03
#define CORE_VER 2 /* save-state engine version this firmware speaks (2: MMC5 ExRAM window) */
#define R_BASE 0xD04
#define R_CMD 0xD08
#define R_ROW 0xD09
#define W_CHAIN 0x1000
#define W_PPU 0x1400
#define W_EX 0x1800 /* MMC5 expansion RAM (core state version 2) */
#define W_SD 0x2000
#define W_FB 0x4000
#define ST_ENGAGED 0x01
#define ST_OK 0x02
#define ST_SIG 0x04
#define ST_OVERRUN 0x10
#define STREAM_SD 0x600000 /* stream addr[22:21] = 11: SDRAM {1, addr[20:0]} */
#define STREAM_FB 0x500000 /* stream addr[22:20] = 101: frame buffer */

#define F_HDR 0
#define F_CHAIN 1
#define F_PPU 2
#define F_EX 3
#define F_SD 5
#define F_PREV 61
#define F_SECTORS 181
#define F_SMALL F_SD /* sectors 0..F_SD-1 go through FatFs */
#define FORMAT 2
#define F_SIZE (F_SECTORS * 512)
#define PREV_SIZE (256 * 240)

static const struct {
    uint32_t addr, len;
} k_blocks[] = {
    {0x380000, 0x800},  /* CPU RAM */
    {0x300000, 0x800},  /* VRAM (CIRAM) */
    {0x3C0000, 0x2000}, /* cartridge RAM (also the battery-save mirror) */
    {0x200000, 0x2000}, /* CHR RAM */
    {0x3FE000, 0x2000}, /* extra CHR RAM / four-screen VRAM (some MMC3 boards) */
};

/* Mappers with more RAM than the blocks above: it follows the preview, so
 * every other game's file stays 181 sectors. */
static const struct {
    uint16_t mapper;
    uint32_t addr, len;
} k_extra[] = {
    {5, 0x3C2000, 0xE000},  /* MMC5: cartridge RAM banks 1-7 (up to 64 KB) */
    {13, 0x202000, 0x2000}, /* CPROM: CHR RAM 8-16 KB */
    {1, 0x3C2000, 0x2000},  /* MMC1 SOROM only (save_board): the RAM chip without the battery */
};

static int extra_for(uint32_t info)
{
    uint16_t m = (uint16_t)((info & 0xFF) | ((info >> 9) & 0x300)); /* [7:0], [18:17] */
    for (int i = 0; i < (int)(sizeof k_extra / sizeof k_extra[0]); i++)
        if (k_extra[i].mapper == m && (m != 1 || save_board() == SAVE_SOROM)) return i;
    return -1;
}

/* sectors in a file for this game */
static uint32_t file_sectors(uint32_t info)
{
    int e = extra_for(info);
    return F_SECTORS + (e < 0 ? 0 : k_extra[e].len / 512);
}

typedef st_hdr_t hdr_t; /* state3.h: the header's start, formats 2 and 3 */

static void dirs_add(const char *dir); /* browser: STATES folders that hold states */
static void dirs_save(void);
typedef st3_eng_t eng_t;
typedef st3_hdr_t hdr3_t;
typedef st3_reg_t reg_t;
#define FORMAT3 ST3_FORMAT
static int running_core(void);
static bool probe(eng_t *e, char *why, size_t n);
static bool save3(const char *rom, int slot, char *msg, size_t n);
static bool load3(const char *rom, int slot, char *msg, size_t n);
static int support3(bool *can_shoot);
static bool s_pv;               /* Load state browsing holds the core's previews (format 3) */
static bool s_pv_nomem;         /* ... wanted them, but the buffers could not be had */
static eng_t s_pv_eng;          /* the core's description, read when they were held */
/* Inside a shell session: the running game core is the NES (format 2). The
 * save, load and preview choose their path from the running core's id read
 * in their own session (st3_path); no id, no operation. */
static bool is_nes_now(void) { return running_core() == CORE_ID_NES; }
static bool no_id(char *msg, size_t n)
{
    card_end();
    snprintf(msg, n, "the running core cannot be identified (no answer from its shell)");
    printf("state: %s\n", msg);
    return false;
}

static uint8_t *s_buf;  /* F_SIZE, PSRAM */
static uint32_t s_info; /* core_info of the game being saved (sector_to_buf) */
static uint8_t *s_live; /* PREV_SIZE, PSRAM */
static bool s_live_ok;
static bool s_live_shown; /* the frame buffer shows s_live (no slot preview over it) */

static int pv_rd8(unsigned a) { return shell_creg_r8((uint16_t)a); }
static bool pv_wr8(unsigned a, unsigned v) { return shell_creg_w8((uint16_t)a, (uint8_t)v); }
static void pv_pause(void) { vTaskDelay(pdMS_TO_TICKS(3)); }

static bool bufs(void)
{
    stpv_io = (stpv_io_t){pv_rd8, pv_wr8, pv_pause};
    if (!s_buf) s_buf = heap_caps_malloc(F_SIZE, MALLOC_CAP_SPIRAM);
    if (!s_live) s_live = heap_caps_malloc(PREV_SIZE, MALLOC_CAP_SPIRAM);
    return s_buf && s_live;
}

static void paths(const char *rom, int slot, char *dir, size_t dn, char *file, size_t fn, char *tmp, size_t tn)
{
    const char *sl = strrchr(rom, '/');
    int dl = sl ? (int)(sl - rom) : 0;
    const char *name = sl ? sl + 1 : rom;
    const char *dot = strrchr(name, '.');
    int nl = dot ? (int)(dot - name) : (int)strlen(name);
    snprintf(dir, dn, "%.*s/STATES", dl, rom);
    snprintf(file, fn, "%.*s/STATES/%.*s.S%c", dl, rom, nl, name, slot == STATE_AUTO ? 'A' : '0' + slot);
    if (tmp) snprintf(tmp, tn, "%.*s/STATES/%.*s.TMP", dl, rom, nl, name);
}

/* ---------------------------------------------------------------- core side */

static int status(void) { return shell_creg_r8(R_CTL); }

static bool ss_open(void)
{
    if (!shell_creg_w8(R_CTL, 1)) return false;
    for (int i = 0; i < 50; i++) {
        int st = status();
        if (st >= 0 && (st & ST_ENGAGED)) return true;
        vTaskDelay(1);
    }
    shell_creg_w8(R_CTL, 0);
    printf("state: the core did not start a session (is the game paused?)\n");
    return false;
}

static void ss_close(void) { shell_creg_w8(R_CTL, 0); }

static int chain_bits(void)
{
    int lo = shell_creg_r8(R_BITS), hi = shell_creg_r8(R_BITS + 1);
    return lo < 0 || hi < 0 ? -1 : lo | hi << 8;
}

enum { ARC_PACMAN = 6, ARC_GALAGA, ARC_DIGDUG, ARC_ARKANOID };
enum { ARC_VERSION = 0x6000, ARC_CONTROL, ARC_ROW_LO, ARC_ROW_HI,
       ARC_LINE = 0x6400, ARC_PALETTE = 0x6800 };

static bool arcade_frame(int core)
{
    return core >= ARC_PACMAN && core <= ARC_ARKANOID && shell_creg_r8(ARC_VERSION) == 0xa1;
}

int state_capabilities(bool *can_shoot)
{
    if (can_shoot) *can_shoot = false;
    if (shell_version() < 4) return -1;
    int core = running_core();
    if (can_shoot && arcade_frame(core)) {
        *can_shoot = true;
        return support3(NULL);
    }
    int path = st3_path(core);
    if (path == ST3_PATH_NONE) return -1;
    if (path == ST3_PATH_GENERIC) return support3(can_shoot); /* format 3: the core's own description, or nothing */
    if (shell_creg_r8(R_VER) != CORE_VER) return -1;
    if (can_shoot) *can_shoot = true;
    int st = status();
    return st < 0 ? -1 : (st & ST_OK) ? 1 : 0;
}

int state_support(void) { return state_capabilities(NULL); }

static bool read_fb(uint8_t *dst)
{
    for (int row = 0; row < 240; row += 2)
        if (!shell_creg_w8(R_ROW, (uint8_t)row) || !shell_creg_block_read(W_FB, dst + row * 256, 512)) return false;
    return true;
}

static bool write_fb(const uint8_t *src)
{
    for (int off = 0; off < PREV_SIZE; off += 512)
        if (!shell_stream_to_core(STREAM_FB + off, src + off, 512)) return false;
    return true;
}

bool state_grab_live(void)
{
    if (!is_nes_now()) { /* format 3: hold the core's previews for Load state browsing */
        s_live_ok = s_live_shown = false;
        s_pv_nomem = !bufs();
        if (s_pv_nomem) return true; /* no memory: no previews, the game's screen stays (says so) */
        eng_t e;
        char why[100];
        if (!probe(&e, why, sizeof why) || !e.has_pv) return true; /* no previews: the game's screen stays */
        s_pv_eng = e;
        s_pv = ss_open() && pv_acquire();
        if (!s_pv) ss_close();
        printf("state: previews %s\n", s_pv ? "held" : "not available");
        return true;
    }
    if (!bufs()) return false;
    int64_t t0 = esp_timer_get_time();
    bool ok = ss_open();
    if (ok) {
        ok = read_fb(s_live);
        ss_close();
    }
    s_live_ok = s_live_shown = ok;
    printf("state: screen kept (%lld ms)%s\n", (esp_timer_get_time() - t0) / 1000, ok ? "" : " FAILED");
    return ok;
}

bool state_put_live(void)
{
    s_pv_nomem = false;
    if (s_pv) { /* format 3: give the previews back (the game's frame returns), close the session */
        pv_release();
        ss_close();
        s_pv = false;
        return true;
    }
    if (!s_live_ok || s_live_shown || !is_nes_now()) return true; /* already on screen: nothing to write */
    bool ok = ss_open();
    if (ok) {
        ok = write_fb(s_live);
        ss_close();
    }
    s_live_shown = ok;
    return ok;
}

void state_drop_live(void) { s_live_ok = false; }

bool state_previews_held(void) { return s_pv; }

bool state_read_sdram(uint32_t addr, uint8_t *dst, int len, bool paused)
{
    int64_t t0 = esp_timer_get_time();
    if (!paused && !shell_cmd(SH_CORE_CTRL, 2, NULL)) return false; /* hold the game */
    bool ok = ss_open();
    for (int off = 0; ok && off < len; off += 0x2000) { /* 8 KB window */
        uint32_t w = addr + off;
        uint8_t b[3] = {w & 0xFF, (w >> 8) & 0xFF, w >> 16};
        int k = len - off < 0x2000 ? len - off : 0x2000;
        ok = shell_creg_write(R_BASE, b, 3) && shell_creg_block_read(W_SD, dst + off, k);
    }
    ss_close();
    if (!paused) shell_cmd(SH_CORE_CTRL, 0, NULL); /* let it go */
    printf("state: read %d KB of SDRAM at 0x%06lX (%lld ms%s)%s\n", len / 1024, (unsigned long)addr,
           (esp_timer_get_time() - t0) / 1000, paused ? "" : " held", ok ? "" : " FAILED");
    return ok;
}

/* MMC5 (mapper 5: core_info [7:0] and [18:17]) keeps 1 KB of its own RAM */
static uint32_t core_info(void);
static bool is_mmc5(uint32_t info) { return (info & 0xFF) == 5 && !(info & (3u << 17)); }

/* The small parts into s_buf sectors 1-4: the chain (after a save burst),
 * the PPU RAMs and the MMC5 RAM. The header is filled by the caller. */
static bool capture_small(char *msg, size_t n)
{
    int bits = chain_bits();
    if (bits <= 0 || bits > 2048) {
        snprintf(msg, n, "the core reports no state chain");
        return false;
    }
    hdr_t *h = (hdr_t *)s_buf;
    h->bits = (uint16_t)bits;
    if (!shell_creg_w8(R_CMD, 1)) {
        snprintf(msg, n, "the core did not save its state");
        return false;
    }
    int st = status();
    if (st < 0 || !(st & ST_SIG)) {
        snprintf(msg, n, "state chain check failed (status 0x%02X): core build mismatch", st & 0xFF);
        return false;
    }
    if (!shell_creg_block_read(W_CHAIN, s_buf + F_CHAIN * 512, (bits + 7) / 8) ||
        !shell_creg_block_read(W_PPU, s_buf + F_PPU * 512, 320) ||
        (is_mmc5(h->info) && !shell_creg_block_read(W_EX, s_buf + F_EX * 512, 1024))) {
        snprintf(msg, n, "reading the state from the core failed");
        return false;
    }
    return true;
}

/* File sector sec (F_SD and up) of the state, straight into the shell's
 * buffer from the core's registers (no copy through the S3). */
static bool sector_to_buf(uint32_t sec)
{
    uint16_t a;
    if (sec < F_PREV) {
        uint32_t off = (sec - F_SD) * 512;
        int i = 0;
        while (off >= k_blocks[i].len) off -= k_blocks[i++].len;
        if (off == 0) { /* a new block: its window */
            uint8_t b[3] = {k_blocks[i].addr & 0xFF, (k_blocks[i].addr >> 8) & 0xFF, k_blocks[i].addr >> 16};
            if (!shell_creg_write(R_BASE, b, 3)) return false;
        }
        a = (uint16_t)(W_SD + off);
    } else if (sec < F_SECTORS) {
        if (!shell_creg_w8(R_ROW, (uint8_t)((sec - F_PREV) * 2))) return false; /* two rows per sector */
        a = W_FB;
    } else {
        int e = extra_for(s_info);
        if (e < 0) return false;
        uint32_t off = (sec - F_SECTORS) * 512;
        if ((off & 0x1FFF) == 0) { /* a new 8 KB window */
            uint32_t w = k_extra[e].addr + off;
            uint8_t b[3] = {w & 0xFF, (w >> 8) & 0xFF, w >> 16};
            if (!shell_creg_write(R_BASE, b, 3)) return false;
        }
        a = (uint16_t)(W_SD + (off & 0x1FFF));
    }
    return shell_cmd(SH_CREG_ADDR, a, NULL) && shell_cmd(SH_CREG_BLKRD, 0, NULL); /* 0 = 512 */
}

/* ---------------------------------------------------------------- card side */

static FATFS s_fs;
static FIL s_f;
static DWORD s_clmt[64];

static bool mount(const char *rom, char *vol)
{
    vol[0] = rom[0], vol[1] = ':', vol[2] = 0;
    return f_mount(&s_fs, vol, 1) == FR_OK;
}

/* Stream file sectors [first, first+count) of the open s_f (link map made)
 * into the core at stream address addr (it advances by one per byte). */
static bool stream_file(uint32_t first, uint32_t count, uint32_t addr)
{
    uint32_t pos = 0; /* file sector at the start of this fragment */
    for (int i = 1; count && s_clmt[i]; i += 2) {
        uint32_t len = s_clmt[i] * s_fs.csize, lba = s_fs.database + (s_clmt[i + 1] - 2) * s_fs.csize;
        if (first < pos + len) {
            uint32_t skip = first - pos, k = len - skip < count ? len - skip : count;
            if (!sd_stream(lba + skip, k, addr)) return false;
            first += k, count -= k, addr += k * 512;
        }
        pos += len;
    }
    return count == 0;
}

static uint32_t sector_lba(uint32_t sec)
{
    uint32_t pos = 0;
    for (int i = 1; s_clmt[i]; i += 2) {
        uint32_t len = s_clmt[i] * s_fs.csize;
        if (sec < pos + len) return s_fs.database + (s_clmt[i + 1] - 2) * s_fs.csize + (sec - pos);
        pos += len;
    }
    return 0;
}

/* open with its cluster link map (direct sector access), at least min bytes */
static bool open_map_n(const char *file, uint32_t min)
{
    if (f_open(&s_f, file, FA_READ) != FR_OK) return false;
    s_f.cltbl = s_clmt;
    s_clmt[0] = sizeof s_clmt / sizeof s_clmt[0];
    if (f_size(&s_f) < min || f_lseek(&s_f, CREATE_LINKMAP) != FR_OK) {
        f_close(&s_f);
        return false;
    }
    return true;
}

static bool open_map(const char *file) { return open_map_n(file, F_SIZE); }

static uint32_t core_info(void)
{
    uint32_t lo = 0, hi = 0;
    shell_cmd(SH_INFO_LO, 0, &lo);
    shell_cmd(SH_INFO_HI, 0, &hi);
    return ((lo >> 8) & 0xFFFF) | ((hi >> 8) & 0xFFFF) << 16;
}

/* ---------------------------------------------------------------- format 3
 *
 * The core describes what it saves (0xD20, read only): "TLSD", version 1,
 * region count, total length, then per region kind (1 the state chain, 2 a
 * register window), flags, core register address, length. The file: one
 * header sector (hdr3_t: identity and the region table as saved), then the
 * regions in descriptor order, each from a sector boundary.
 *
 * Save: session, save burst (the chain into its buffer), every region read
 * through the register port, close; the file written as NAME.TMP and
 * renamed. Load, everything checked before the core is touched: header,
 * identity (core id, engine version, chain bits, ROM CRC-32 and length,
 * cartridge type flags), the region table against the running core's, the
 * regions inside the file. Then: windows and chain buffer written and read
 * back, load burst, save burst and the chain compared with the file, commit.
 * From the first write on a failure leaves the core holding the game
 * (invalid) until a good load or a relaunch. */
#define R_DESC 0xD20
#define R_CRC 0xD0C
#define R_TYPE 0xD10
#define R_MEDIA_LEN 0xB04
#define ST_INVALID 0x08
#define ST_COMMIT 0x10

static int running_core(void)
{
    uint32_t st = 0;
    return shell_cmd(SH_STATUS, 0, &st) ? (int)((st >> 24) & 0xFF) : -1;
}

static uint32_t rd32(uint16_t a, bool *ok)
{
    uint8_t b[4];
    if (!shell_creg_read(a, b, 4)) return *ok = false, 0;
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

/* Inside a shell session: the running core's engine, as it describes
 * itself (state3.c checks the description). false (why says) otherwise. */
static bool probe(eng_t *e, char *why, size_t n)
{
    uint8_t d[ST3_DESC_LEN], t[2];
    memset(e, 0, sizeof *e);
    e->core_id = running_core();
    if (e->core_id < 0) return snprintf(why, n, "the core does not answer"), false;
    if (!shell_creg_block_read(R_DESC, d, sizeof d)) return snprintf(why, n, "the core's save-state description cannot be read"), false;
    int lo = shell_creg_r8(R_BITS), hi = shell_creg_r8(R_BITS + 1), ver = shell_creg_r8(R_VER);
    if (lo < 0 || hi < 0 || ver < 0) return snprintf(why, n, "the core's engine does not answer"), false;
    e->ver = ver;
    if (!st3_parse_desc(d, lo | hi << 8, e, why, n)) return false;
    bool ok = true;
    e->crc = rd32(R_CRC, &ok);
    e->len = rd32(R_MEDIA_LEN, &ok);
    if (!ok || !shell_creg_read(R_TYPE, t, 2)) return snprintf(why, n, "the core's game identity cannot be read"), false;
    e->bs = t[0], e->sc = t[1];
    return true;
}

static int support3(bool *can_shoot)
{
    eng_t e;
    char why[100];
    if (!probe(&e, why, sizeof why)) {
        printf("state: %s\n", why);
        return -1;
    }
    if (can_shoot) *can_shoot = e.has_pv;
    int st = status();
    return st < 0 ? -1 : (st & ST_OK) ? 1 : 0;
}

static const reg_t *chain_of(const eng_t *e)
{
    for (int i = 0; i < e->nreg; i++)
        if (e->reg[i].kind == ST3_CHAIN) return &e->reg[i];
    return NULL;
}

/* ---- previews (docs/STATES.md "Format 3", tangLoaderAtari2600 docs/STATES.md
 * section 12): the core's commands on 0xD12 answer at once; what waits for
 * a screen frame boundary shows in 0xD13, polled with a bounded timeout. */
/* the handshake itself: main/statepv.c (host-tested) */
#define R_PV_ROWS 0xD14
#define R_PV_PROWS 0xD16

/* Inside an open state session: the picture on screen held (left acquired:
 * the save writes its sectors straight from the core to the card), its
 * palette into s_buf at sector e->sectors and its pixels from e->sectors + 1
 * (for the header's checksum); returns its rows (0: none, nothing held, the
 * save goes on without one). */
static int pv_capture(const eng_t *e)
{
    if (!e->has_pv) return 0;
    if (!s_pv && !pv_acquire()) return 0; /* during Load state browsing it is held already */
    int rows = shell_creg_r8(R_PV_ROWS); /* the pixels: save3 writes them straight from the core to the card */
    bool ok = rows >= 1 && rows <= e->pv_rows && shell_creg_block_read(e->pal_addr, s_buf + e->sectors * 512, e->pal_len);
    if (!ok && !s_pv) pv_release();
    return ok ? rows : 0;
}

/* The end of a save: the picture given back (unless Load state browsing holds
 * it) and the session closed (likewise). */
static void save_done(int rows)
{
    if (!s_pv) {
        if (rows) pv_release();
        ss_close();
    }
}

/* After card_begin: the regions into s_buf (sector 0 is the header), and the
 * picture on screen (*rows, 0 if none). */
static bool capture3(const eng_t *e, int *rows, char *msg, size_t n)
{
    *rows = 0;
    int st = status();
    if (st < 0) return snprintf(msg, n, "the core does not answer"), false;
    if (st & ST_INVALID) return snprintf(msg, n, "the game is stopped after a failed load: load a state or reset the game"), false;
    if (!ss_open()) return snprintf(msg, n, "the core did not start a state session"), false;
    bool ok = shell_creg_w8(R_CMD, 1);
    st = status();
    if (!ok || st < 0 || !(st & ST_SIG)) {
        ss_close();
        return snprintf(msg, n, "state chain check failed (status 0x%02X): core build mismatch", st & 0xFF), false;
    }
    for (int i = 0; ok && i < e->nreg; i++)
        ok = shell_creg_block_read(e->reg[i].addr, s_buf + e->reg[i].sector * 512, (int)e->reg[i].len);
    if (ok) *rows = pv_capture(e);
    if (!ok) {
        save_done(0);
        snprintf(msg, n, "reading the state from the core failed");
    }
    return ok; /* on success the session stays open (and the picture held): save3 ends it */
}

static bool save3(const char *rom, int slot, char *msg, size_t n)
{
    int64_t t0 = esp_timer_get_time();
    eng_t e;
    char why[100];
    bool ok = probe(&e, why, sizeof why); /* card_begin done by state_save */
    if (!ok) snprintf(msg, n, "no save states: %s", why);
    int rows = 0;
    if (ok) {
        memset(s_buf, 0, st3_sectors_with(&e, e.has_pv ? e.pv_rows : 0) * 512);
        ok = capture3(&e, &rows, msg, n);
    }
    uint32_t bytes = st3_sectors_with(&e, rows) * 512;
    int64_t t1 = esp_timer_get_time();
    char vol[3], dir[260], file[300], tmp[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, tmp, sizeof tmp);
    bool mounted = false;
    if (ok) {
        hdr3_t *h = (hdr3_t *)s_buf;
        st3_fill(h, &e, s_buf);               /* identity, region table, checksum over the regions */
        st3_fill_preview(h, &e, rows, s_buf); /* the picture, its own checksum (none: rows 0) */
        struct timeval tv;
        gettimeofday(&tv, NULL);
        h->h.time = tv.tv_sec > 1700000000 ? tv.tv_sec : 0;
        const char *nm = strrchr(rom, '/');
        snprintf(h->h.rom, sizeof h->h.rom, "%s", nm ? nm + 1 : rom);
        mounted = mount(rom, vol);
        FRESULT r = mounted ? FR_OK : FR_NOT_READY;
        card_write_enable(true);
        if (r == FR_OK) {
            r = f_mkdir(dir);
            if (r == FR_EXIST) r = FR_OK;
        }
        /* header and machine regions through FatFs, the file extended to its
         * full size, then the picture's sectors straight from the core to the
         * card (the core's window into the shell's buffer, SD_WRBLK: no copy
         * through the S3, as the NES's SDRAM parts) */
        UINT wr = 0;
        uint32_t small = (e.sectors + (rows ? 1 : 0)) * 512; /* + the palette's sector */
        if (r == FR_OK) r = f_open(&s_f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
        if (r == FR_OK) {
            r = f_write(&s_f, s_buf, small, &wr);
            if (r == FR_OK && wr != small) r = FR_DENIED;
            if (r == FR_OK && bytes > small) r = f_lseek(&s_f, bytes);
            if (r == FR_OK && f_size(&s_f) != bytes) r = FR_DENIED;
            FRESULT rc = f_close(&s_f);
            if (r == FR_OK) r = rc;
        }
        if (r == FR_OK && rows) {
            r = open_map_n(tmp, bytes) ? FR_OK : FR_INT_ERR;
            for (uint32_t k = 0; r == FR_OK && e.sectors + 1 + k < bytes / 512; k++) {
                uint32_t lba = sector_lba(e.sectors + 1 + k);
                if (!lba || !shell_cmd(SH_CREG_ADDR, e.pv_addr + k * 512, NULL) || !shell_cmd(SH_CREG_BLKRD, 0, NULL) ||
                    !sd_write_buf(lba))
                    r = FR_DISK_ERR;
            }
            if (r != FR_INT_ERR) f_close(&s_f);
        }
        if (r == FR_OK) {
            r = f_unlink(file);
            if (r == FR_NO_FILE) r = FR_OK;
        }
        if (r == FR_OK) r = f_rename(tmp, file);
        if (r == FR_OK) dirs_add(dir);
        card_write_enable(false);
        ok = r == FR_OK;
        if (!ok) snprintf(msg, n, "%s: %s", file, card_fr_str(r));
        save_done(rows);
    }
    if (mounted) f_mount(NULL, vol, 0);
    card_end();
    dirs_save();
    if (ok) state_index_drop();
    int64_t t2 = esp_timer_get_time();
    if (ok) snprintf(msg, n, "saved %s (%lld ms: core %lld, card %lld)%s", file, (t2 - t0) / 1000, (t1 - t0) / 1000,
                     (t2 - t1) / 1000, rows ? "" : (e.has_pv ? ", no preview" : ""));
    printf("state: %s\n", msg);
    return ok;
}

static bool load3(const char *rom, int slot, char *msg, size_t n)
{
    int64_t t0 = esp_timer_get_time();
    eng_t e;
    char why[100];
    char vol[3], dir[260], file[300]; /* card_begin done by state_load */
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = probe(&e, why, sizeof why);
    if (!ok) snprintf(msg, n, "no save states: %s", why);
    bool mounted = ok && mount(rom, vol);
    if (ok && !mounted) ok = false, snprintf(msg, n, "card not readable");
    UINT got = 0;
    uint32_t fsize = 0;
    if (ok) {
        ok = f_open(&s_f, file, FA_READ) == FR_OK;
        if (ok) {
            fsize = (uint32_t)f_size(&s_f);
            /* the machine regions only: a load never needs the preview */
            uint32_t want = fsize < e.sectors * 512 ? fsize : e.sectors * 512;
            ok = f_read(&s_f, s_buf, want, &got) == FR_OK && got == want;
            f_close(&s_f);
        }
        if (!ok) snprintf(msg, n, "%s: cannot read it", file);
    }
    /* header, identity, region table, size and checksum (state3.c) */
    if (ok && !st3_check(s_buf, got, fsize, &e, msg, n)) {
        char m2[160];
        snprintf(m2, sizeof m2, "%s: %s", file, msg);
        snprintf(msg, n, "%s", m2);
        ok = false;
    }
    /* nothing has touched the core up to here */
    if (ok) ok = ss_open();
    if (ok) {
        const reg_t *c = chain_of(&e);
        static uint8_t back[0x800];
        /* windows, then the chain buffer, each read back */
        for (int i = 0; ok && i < e.nreg; i++) {
            const reg_t *g = &e.reg[i];
            const uint8_t *src = s_buf + g->sector * 512;
            ok = shell_creg_write(g->addr, src, (int)g->len);
            for (uint32_t off = 0; ok && off < g->len; off += sizeof back) {
                int k = g->len - off < sizeof back ? (int)(g->len - off) : (int)sizeof back;
                ok = shell_creg_block_read(g->addr + off, back, k) && !memcmp(back, src + off, k);
            }
            if (!ok) snprintf(msg, n, "the state did not reach the core intact (region %d)", i);
        }
        if (ok) {
            int st;
            ok = shell_creg_w8(R_CMD, 2) && (st = status()) >= 0 && (st & ST_SIG);
            if (!ok) snprintf(msg, n, "state chain check failed after the load");
        }
        if (ok) { /* rotate it out again: the chain must be the file's */
            ok = shell_creg_w8(R_CMD, 1) && shell_creg_block_read(c->addr, back, (int)c->len) &&
                 !memcmp(back, s_buf + c->sector * 512, c->len);
            if (!ok) snprintf(msg, n, "the loaded chain does not read back as saved");
        }
        if (ok) {
            int st;
            ok = shell_creg_w8(R_CMD, 3) && (st = status()) >= 0 && (st & ST_COMMIT) && !(st & ST_INVALID);
            if (!ok) snprintf(msg, n, "the core did not accept the load");
        }
        ss_close(); /* a commit releases the previews; so does the session closing */
        s_pv = false;
        if (!ok) {
            char m2[160];
            snprintf(m2, sizeof m2, "%s; the game is stopped: load a state or reset the game", msg);
            snprintf(msg, n, "%s", m2);
        }
    } else if (msg[0] == 0)
        snprintf(msg, n, "the core did not start a state session");
    if (mounted) f_mount(NULL, vol, 0);
    card_end();
    if (ok) snprintf(msg, n, "loaded %s (%lld ms)", file, (esp_timer_get_time() - t0) / 1000);
    printf("state: %s\n", msg);
    return ok;
}

/* Caller owns the mounted card. A full scan and the launch-time Continue
 * check accept exactly the same state headers. */
static bool slot_info_mounted(const char *rom, int slot, state_slot_t *info)
{
    char dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    if (f_open(&s_f, file, FA_READ) != FR_OK) return false;
    hdr3_t h;
    UINT got = 0;
    bool valid = f_read(&s_f, &h, sizeof h, &got) == FR_OK && got == sizeof h &&
                 !memcmp(h.h.magic, "TLST", 4) &&
                 ((h.h.format == FORMAT && f_size(&s_f) >= F_SIZE) || st3_plausible(&h, (uint32_t)f_size(&s_f)));
    if (valid && info) *info = (state_slot_t){.used = true, .time = h.h.time};
    f_close(&s_f);
    return valid;
}

bool state_scan(const char *rom, state_slot_t *slots, char *msg, size_t n)
{
    memset(slots, 0, sizeof(state_slot_t) * STATE_SLOTS);
    msg[0] = 0;
    if (!card_begin(msg, n)) return false;
    char vol[3];
    bool ok = mount(rom, vol);
    for (int s = 0; ok && s < STATE_SLOTS; s++) slot_info_mounted(rom, s, &slots[s]);
    if (ok) f_mount(NULL, vol, 0);
    else snprintf(msg, n, "card not readable");
    card_end();
    return ok;
}

bool state_save(const char *rom, int slot, char *msg, size_t n)
{
    msg[0] = 0;
    if (!bufs()) {
        snprintf(msg, n, "no memory for the state");
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return false;
    int path = st3_path(running_core()); /* in this session */
    if (path == ST3_PATH_NONE) return no_id(msg, n);
    if (path == ST3_PATH_GENERIC) return save3(rom, slot, msg, n);
    memset(s_buf, 0, F_SMALL * 512);
    hdr_t *h = (hdr_t *)s_buf;
    memcpy(h->magic, "TLST", 4);
    h->format = FORMAT;
    h->core_ver = (uint16_t)shell_creg_r8(R_VER);
    h->info = s_info = core_info();
    uint32_t nsec = file_sectors(h->info);
    struct timeval tv;
    gettimeofday(&tv, NULL);
    h->time = tv.tv_sec > 1700000000 ? tv.tv_sec : 0;
    const char *nm = strrchr(rom, '/');
    snprintf(h->rom, sizeof h->rom, "%s", nm ? nm + 1 : rom);
    char vol[3], dir[260], file[300], tmp[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, tmp, sizeof tmp);
    /* the session stays open until every sector is written: the console is
     * held and the chain was saved once, at the start */
    bool ok = ss_open();
    if (!ok) snprintf(msg, n, "the core did not start a state session");
    if (ok) ok = capture_small(msg, n);
    int64_t t1 = esp_timer_get_time();
    FRESULT r = FR_OK;
    bool mounted = false;
    if (ok) {
        FILINFO fi;
        mounted = mount(rom, vol);
        r = mounted ? FR_OK : FR_NOT_READY;
        if (r == FR_OK && f_stat(rom, &fi) == FR_OK) h->rom_size = (uint32_t)fi.fsize;
        card_write_enable(true);
        if (r == FR_OK) {
            r = f_mkdir(dir);
            if (r == FR_EXIST) r = FR_OK;
        }
        /* NAME.TMP: header, chain and PPU through FatFs, then the file is
         * extended to its full size (clusters allocated, not written) */
        UINT wr = 0;
        if (r == FR_OK) r = f_open(&s_f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
        if (r == FR_OK) {
            r = f_write(&s_f, s_buf, F_SMALL * 512, &wr);
            if (r == FR_OK && wr != F_SMALL * 512) r = FR_DENIED;
            if (r == FR_OK) r = f_lseek(&s_f, nsec * 512);
            if (r == FR_OK && f_size(&s_f) != nsec * 512) r = FR_DENIED;
            FRESULT rc = f_close(&s_f);
            if (r == FR_OK) r = rc;
        }
        /* the rest straight from the core to the card */
        if (r == FR_OK) r = open_map(tmp) ? FR_OK : FR_INT_ERR;
        if (r == FR_OK) {
            for (uint32_t sec = F_SD; r == FR_OK && sec < nsec; sec++) {
                uint32_t lba = sector_lba(sec);
                if (!lba || !sector_to_buf(sec) || !sd_write_buf(lba)) r = FR_DISK_ERR;
            }
            f_close(&s_f);
        }
        if (r == FR_OK) {
            r = f_unlink(file);
            if (r == FR_NO_FILE) r = FR_OK;
        }
        if (r == FR_OK) r = f_rename(tmp, file);
        if (r == FR_OK) dirs_add(dir);
        card_write_enable(false);
        ok = r == FR_OK;
        if (!ok) snprintf(msg, n, "%s: %s", file, card_fr_str(r));
    }
    ss_close();
    if (mounted) f_mount(NULL, vol, 0);
    card_end();
    int64_t t2 = esp_timer_get_time();
    dirs_save();
    if (ok) state_index_drop();
    if (ok) snprintf(msg, n, "saved %s (%lld ms: core %lld, card %lld)", file, (t2 - t0) / 1000, (t1 - t0) / 1000,
                     (t2 - t1) / 1000);
    printf("state: %s\n", msg);
    return ok;
}

bool state_load(const char *rom, int slot, char *msg, size_t n)
{
    msg[0] = 0;
    if (!bufs()) {
        snprintf(msg, n, "no memory");
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return false;
    int path = st3_path(running_core()); /* in this session */
    if (path == ST3_PATH_NONE) return no_id(msg, n);
    if (path == ST3_PATH_GENERIC) return load3(rom, slot, msg, n);
    s_live_shown = false; /* the loaded state's screen replaces it */
    char vol[3], dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = mount(rom, vol);
    bool opened = ok && open_map(file);
    UINT got = 0;
    ok = opened && f_read(&s_f, s_buf, F_SMALL * 512, &got) == FR_OK && got == F_SMALL * 512;
    hdr_t *h = (hdr_t *)s_buf;
    if (!ok) snprintf(msg, n, "%s: cannot read it", file);
    else if (memcmp(h->magic, "TLST", 4) || h->format != FORMAT) {
        snprintf(msg, n, "%s: not a state file", file);
        ok = false;
    } else if (h->core_ver != shell_creg_r8(R_VER) || h->bits != chain_bits()) {
        snprintf(msg, n, "the state was made by another build of the core");
        ok = false;
    } else if (h->info != core_info()) {
        snprintf(msg, n, "the state is for a different game");
        ok = false;
    }
    if (ok) ok = ss_open();
    if (ok) {
        ok = shell_creg_write(W_CHAIN, s_buf + F_CHAIN * 512, (h->bits + 7) / 8) && shell_creg_w8(R_CMD, 2);
        int st = status();
        if (ok && (st < 0 || !(st & ST_SIG))) {
            snprintf(msg, n, "state chain check failed after the load (status 0x%02X)", st & 0xFF);
            ok = false;
        }
        if (ok) ok = shell_creg_write(W_PPU, s_buf + F_PPU * 512, 320);
        if (ok && is_mmc5(h->info)) ok = shell_creg_write(W_EX, s_buf + F_EX * 512, 1024);
        uint32_t sec = F_SD;
        for (int i = 0; ok && i < (int)(sizeof k_blocks / sizeof k_blocks[0]); i++) {
            ok = stream_file(sec, k_blocks[i].len / 512, STREAM_SD | (k_blocks[i].addr & 0x1FFFFF));
            sec += k_blocks[i].len / 512;
        }
        if (ok) ok = stream_file(F_PREV, PREV_SIZE / 512, STREAM_FB);
        int e = extra_for(h->info);
        if (ok && e >= 0)
            ok = stream_file(F_SECTORS, k_extra[e].len / 512, STREAM_SD | (k_extra[e].addr & 0x1FFFFF));
        st = status();
        if (ok && (st < 0 || (st & ST_OVERRUN))) {
            snprintf(msg, n, "the core missed bytes while loading (status 0x%02X)", st & 0xFF);
            ok = false;
        }
        if (!ok && !msg[0]) snprintf(msg, n, "loading the state into the core failed");
        ss_close();
    }
    if (opened) f_close(&s_f);
    f_mount(NULL, vol, 0);
    card_end();
    if (ok) {
        state_drop_live(); /* the screen is the state's now */
        snprintf(msg, n, "loaded %s (%lld ms)", file, (esp_timer_get_time() - t0) / 1000);
    }
    printf("state: %s\n", msg);
    return ok;
}

/* Format 3, inside card_begin: the slot's picture shown through the core's
 * spare buffer, checked whole before any of it is streamed; anything wrong
 * leaves the game's frame (false: the in-game menu shows black, as for an
 * empty slot). */
static bool preview3(const char *rom, int slot, char *msg, size_t n)
{
    if (!s_pv) { card_end(); return true; } /* no previews held: the game's screen stays */
    if (slot < 0) { /* empty slot: the game's frame (the menu shows black) */
        pv_show_game();
        card_end();
        return true;
    }
    /* as the NES: the picture streams straight from the card into the core;
     * the header's picture block is checked first, and a byte that did not
     * land means it is not shown */
    const eng_t *e = &s_pv_eng;
    char why[100] = "", vol[3] = "", dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = mount(rom, vol), opened = ok && open_map_n(file, 1024), shown = false;
    hdr3_t h3;
    UINT got = 0;
    if (!opened) snprintf(why, sizeof why, "cannot read the state file");
    ok = opened && f_read(&s_f, &h3, sizeof h3, &got) == FR_OK && got == sizeof h3 &&
         st3_preview_meta_ok(&h3, (uint32_t)f_size(&s_f), why, sizeof why);
    const st3_prev_t *v = &h3.pv;
    if (ok && (v->bits != e->pv_bits || v->width != e->pv_width || v->rows > e->pv_rows))
        ok = false, snprintf(why, sizeof why, "preview not for this core");
    if (ok) ok = pv_show_game(); /* P writable (off screen), its dropped flag clear */
    if (ok) {
        ok = shell_creg_w8(R_PV_PROWS, (uint8_t)v->rows) && stream_file(v->sector, (v->len + 511) / 512, e->pv_stream);
        int st = shell_creg_r8(R_PV_ST);
        if (ok && (st < 0 || (st & PV_DROPPED))) ok = false;
        if (ok) shown = shell_creg_w8(R_PV_CTL, 3) && pv_wait(PV_SHOWN, PV_SHOWN);
    }
    if (!shown) pv_show_game();
    if (opened) f_close(&s_f);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    if (!shown) snprintf(msg, n, "no preview (%s)", why[0] ? why : "core");
    return shown;
}

bool state_preview(const char *rom, int slot, char *msg, size_t n)
{
    msg[0] = 0;
    if (slot < 0 && s_live_ok && s_live_shown) return true; /* empty slot, live screen already up */
    if (!card_begin(msg, n)) return false;
    int path = st3_path(running_core()); /* in this session */
    if (path == ST3_PATH_NONE) return no_id(msg, n);
    if (path == ST3_PATH_GENERIC) return preview3(rom, slot, msg, n); /* card_end done there */
    char vol[3], dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = mount(rom, vol);
    bool opened = ok && open_map(file);
    if (ok) ok = ss_open();
    if (ok) {
        ok = opened ? stream_file(F_PREV, PREV_SIZE / 512, STREAM_FB) : (!s_live_ok || write_fb(s_live));
        ss_close();
        if (s_live_ok) s_live_shown = ok && !opened;
    }
    if (opened) f_close(&s_f);
    f_mount(NULL, vol, 0);
    card_end();
    if (!ok) snprintf(msg, n, "preview failed");
    return ok;
}

void state_file_name(const char *rom, int slot, char *out, size_t n)
{
    char dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    const char *b = strrchr(file, '/');
    snprintf(out, n, "%s", b ? b + 1 : file);
}

bool state_file_read(const char *rom, int slot, bool (*out)(void *ctx, const uint8_t *d, size_t len), void *ctx,
                     char *msg, size_t n)
{
    static uint8_t *chunk;
    enum { CHUNK = 8192 };
    msg[0] = 0;
    if (!chunk) chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!chunk) {
        snprintf(msg, n, "no memory");
        return false;
    }
    if (!card_begin(msg, n)) return false;
    char vol[3], dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = mount(rom, vol);
    bool opened = ok && f_open(&s_f, file, FA_READ) == FR_OK;
    if (!opened) snprintf(msg, n, ok ? "slot %d is empty" : "card not readable", slot);
    ok = opened;
    uint32_t total = 0;
    while (ok) {
        UINT got = 0;
        ok = f_read(&s_f, chunk, CHUNK, &got) == FR_OK;
        if (!ok) snprintf(msg, n, "%s: read error", file);
        if (!ok || !got) break;
        ok = out(ctx, chunk, got);
        if (!ok) snprintf(msg, n, "the download was cut off");
        total += got;
    }
    if (opened) f_close(&s_f);
    f_mount(NULL, vol, 0);
    card_end();
    if (ok) snprintf(msg, n, "sent %s (%lu bytes)", file, (unsigned long)total);
    printf("state: %s\n", msg);
    return ok;
}

/* The ROM a state file was saved from: its header's file name in the STATES
 * folder's parent (as the browser does). One card session. */
bool state_rom_path(const char *rom, int slot, char *out, size_t on, int *core, char *msg, size_t n)
{
    msg[0] = 0;
    out[0] = 0;
    if (core) *core = -1;
    if (!card_begin(msg, n)) return false;
    char vol[3], dir[260], file[300];
    paths(rom, slot, dir, sizeof dir, file, sizeof file, NULL, 0);
    bool ok = mount(rom, vol);
    bool opened = ok && f_open(&s_f, file, FA_READ) == FR_OK;
    if (!opened) snprintf(msg, n, ok ? "slot %d is empty" : "card not readable", slot);
    if (opened) {
        hdr3_t h3;
        hdr_t h;
        UINT got = 0;
        if (f_read(&s_f, &h3, sizeof h3, &got) == FR_OK && got >= sizeof h && (h = h3.h, !memcmp(h.magic, "TLST", 4)) && h.rom[0]) {
            h.rom[sizeof h.rom - 1] = 0;
            int dl = (int)strlen(dir) - 7; /* dir = "<rom dir>/STATES" */
            snprintf(out, on, "%.*s/%s", dl > 0 ? dl : 0, dir, h.rom);
            if (core) *core = h.format == FORMAT ? CORE_ID_NES : h.format == FORMAT3 && got == sizeof h3 ? h3.core_id : -1;
        } else
            snprintf(msg, n, "%s: not a state file this firmware reads", file);
        f_close(&s_f);
    }
    if (ok) f_mount(NULL, vol, 0);
    card_end();
    return out[0] != 0;
}

/* ---------------------------------------------------------------- browser */

static state_entry_t *s_found;
static int s_nfound, s_maxfound;

/* a state file name: NAME.S1 .. NAME.S4, NAME.SA */
static int slot_of(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot || strlen(dot) != 3 || (dot[1] != 'S' && dot[1] != 's')) return -1;
    char c = dot[2];
    return c >= '1' && c <= '4' ? c - '0' : c == 'A' || c == 'a' ? STATE_AUTO : -1;
}

/* STATES folders known to hold states (NVS "stdirs", newline separated), so
 * the browser reads those instead of walking the whole card (the FreeDOS
 * partition alone takes ~11 s). Every save adds its folder; the full walk
 * runs only while the list is empty. */
#define DIRS_MAX 2048
static char s_dirs[DIRS_MAX];
static bool s_dirs_loaded, s_dirs_changed;

static void dirs_load(void)
{
    if (s_dirs_loaded) return;
    s_dirs_loaded = true;
    s_dirs[0] = 0;
    nvs_handle_t h;
    size_t len = sizeof s_dirs;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "stdirs", s_dirs, &len) != ESP_OK) s_dirs[0] = 0;
        else s_dirs[len < sizeof s_dirs ? len : sizeof s_dirs - 1] = 0;
        nvs_close(h);
    }
}

static void dirs_add(const char *dir)
{
    dirs_load();
    size_t dl = strlen(dir), have = strlen(s_dirs);
    for (const char *p = s_dirs; *p;) { /* already there? */
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == dl && !strncasecmp(p, dir, dl)) return;
        p += l + (e ? 1 : 0);
    }
    if (have + dl + 2 > sizeof s_dirs) return;
    snprintf(s_dirs + have, sizeof s_dirs - have, "%s\n", dir);
    s_dirs_changed = true;
}

static void dirs_save(void)
{
    if (!s_dirs_changed) return;
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "stdirs", s_dirs, strlen(s_dirs));
        nvs_commit(h);
        nvs_close(h);
    }
    s_dirs_changed = false;
}

/* FAT date/time (local = UTC here) to unix seconds; 0 if before 2023 (clock not set) */
static int64_t fat_time(WORD d, WORD t)
{
    struct tm tm = {.tm_year = (d >> 9) + 80, .tm_mon = ((d >> 5) & 15) - 1, .tm_mday = d & 31,
                    .tm_hour = t >> 11, .tm_min = (t >> 5) & 63, .tm_sec = (t & 31) * 2};
    time_t u = mktime(&tm);
    return u > 1700000000 ? (int64_t)u : 0;
}

/* Directory entries only (no file is opened): the ROM name comes from the
 * header when the entry's page is shown (state_previews_to_core). */
static void scan_states_dir(const char *dir)
{
    static FF_DIR d;
    static FILINFO fi;
    if (f_opendir(&d, dir) != FR_OK) return;
    while (s_nfound < s_maxfound && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        int slot = slot_of(fi.fname);
        if ((fi.fattrib & AM_DIR) || slot < 0 || fi.fsize < 1024) continue; /* header and at least one sector */
        state_entry_t *e = &s_found[s_nfound++];
        snprintf(e->file, sizeof e->file, "%s/%s", dir, fi.fname);
        e->rom[0] = 0;
        e->core = -1;
        e->slot = slot;
        e->time = fat_time(fi.fdate, fi.ftime);
        dirs_add(dir);
    }
    f_closedir(&d);
}

static void walk(char *path, size_t cap, int depth)
{
    FF_DIR d;
    FILINFO fi;
    if (f_opendir(&d, path) != FR_OK) return;
    size_t pl = strlen(path);
    while (s_nfound < s_maxfound && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR) || fi.fname[0] == '.' || (fi.fattrib & (AM_SYS | AM_HID))) continue;
        if (pl + strlen(fi.fname) + 2 >= cap) continue;
        snprintf(path + pl, cap - pl, "%s%s", path[pl - 1] == '/' ? "" : "/", fi.fname);
        if (!strcasecmp(fi.fname, "STATES")) scan_states_dir(path);
        else if (depth < 4) walk(path, cap, depth + 1);
        path[pl] = 0;
    }
    f_closedir(&d);
}

static int newest_first(const void *a, const void *b)
{
    const state_entry_t *x = a, *y = b;
    return x->time < y->time ? 1 : x->time > y->time ? -1 : strcmp(x->file, y->file);
}

int state_find_all(state_entry_t *out, int max, char *msg, size_t n)
{
    msg[0] = 0;
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return -1;
    s_found = out, s_nfound = 0, s_maxfound = max;
    static char path[260];
    int vols = 0;
    dirs_load();
    bool walked = !s_dirs[0];
    if (!walked) { /* the known folders */
        static char list[DIRS_MAX];
        snprintf(list, sizeof list, "%s", s_dirs);
        for (char *p = list, *e; *p; p = e + 1) {
            if (!(e = strchr(p, '\n'))) break;
            *e = 0;
            char vol[3] = {p[0], ':', 0};
            if (f_mount(&s_fs, vol, 1) != FR_OK) continue;
            vols++;
            scan_states_dir(p);
            f_mount(NULL, vol, 0);
        }
    } else /* nothing known yet: walk both partitions once */
        for (int v = 0; v < 2; v++) {
            char vol[3] = {(char)('0' + v), ':', 0};
            if (f_mount(&s_fs, vol, 1) != FR_OK) continue;
            vols++;
            snprintf(path, sizeof path, "%s/", vol);
            walk(path, sizeof path, 1);
            f_mount(NULL, vol, 0);
        }
    card_end();
    dirs_save();
    if (walked && !vols) {
        snprintf(msg, n, "card not readable");
        return -1;
    }
    qsort(out, s_nfound, sizeof *out, newest_first);
    snprintf(msg, n, "%d save states (%lld ms, %s)", s_nfound, (esp_timer_get_time() - t0) / 1000,
             walked ? "whole card walked" : "known folders");
    printf("state: browser: %s\n", msg);
    return s_nfound;
}

/* ---------------------------------------------------------------- index */
static state_game_t *s_ix;
static int s_nix, s_cix;
static bool s_ix_ok;

void state_index_drop(void) { s_ix_ok = false; }

/* the index is shared by the menu task and the web server: built and copied under this */
static SemaphoreHandle_t ix_lock(void)
{
    static StaticSemaphore_t b;
    static SemaphoreHandle_t m;
    static portMUX_TYPE once = portMUX_INITIALIZER_UNLOCKED;
    taskENTER_CRITICAL(&once);
    if (!m) m = xSemaphoreCreateMutexStatic(&b);
    taskEXIT_CRITICAL(&once);
    return m;
}

static state_game_t *ix_get(const char *dir, const char *stem)
{
    for (int i = 0; i < s_nix; i++)
        if (!strcasecmp(s_ix[i].dir, dir) && !strcasecmp(s_ix[i].stem, stem)) return &s_ix[i];
    if (s_nix == s_cix) { /* grows as needed: no fixed limit */
        int nc = s_cix ? s_cix * 2 : 64;
        state_game_t *g = heap_caps_realloc(s_ix, nc * sizeof *g, MALLOC_CAP_SPIRAM);
        if (!g) return NULL;
        s_ix = g, s_cix = nc;
    }
    state_game_t *g = &s_ix[s_nix++];
    memset(g, 0, sizeof *g);
    g->core = -1;
    snprintf(g->dir, sizeof g->dir, "%s", dir);
    snprintf(g->stem, sizeof g->stem, "%s", stem);
    return g;
}

void state_core_name(int core, char *out, size_t n)
{
    core_header_t h;
    for (int id = 0; core >= 0 && id <= CORE_ID_MAX; id++)
        if (storage_hwid(id) == core && storage_header(id, &h)) {
            const char *nm = strncasecmp(h.name, "tangLoader ", 11) ? h.name : h.name + 11;
            snprintf(out, n, "%s", nm);
            return;
        }
    if (core < 0) snprintf(out, n, "Unknown");
    else if (core == CORE_ID_NES) snprintf(out, n, "NES");
    else snprintf(out, n, "Core 0x%02X", core & 0xFF);
}

static int ix_build(char *msg, size_t n)
{
    int64_t t0 = esp_timer_get_time();
    s_nix = 0;
    dirs_load();
    if (!s_dirs[0]) { /* nothing known yet: the one full walk finds the STATES folders */
        static state_entry_t probe_e[4];
        if (state_find_all(probe_e, 4, msg, n) < 0) return -1;
    }
    if (!card_begin(msg, n)) return -1;
    static char list[DIRS_MAX];
    snprintf(list, sizeof list, "%s", s_dirs);
    static FF_DIR d;
    static FILINFO fi;
    for (char *p = list, *e; *p; p = e + 1) {
        if (!(e = strchr(p, '\n'))) break;
        *e = 0;
        char vol[3] = {p[0], ':', 0};
        if (f_mount(&s_fs, vol, 1) != FR_OK) continue;
        int dl = (int)strlen(p) - 7; /* p = "<rom dir>/STATES" */
        char rdir[200];
        snprintf(rdir, sizeof rdir, "%.*s", dl > 0 ? dl : 0, p);
        int first = s_nix;
        if (f_opendir(&d, p) == FR_OK) {
            while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
                int slot = slot_of(fi.fname);
                if ((fi.fattrib & AM_DIR) || slot < 0 || fi.fsize < 1024) continue;
                const char *dot = strrchr(fi.fname, '.');
                char stem[96];
                snprintf(stem, sizeof stem, "%.*s", (int)(dot - fi.fname), fi.fname);
                state_game_t *g = ix_get(rdir, stem);
                if (!g) break;
                g->used |= 1 << slot; /* checked below */
            }
            f_closedir(&d);
        }
        /* each slot's header, by the rule state_scan (Load state) uses: only
         * states count, timed by the header; the game's core and ROM from them */
        for (int i = first; i < s_nix; i++) {
            state_game_t *g = &s_ix[i];
            uint8_t found = g->used;
            g->used = 0, g->newest = 0;
            for (int sl = 0; sl < STATE_SLOTS; sl++) {
                if (!(found & 1 << sl)) continue;
                char f[320];
                snprintf(f, sizeof f, "%s/%s.S%c", p, g->stem, sl == STATE_AUTO ? 'A' : '0' + sl);
                hdr3_t h3;
                UINT got = 0;
                if (f_open(&s_f, f, FA_READ) != FR_OK) continue;
                if (f_read(&s_f, &h3, sizeof h3, &got) == FR_OK && got == sizeof h3 && !memcmp(h3.h.magic, "TLST", 4) &&
                    ((h3.h.format == FORMAT && f_size(&s_f) >= F_SIZE) || st3_plausible(&h3, (uint32_t)f_size(&s_f)))) {
                    g->used |= 1 << sl;
                    g->t[sl] = h3.h.time;
                    if (h3.h.time > g->newest) g->newest = h3.h.time;
                    if (!g->rom[0]) {
                        g->core = h3.h.format == FORMAT ? CORE_ID_NES : h3.core_id;
                        h3.h.rom[sizeof h3.h.rom - 1] = 0;
                        snprintf(g->rom, sizeof g->rom, "%s", h3.h.rom);
                    }
                }
                f_close(&s_f);
            }
        }
        /* games none of whose files is a state: not listed */
        int k = first;
        for (int i = first; i < s_nix; i++)
            if (s_ix[i].used) s_ix[k++] = s_ix[i];
        s_nix = k;
        f_mount(NULL, vol, 0);
    }
    card_end();
    /* clean names: each ROM folder's index once */
    static rom_info_t *ri;
    enum { RI = 1000 };
    if (!ri) ri = heap_caps_malloc(RI * sizeof *ri, MALLOC_CAP_SPIRAM);
    for (int i = 0; i < s_nix; i++) {
        if (s_ix[i].title[0]) continue;
        char m2[120];
        int nr = ri ? rominfo_load(s_ix[i].dir, ri, RI, m2, sizeof m2) : -1;
        for (int k = i; k < s_nix; k++) {
            state_game_t *g = &s_ix[k];
            if (g->title[0] || strcasecmp(g->dir, s_ix[i].dir)) continue;
            for (int r = 0; r < nr && !g->title[0]; r++)
                if (ri[r].name[0] && g->rom[0] && !strcasecmp(ri[r].file, g->rom)) snprintf(g->title, sizeof g->title, "%s", ri[r].name);
            if (!g->title[0]) snprintf(g->title, sizeof g->title, "%s", g->rom[0] ? g->rom : g->stem);
        }
    }
    s_ix_ok = true;
    snprintf(msg, n, "%d games with save states (%lld ms)", s_nix, (esp_timer_get_time() - t0) / 1000);
    printf("state: index: %s\n", msg);
    return s_nix;
}

int state_index_copy(state_game_t **buf, int *cap, bool refresh, char *msg, size_t n)
{
    msg[0] = 0;
    xSemaphoreTake(ix_lock(), portMAX_DELAY);
    int got = s_ix_ok && !refresh ? s_nix : ix_build(msg, n);
    if (got > *cap) {
        state_game_t *b = heap_caps_realloc(*buf, got * sizeof *b, MALLOC_CAP_SPIRAM);
        if (b) *buf = b, *cap = got;
        else got = -1, snprintf(msg, n, "no memory for %d games", s_nix);
    }
    if (got > 0) memcpy(*buf, s_ix, got * sizeof **buf);
    xSemaphoreGive(ix_lock());
    return got;
}

/* Legacy NES preview colors; BSD-licensed MAME calculation.
 * FPGA game video and previews carrying their own palettes are unchanged. */
static const uint8_t s_nes_pal[64 * 4] = {
#include "nes_preview_palette.inc"
};

// A top-down, indexed Windows BMP. Keep the palette and native pixels so
// capturing a frame requires neither an FPGA overlay nor a color encoder.
typedef struct __attribute__((packed)) {
    uint16_t magic;
    uint32_t size, reserved, offset, dib_size;
    int32_t width, height;
    uint16_t planes, bits;
    uint32_t compression, pixels, xppm, yppm, colors, important;
} bmp_header_t;
_Static_assert(sizeof(bmp_header_t) == 54, "BMP header size");

// The core pins the displayed SDRAM buffer and exposes native packed rows
// plus the board palette. Arkanoid has 512 colors, so export it as RGB24.
static bool arcade_screenshot(int core, bool paused, uint8_t **image, size_t *size, char *msg, size_t n)
{
    bool ark = core == ARC_ARKANOID;
    int bits = ark ? 16 : core == ARC_PACMAN ? 4 : 8;
    int colors = ark ? 512 : 1 << bits;
    int flags = shell_creg_r8(ARC_CONTROL);
    int native = ark ? 256 : 288;
    int width = flags & 2 ? 224 : native, height = flags & 2 ? native : 224;
    int stride = width * (ark ? 3 : 1);
    size_t offset = sizeof(bmp_header_t) + (ark ? 0 : colors * 4);
    uint8_t *bmp = heap_caps_malloc(offset + height * stride, MALLOC_CAP_SPIRAM);
    uint8_t *palette = malloc(colors * 4);
    uint8_t row[512];
    bool ok = bmp && palette && flags >= 0;
    bool attempted = ok;
    if (ok && !paused) ok = shell_cmd(SH_CORE_CTRL, 2, NULL);
    if (ok) ok = shell_creg_w8(ARC_CONTROL, 1) && shell_creg_block_read(ARC_PALETTE, palette, colors * 4);
    for (int y = 0; ok && y < height; y++) {
        if ((y & 255) == 0) ok = shell_creg_w8(ARC_ROW_HI, y >> 8);
        ok = ok && shell_creg_w8(ARC_ROW_LO, y & 255);
        int64_t deadline = esp_timer_get_time() + 150000;
        while (ok) {
            int status = shell_creg_r8(ARC_CONTROL);
            if (status < 0 || !(status & 4) || esp_timer_get_time() >= deadline) { ok = false; break; }
            if (status & 1) break;
            vTaskDelay(1);
        }
        if (!ok || !(ok = shell_creg_block_read(ARC_LINE, row, width * bits / 8))) break;
        uint8_t *dest = bmp + offset + y * stride;
        if (bits == 8) memcpy(dest, row, width);
        else for (int x = 0; x < width; x++) {
            if (ark) {
                int index = row[x*2] | ((row[x*2+1] & 1) << 8);
                memcpy(dest + 3*x, palette + 4*index, 3);
            } else dest[x] = (row[x/2] >> (4*(x&1))) & 15;
        }
    }
    if (attempted && !shell_creg_w8(ARC_CONTROL, 0)) ok = false;
    if (attempted && !paused && !shell_cmd(SH_CORE_CTRL, 0, NULL)) ok = false;
    if (ok) {
        if (!ark) memcpy(bmp + sizeof(bmp_header_t), palette, colors * 4);
        *size = offset + stride * height;
        bmp_header_t header = {.magic=0x4d42, .size=*size, .offset=offset, .dib_size=40,
                               .width=width, .height=-height, .planes=1, .bits=ark ? 24 : 8,
                               .pixels=stride*height, .colors=ark ? 0 : colors};
        memcpy(bmp, &header, sizeof header);
        *image = bmp;
    } else { free(bmp); snprintf(msg, n, "Could not read the arcade frame"); }
    free(palette);
    return ok;
}

bool state_screenshot(bool paused, uint8_t **image, size_t *size, char *msg, size_t n)
{
    *image = NULL;
    *size = 0;
    int core = running_core();
    if (shell_version() >= 4 && arcade_frame(core)) return arcade_screenshot(core, paused, image, size, msg, n);
    bool nes = core == CORE_ID_NES;
    eng_t engine = {0};
    char why[96];
    if (shell_version() < 4 || core < 0 || core == CORE_ID_MENU ||
        !(nes ? shell_creg_r8(R_VER) == CORE_VER : probe(&engine, why, sizeof why) && engine.has_pv)) {
        snprintf(msg, n, "This core does not provide a game frame for screenshots");
        return false;
    }
    int width = nes ? 256 : engine.pv_width, rows = nes ? 240 : engine.pv_rows;
    int stride = (width + 3) & ~3, colors = nes ? 64 : 1 << engine.pv_bits;
    size_t offset = sizeof(bmp_header_t) + colors * 4;
    uint8_t *bmp = heap_caps_calloc(1, offset + stride * rows, MALLOC_CAP_SPIRAM);
    if (!bmp) { snprintf(msg, n, "Not enough memory for screenshot"); return false; }
    bool ok = paused || shell_cmd(SH_CORE_CTRL, 2, NULL);
    if (ok && !paused) vTaskDelay(pdMS_TO_TICKS(50)); /* reach the pause boundary */
    bool opened = ok && ss_open();
    ok = opened;
    uint8_t *palette = bmp + sizeof(bmp_header_t), *pixels = bmp + offset;
    if (nes && ok) {
        memcpy(palette, s_nes_pal, sizeof s_nes_pal);
        ok = read_fb(pixels);
    } else if (ok) {
        stpv_io = (stpv_io_t){pv_rd8, pv_wr8, pv_pause};
        if ((ok = pv_acquire())) {
            rows = shell_creg_r8(R_PV_ROWS);
            ok = rows > 0 && rows <= engine.pv_rows &&
                 shell_creg_block_read(engine.pal_addr, palette, colors * 4) &&
                 shell_creg_block_read(engine.pv_addr, pixels, rows * width);
            if (!pv_release()) ok = false;
        }
    }
    if (opened && !shell_creg_w8(R_CTL, 0)) ok = false;
    if (!paused && !shell_cmd(SH_CORE_CTRL, 0, NULL)) ok = false;
    if (!ok) { free(bmp); snprintf(msg, n, "Could not capture the game frame"); return false; }
    for (int i = 0; i < colors; i++) {
        uint8_t *c = palette + i * 4, red = c[0];
        c[0] = c[2]; c[2] = red; c[3] = 0;
    }
    if (stride != width) {
        for (int y = rows - 1; y >= 0; y--) {
            memmove(pixels + y * stride, pixels + y * width, width);
            memset(pixels + y * stride + width, 0, stride - width);
        }
    }
    *size = offset + stride * rows;
    bmp_header_t header = {.magic=0x4d42, .size=*size, .offset=offset, .dib_size=40,
                           .width=width, .height=-rows, .planes=1, .bits=8,
                           .pixels=stride*rows, .colors=colors};
    memcpy(bmp, &header, sizeof header);
    *image = bmp;
    return true;
}

bool state_save_screenshot(const char *rom, char *msg, size_t n)
{
    if (!card_begin(msg, n)) return false;
    uint8_t *bmp;
    size_t bytes;
    bool ok = state_screenshot(true, &bmp, &bytes, msg, n);
    if (ok) {
        char vol[3] = {rom && rom[0]=='1' ? '1' : '0', ':', 0};
        char dir[16], path[32];
        snprintf(dir, sizeof dir, "%s/SHOTS", vol);
        FRESULT r = f_mount(&s_fs, vol, 1);
        card_write_enable(true);
        if (r == FR_OK) {
            r = f_mkdir(dir);
            if (r == FR_EXIST) r = FR_OK;
        }
        if (r == FR_OK) {
            uint32_t serial = (uint32_t)time(NULL);
            for (int i = 0; i < 256; i++) {
                snprintf(path, sizeof path, "%s/%08lX.BMP", dir, (unsigned long)(serial+i));
                r = f_open(&s_f, path, FA_CREATE_NEW | FA_WRITE);
                if (r != FR_EXIST) break;
            }
            if (r == FR_OK) {
                UINT written = 0;
                r = f_write(&s_f, bmp, bytes, &written);
                FRESULT close_result = f_close(&s_f);
                if (r == FR_OK) r = close_result;
                if (r == FR_OK && written != bytes) r = FR_DISK_ERR;
                if (r != FR_OK) f_unlink(path);
            }
        }
        card_write_enable(false);
        f_mount(NULL, vol, 0);
        ok = r == FR_OK;
        if (ok) snprintf(msg, n, "Saved %s", path);
        else snprintf(msg, n, "Screenshot: %s", card_fr_str(r));
        free(bmp);
    }
    card_end();
    return ok;
}

bool state_preview_to_core(state_entry_t *e, int x, int y, bool *ok, char *msg, size_t n)
{
    msg[0] = 0;
    *ok = false;
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return false;
    char vol[3];
    /* the slot off while its image is replaced */
    if (gfx_slot_off(GFX_PREV) && e && mount(e->file, vol)) {
        hdr3_t h3;
        UINT got = 0;
        if (open_map_n(e->file, 1024)) {
            uint32_t fsize = (uint32_t)f_size(&s_f);
            if (f_read(&s_f, &h3, sizeof h3, &got) == FR_OK && got == sizeof h3 && !memcmp(h3.h.magic, "TLST", 4)) {
                hdr_t h = h3.h; /* the game: the STATES folder's parent + the ROM name */
                h.rom[sizeof h.rom - 1] = 0;
                const char *sl = strrchr(e->file, '/');
                int pl = sl ? (int)(sl - e->file) - 7 : 0;
                if (pl > 0) snprintf(e->rom, sizeof e->rom, "%.*s/%s", pl, e->file, h.rom);
                if (h.time) e->time = h.time;
                char why[80];
                if (h.format == FORMAT && fsize >= F_SIZE) { /* the NES: its 256 x 240 picture, in the NES's colors */
                    e->core = CORE_ID_NES;
                    *ok = shell_stream_to_core(GFX_ROW_ADDR(GFX_PREV_ROW), s_nes_pal, sizeof s_nes_pal) &&
                          gfx_window(GFX_PREV_ROW, 256) && stream_file(F_PREV, PREV_SIZE / 512, GFX_WIN) &&
                          gfx_slot(GFX_PREV, GFX_PREV_ROW, x, y, 256, 256, 240, false);
                } else if (h.format == FORMAT3) {
                    e->core = h3.core_id;
                    const st3_prev_t *v = &h3.pv;
                    /* the file's own format, straight from the card, over 256 pixels (the slack a last sector adds fits) */
                    if (st3_preview_meta_ok(&h3, fsize, why, sizeof why) && 1 + v->rows + (511 + v->width) / v->width <= GFX_PREV_ROWS)
                        *ok = stream_file(v->pal_sector, 1, GFX_ROW_ADDR(GFX_PREV_ROW)) && gfx_window(GFX_PREV_ROW, v->width) &&
                              stream_file(v->sector, (v->len + 511) / 512, GFX_WIN) &&
                              gfx_slot(GFX_PREV, GFX_PREV_ROW, x, y, v->width, 256, v->rows, false);
                }
            }
            f_close(&s_f);
        }
        f_mount(NULL, vol, 0);
    }
    card_end();
    snprintf(msg, n, "%s (%lld ms)", *ok ? "picture shown" : "no picture", (esp_timer_get_time() - t0) / 1000);
    return true;
}

void state_age(int64_t t, char *out, size_t n)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t now = tv.tv_sec;
    if (!t || now < 1700000000 || t > now + 60) {
        snprintf(out, n, "%s", t ? "" : "");
        return;
    }
    int64_t d = now - t;
    if (d < 90) snprintf(out, n, "just now");
    else if (d < 3600) snprintf(out, n, "%lld min ago", d / 60);
    else if (d < 2 * 3600) snprintf(out, n, "1 hour ago");
    else if (d < 86400) snprintf(out, n, "%lld hours ago", d / 3600);
    else if (d < 2 * 86400) snprintf(out, n, "yesterday");
    else if (d < 30 * 86400) snprintf(out, n, "%lld days ago", d / 86400);
    else {
        time_t tt = (time_t)t;
        struct tm tm;
        gmtime_r(&tt, &tm);
        strftime(out, n, "%b %d %Y", &tm);
    }
}

/* Console check: files of two slots equal from sector 1 on (everything but
 * the header): a load followed by a save, with the game held, must give
 * the same state back. */
bool state_compare(const char *rom, int a, int b, char *msg, size_t n)
{
    msg[0] = 0;
    if (!bufs()) return false;
    if (!card_begin(msg, n)) return false;
    char vol[3], dir[260], fa[300], fb[300];
    paths(rom, a, dir, sizeof dir, fa, sizeof fa, NULL, 0);
    paths(rom, b, dir, sizeof dir, fb, sizeof fb, NULL, 0);
    bool ok = mount(rom, vol);
    static FIL f2;
    UINT g1 = 0, g2 = 0;
    ok = ok && f_open(&s_f, fa, FA_READ) == FR_OK;
    if (ok && f_open(&f2, fb, FA_READ) != FR_OK) { f_close(&s_f); ok = false; }
    int diff = 0, first = -1, fmt = 0;
    uint32_t size = 0;
    static const char *part[] = {"header", "chain", "PPU", "MMC5 RAM", "MMC5 RAM"};
    if (ok) {
        /* both files in chunks of PREV_SIZE (s_buf and s_live), header skipped */
        size = (uint32_t)f_size(&s_f);
        /* format 3: the machine regions only (a preview is not state: right
         * after a load the screen still shows the frame from before it) */
        hdr3_t h3a, h3b;
        UINT ga = 0, gb = 0;
        if (f_read(&s_f, &h3a, sizeof h3a, &ga) == FR_OK && f_read(&f2, &h3b, sizeof h3b, &gb) == FR_OK && ga == sizeof h3a &&
            gb == sizeof h3b && h3a.h.format == FORMAT3 && h3b.h.format == FORMAT3 && h3a.nreg >= 1 && h3a.nreg <= ST3_MAX_REG) {
            const reg_t *last = &h3a.reg[h3a.nreg - 1];
            uint32_t mend = (last->sector + (last->len + 511) / 512) * 512;
            if (mend <= size && mend <= f_size(&f2)) size = mend;
        }
        f_lseek(&s_f, 0);
        f_lseek(&f2, 0);
        ok = size == f_size(&f2) || (h3a.h.format == FORMAT3 && size <= f_size(&f2));
        for (uint32_t pos = 0; ok && pos < size; pos += PREV_SIZE) {
            UINT k = size - pos < PREV_SIZE ? size - pos : PREV_SIZE;
            ok = f_read(&s_f, s_buf, k, &g1) == FR_OK && f_read(&f2, s_live, k, &g2) == FR_OK && g1 == k && g2 == k;
            if (ok && !pos && k >= 6) fmt = s_buf[4] | s_buf[5] << 8;
            for (UINT i = pos ? 0 : 512; ok && i < k; i++)
                if (s_buf[i] != s_live[i]) { if (first < 0) first = (int)(pos + i); diff++; }
            vTaskDelay(1); /* card reads over the shell keep this core busy: let IDLE feed the watchdog */
        }
        f_close(&s_f);
        f_close(&f2);
    }
    f_mount(NULL, vol, 0);
    card_end();
    s_live_ok = false;
    if (!ok) snprintf(msg, n, "cannot read both files (or their sizes differ)");
    else if (!diff) snprintf(msg, n, "%s and %s: the same (all %lu sectors after the header)", fa, fb,
                             (unsigned long)(size / 512 - 1));
    else {
        int sec = first / 512;
        if (fmt == FORMAT3) snprintf(msg, n, "%d bytes differ, first at byte %d (sector %d)", diff, first, sec);
        else snprintf(msg, n, "%d bytes differ, first at byte %d (sector %d: %s)", diff, first, sec,
                      sec < F_SD ? part[sec] : sec < F_PREV ? "SDRAM" : sec < F_SECTORS ? "preview" : "extra RAM");
    }
    return ok && !diff;
}
