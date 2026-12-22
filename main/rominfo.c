/* ROM info and box art: see rominfo.h and docs/ROMINFO.md. */
#include "rominfo.h"
#include "gfx.h"
#include "savefile.h"

#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cardfs.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ops.h"
#include "sd.h"
#include "shell.h"
#include "storage.h"
#include "sysrom.h"
#include "library.h"

#define INDEX_MAX (512 * 1024)
#define ART_STRIDE 224 /* the file's line length */
#define ART_VERSION 2

static FATFS s_fs;
static FIL s_f;
static DWORD s_clmt[64];
static volatile uint32_t s_gen, s_theme_gen;
uint32_t rominfo_gen(void) { return s_gen; }
uint32_t rominfo_theme_gen(void) { return s_theme_gen; }

static bool mount(const char *path, char *vol)
{
    if (!path[0] || path[1] != ':') return false;
    vol[0] = path[0], vol[1] = ':', vol[2] = 0;
    return f_mount(&s_fs, vol, 1) == FR_OK;
}

/* ---------------------------------------------------------------- index */

/* next tab-separated field of line (cut in place); "" past the end */
static char *field(char **p)
{
    char *s = *p;
    if (!s) return "";
    char *t = strchr(s, '\t');
    if (t) *t = 0, *p = t + 1;
    else *p = NULL;
    return s;
}

/* INDEX.TXT text (cut in place) -> entries; returns the count */
static int parse_index(char *buf, rom_info_t *out, int max)
{
    int count = 0;
    for (char *line = buf, *next; line && *line && count < max; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            *next++ = 0;
            while (*next == '\r' || *next == '\n') next++;
        }
        if (line[0] == '#' || !line[0]) continue;
        char *p = line;
        rom_info_t *e = &out[count];
        memset(e, 0, sizeof *e);
        snprintf(e->file, sizeof e->file, "%s", field(&p));
        field(&p); /* crc: the web page's */
        snprintf(e->name, sizeof e->name, "%s", field(&p));
        snprintf(e->year, sizeof e->year, "%s", field(&p));
        snprintf(e->publisher, sizeof e->publisher, "%s", field(&p));
        snprintf(e->developer, sizeof e->developer, "%s", field(&p));
        snprintf(e->genre, sizeof e->genre, "%s", field(&p));
        e->players = (uint8_t)atoi(field(&p));
        e->art = field(&p)[0] == '1';
        if (e->file[0]) count++;
    }
    return count;
}

static char *s_index_buf; /* INDEX_MAX + 1, PSRAM; used inside a card session only */

int rominfo_load(const char *dir, rom_info_t *out, int max, char *msg, size_t n)
{
    msg[0] = 0;
    if (!s_index_buf) s_index_buf = heap_caps_malloc(INDEX_MAX + 1, MALLOC_CAP_SPIRAM);
    char *buf = s_index_buf;
    if (!buf) {
        snprintf(msg, n, "no memory");
        return -1;
    }
    char path[300], vol[3] = "";
    snprintf(path, sizeof path, "%s%sINFO/INDEX.TXT", dir, dir[strlen(dir) - 1] == '/' ? "" : "/");
    if (!card_begin(msg, n)) return -1;
    UINT got = 0;
    bool ok = mount(dir, vol) && f_open(&s_f, path, FA_READ) == FR_OK;
    if (ok) {
        ok = f_read(&s_f, buf, INDEX_MAX, &got) == FR_OK;
        f_close(&s_f);
    }
    if (vol[0]) f_mount(NULL, vol, 0);
    if (!ok) {
        card_end();
        snprintf(msg, n, "no %s", path);
        return -1;
    }
    /* parsed before the session ends: the ops lock also keeps the menu and
     * the web page (save-state names) off the shared buffer */
    buf[got] = 0;
    int count = parse_index(buf, out, max);
    card_end();
    snprintf(msg, n, "%d entries in %s", count, path);
    return count;
}

/* ---------------------------------------------------------------- box art */

typedef struct {
    char magic[6]; /* "TLART" + 0 */
    uint8_t version, pad;
    uint16_t w, h;
} art_hdr_t;

static void art_name(const char *dir, const char *rom, char *out, size_t n)
{
    const char *dot = strrchr(rom, '.');
    int bl = dot ? (int)(dot - rom) : (int)strlen(rom);
    snprintf(out, n, "%s%sINFO/%.*s.ART", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", bl, rom);
}

void rominfo_art_off(void) { gfx_slot_off(GFX_ART); }

bool rominfo_art_to_core(const char *dir, const char *rom, int px, int py, int pw, int *w, int *h, char *msg,
                         size_t n)
{
    static uint8_t sec[512];
    msg[0] = 0;
    *w = *h = 0;
    int64_t t0 = esp_timer_get_time();
    char path[300], vol[3] = "";
    art_name(dir, rom, path, sizeof path);
    if (!card_begin(msg, n)) return false;
    bool ok = mount(dir, vol) && f_open(&s_f, path, FA_READ) == FR_OK;
    if (!ok) snprintf(msg, n, "no %s", path);
    bool opened = ok;
    UINT got = 0;
    const art_hdr_t *a = (const art_hdr_t *)sec;
    if (ok) {
        ok = f_read(&s_f, sec, 512, &got) == FR_OK && got == 512 && !memcmp(a->magic, "TLART", 6) && a->version == ART_VERSION &&
             a->w >= 1 && a->w <= ART_MAX_W && a->h >= 1 && a->h <= ART_MAX_H &&
             f_size(&s_f) >= 512 + (FSIZE_t)a->h * ART_STRIDE;
        if (!ok) snprintf(msg, n, "%s: not a box art file (version %d: refresh it from the web page)", path, a->version);
    }
    if (ok) { /* the slot off while its image is replaced; the pixels straight from the card, by the file's cluster map, into the SDRAM */
        ok = gfx_slot_off(GFX_ART) && gfx_window(GFX_ART_ROW, ART_STRIDE);
        s_f.cltbl = s_clmt;
        s_clmt[0] = sizeof s_clmt / sizeof s_clmt[0];
        ok = ok && f_lseek(&s_f, CREATE_LINKMAP) == FR_OK;
        uint32_t first = 1, count = ((uint32_t)a->h * ART_STRIDE + 511) / 512, pos = 0, addr = GFX_WIN;
        for (int i = 1; ok && count && s_clmt[i]; i += 2) {
            uint32_t len = s_clmt[i] * s_fs.csize, lba = s_fs.database + (s_clmt[i + 1] - 2) * s_fs.csize;
            if (first < pos + len) {
                uint32_t skip = first - pos, k = len - skip < count ? len - skip : count;
                ok = sd_stream(lba + skip, k, addr);
                first += k, count -= k, addr += k * 512;
            }
            pos += len;
        }
        ok = ok && count == 0;
        if (!ok) snprintf(msg, n, "%s: card read failed", path);
    }
    if (ok) ok = shell_stream_to_core(GFX_ROW_ADDR(GFX_ART_ROW), sec + 256, 256); /* 64 colors */
    if (ok) {
        ok = gfx_slot(GFX_ART, GFX_ART_ROW, px + (pw - a->w) / 2, py, a->w, a->w, a->h, false);
        *w = a->w, *h = a->h;
        snprintf(msg, n, "%s %dx%d (%lld ms)", path, a->w, a->h, (esp_timer_get_time() - t0) / 1000);
    }
    if (opened) f_close(&s_f);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    return ok;
}

/* ---------------------------------------------------------------- web page */

bool rominfo_file_read(const char *path, bool (*out)(void *ctx, const uint8_t *d, size_t len), void *ctx, char *msg,
                       size_t n)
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
    char vol[3] = "";
    bool opened = mount(path, vol) && f_open(&s_f, path, FA_READ) == FR_OK;
    bool ok = opened;
    if (!ok) snprintf(msg, n, "no %s", path);
    uint32_t total = 0;
    while (ok) {
        UINT got = 0;
        ok = f_read(&s_f, chunk, CHUNK, &got) == FR_OK;
        if (!ok) snprintf(msg, n, "%s: read error", path);
        if (!ok || !got) break;
        ok = out(ctx, chunk, got);
        if (!ok) snprintf(msg, n, "the download was cut off");
        total += got;
    }
    if (opened) f_close(&s_f);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    if (ok) snprintf(msg, n, "sent %s (%lu bytes)", path, (unsigned long)total);
    return ok;
}

bool rominfo_file_write(const char *path, const uint8_t *data, size_t len, bool staged_art, char *msg, size_t n)
{
    msg[0] = 0;
    /* only <...>/INFO/<name> or N:/THEMES/<theme>/<name>, no ".." */
    const char *sl = strrchr(path, '/');
    bool info = sl && sl - path >= 7 && !strncasecmp(sl - 5, "/INFO", 5);
    bool theme = sl && !strncasecmp(path + 1, ":/THEMES/", 9) && sl > path + 10 && !memchr(path + 10, '/', sl - path - 10);
    if (!sl || (!info && !theme) || !sl[1] || strstr(path, "..") || path[1] != ':') {
        snprintf(msg, n, "writes go only into an INFO folder or N:/THEMES/<theme>");
        return false;
    }
    char dir[260], tmp[300];
    snprintf(dir, sizeof dir, "%.*s", (int)(sl - path), path);
    snprintf(tmp, sizeof tmp, "%s/WRITE.TMP", dir);
    if (!card_begin_for(OPS_WEB_WRITE, msg, n)) return false;
    if (shell_version() < 4) {
        snprintf(msg, n, "the running core's shell cannot write the card (v%d)", shell_version());
        card_end();
        return false;
    }
    card_write_enable(true);
    char vol[3] = "";
    FRESULT r = mount(path, vol) ? FR_OK : FR_NOT_READY;
    if (r == FR_OK && theme) { /* N:/THEMES first */
        char top[12];
        snprintf(top, sizeof top, "%.9s", path);
        r = f_mkdir(top);
        if (r == FR_EXIST) r = FR_OK;
    }
    if (r == FR_OK) {
        r = f_mkdir(dir);
        if (r == FR_EXIST) r = FR_OK;
    }
    const char *ext = strrchr(sl, '.');
    if ((theme && ext && !strcasecmp(ext, ".TLB")) || !strcasecmp(path,"0:/ROMS/INFO/DOS.TSV") || !strcasecmp(path,"0:/ROMS/INFO/APPS.TSV")) {
        /* Keep the previous picture until the replacement is complete. */
        if (r == FR_OK) r = savefile_replace(path, data, (UINT)len);
    } else {
        UINT wr = 0;
        if (r == FR_OK) r = f_open(&s_f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
        if (r == FR_OK) {
            r = f_write(&s_f, data, len, &wr);
            FRESULT rc = f_close(&s_f);
            if (r == FR_OK) r = rc;
            if (r == FR_OK && wr != len) r = FR_DENIED;
        }
        if (r == FR_OK) {
            r = f_unlink(path);
            if (r == FR_NO_FILE) r = FR_OK;
        }
        if (r == FR_OK) r = f_rename(tmp, path);
    }
    card_write_enable(false);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    if (r == FR_OK) {
        /* Bulk artwork is followed by an INDEX.TXT checkpoint. Avoid a
         * full TV library rescan between its ART and THM uploads. */
        bool staged = staged_art && info && !theme && ext &&
                      (!strcasecmp(ext, ".ART") || !strcasecmp(ext, ".THM"));
        if (!staged) s_gen++;
        if (theme) s_theme_gen++;
        snprintf(msg, n, "wrote %s (%u bytes)", path, (unsigned)len);
    } else
        snprintf(msg, n, "%s: %s", path, card_fr_str(r));
    return r == FR_OK;
}

static bool rom_path_ok(const char *path, char *dir, size_t dn);

bool rominfo_file_delete(const char *path, char *msg, size_t n)
{
    msg[0] = 0;
    /* a file where the web page may write: <...>/INFO/<name>, N:/THEMES/<theme>/<name>
     * or N:/ROMS/<folder>/<name>; no "..", never a folder */
    const char *sl = strrchr(path, '/');
    char dir[64];
    bool info = sl && sl - path >= 7 && !strncasecmp(sl - 5, "/INFO", 5);
    bool theme = sl && !strncasecmp(path + 1, ":/THEMES/", 9) && sl > path + 10 && !memchr(path + 10, '/', sl - path - 10);
    bool rom = rom_path_ok(path, dir, sizeof dir);
    if (!sl || (!info && !theme && !rom) || !sl[1] || strstr(path, "..") || path[1] != ':') {
        snprintf(msg, n, "deletes only files in an INFO folder, N:/THEMES/<theme> or N:/ROMS/<folder>");
        return false;
    }
    if (!card_begin(msg, n)) return false;
    if (shell_version() < 4) {
        snprintf(msg, n, "the running core's shell cannot write the card (v%d)", shell_version());
        card_end();
        return false;
    }
    char vol[3] = "";
    FRESULT r = mount(path, vol) ? FR_OK : FR_NOT_READY;
    static FILINFO fi;
    if (r == FR_OK) r = f_stat(path, &fi);
    if (r == FR_OK && (fi.fattrib & AM_DIR)) r = FR_DENIED; /* files only */
    if (r == FR_OK) {
        card_write_enable(true);
        r = f_unlink(path);
        card_write_enable(false);
    }
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    if (r == FR_OK) {
        s_gen++;
        if (theme) s_theme_gen++;
        if (rom) rominfo_folders_drop();
        snprintf(msg, n, "deleted %s", path);
    } else
        snprintf(msg, n, "%s: %s", path, r == FR_DENIED && (fi.fattrib & AM_DIR) ? "a folder (files only)" : card_fr_str(r));
    return r == FR_OK;
}

/* N:/ROMS/<DIR>/<NAME>: DIR one level, no "..", names without '/' */
static bool rom_path_ok(const char *path, char *dir, size_t dn)
{
    if (strlen(path) < 11 || (path[0] != '0' && path[0] != '1') || strncasecmp(path + 1, ":/ROMS/", 7) ||
        strstr(path, ".."))
        return false;
    const char *d = path + 8, *sl = strchr(d, '/');
    if (!sl || sl == d || sl - d > 8 || !sl[1] || strchr(sl + 1, '/')) return false;
    snprintf(dir, dn, "%.*s", (int)(sl - path), path);
    return true;
}

bool rominfo_rom_upload(const char *path, size_t len, int (*recv)(void *ctx, uint8_t *buf, size_t n), void *ctx,
                        char *msg, size_t n)
{
    rominfo_folders_drop();
    enum { CHUNK = 16384 };
    static uint8_t *chunk;
    char dir[64], roms[16], tmp[96];
    msg[0] = 0;
    if (!rom_path_ok(path, dir, sizeof dir)) {
        snprintf(msg, n, "ROM uploads go into a folder under ROMS (N:/ROMS/<folder>/<file>)");
        return false;
    }
    if (!chunk) chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!chunk) {
        snprintf(msg, n, "no memory");
        return false;
    }
    snprintf(roms, sizeof roms, "%.7s", path);   /* N:/ROMS */
    snprintf(tmp, sizeof tmp, "%s/UPLOAD.TMP", dir);
    if (!card_begin(msg, n)) return false;
    if (shell_version() < 4) {
        snprintf(msg, n, "the running core's shell cannot write the card (v%d)", shell_version());
        card_end();
        return false;
    }
    card_write_enable(true);
    char vol[3] = "";
    FILINFO fi;
    bool opened = false;
    FRESULT r = mount(path, vol) ? FR_OK : FR_NOT_READY;
    if (r == FR_OK && (r = f_mkdir(roms)) == FR_EXIST) r = FR_OK;
    if (r == FR_OK && (r = f_mkdir(dir)) == FR_EXIST) r = FR_OK;
    if (r == FR_OK && f_stat(path, &fi) == FR_OK) r = FR_EXIST;
    if (r == FR_OK && (r = f_open(&s_f, tmp, FA_CREATE_ALWAYS | FA_WRITE)) == FR_OK) opened = true;
    size_t done = 0;
    bool net_err = false;
    while (r == FR_OK && done < len) {
        int got = recv(ctx, chunk, len - done < CHUNK ? len - done : CHUNK);
        if (got <= 0) {
            net_err = true;
            break;
        }
        UINT wr = 0;
        r = f_write(&s_f, chunk, got, &wr);
        if (r == FR_OK && wr != (UINT)got) r = FR_DENIED;
        done += got;
    }
    if (opened) {
        FRESULT rc = f_close(&s_f);
        if (r == FR_OK) r = rc;
        if (r == FR_OK && !net_err) r = f_rename(tmp, path);
        else f_unlink(tmp);
    }
    card_write_enable(false);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    if (r == FR_OK && !net_err) {
        s_gen++;
        snprintf(msg, n, "uploaded %s (%u bytes)", path, (unsigned)len);
        return true;
    }
    if (net_err) snprintf(msg, n, "%s: the upload broke off after %u of %u bytes", path, (unsigned)done, (unsigned)len);
    else if (r == FR_EXIST) snprintf(msg, n, "%s is already on the card", path);
    else snprintf(msg, n, "%s: %s", path, card_fr_str(r));
    return false;
}

bool rominfo_crc(const char *path, uint32_t *size, uint32_t *crc, uint32_t *crc_nohdr, char *msg, size_t n)
{
    static uint8_t *chunk;
    enum { CHUNK = 8192 };
    msg[0] = 0;
    if (!chunk) chunk = heap_caps_malloc(CHUNK, MALLOC_CAP_SPIRAM);
    if (!chunk) {
        snprintf(msg, n, "no memory");
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    if (!card_begin_for(OPS_CRC, msg, n)) return false;
    char vol[3] = "";
    bool opened = mount(path, vol) && f_open(&s_f, path, FA_READ) == FR_OK;
    bool ok = opened, first = true, hdr = false;
    if (!ok) snprintf(msg, n, "no %s", path);
    uint32_t c = 0, c2 = 0, total = 0;
    while (ok) {
        UINT got = 0;
        ok = f_read(&s_f, chunk, CHUNK, &got) == FR_OK;
        if (!ok) snprintf(msg, n, "%s: read error", path);
        if (!ok || !got) break;
        c = esp_rom_crc32_le(c, chunk, got);
        if (first) {
            hdr = got >= 16 && !memcmp(chunk, "NES\x1A", 4);
            c2 = hdr ? esp_rom_crc32_le(0, chunk + 16, got - 16) : c;
            first = false;
        } else if (hdr)
            c2 = esp_rom_crc32_le(c2, chunk, got);
        total += got;
    }
    if (opened) f_close(&s_f);
    if (vol[0]) f_mount(NULL, vol, 0);
    card_end();
    *size = total, *crc = c, *crc_nohdr = hdr ? c2 : c;
    if (ok) snprintf(msg, n, "%s: %lu bytes, crc %08lX (%lld ms)", path, (unsigned long)total, (unsigned long)c,
                     (esp_timer_get_time() - t0) / 1000);
    return ok;
}

/* ---------------------------------------------------------------- ROM folders */
static char *s_fold;      /* "dir\n" per folder; kept until refresh, a ROM upload or other file types */
static size_t s_fold_len;
static int s_nfold;
static uint32_t s_fold_key; /* CRC of every stored core's file types when it was made */
static bool s_fold_ok;
static uint32_t s_fold_sys; /* sysrom_gen() when it was made: the hidden system-ROM folders */
enum { TYPES_LEN = (CORE_ID_MAX + 1) * (CORE_TYPES_MAX + 1) };
static char *s_types; /* every stored core's file types, comma separated (PSRAM) */

/* every stored core's file types into s_types */
static void types_load(void)
{
    s_types[0] = 0;
    core_meta_t m;
    for (int id = 0; id <= CORE_ID_MAX; id++)
        if (storage_meta_get(id, &m) && m.types[0]) {
            size_t o = strlen(s_types);
            snprintf(s_types + o, TYPES_LEN - o, "%s%s", o ? "," : "", m.types);
        }
}

static bool claimed(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1]) return false;
    size_t el = strlen(dot + 1);
    for (const char *s = s_types; *s;) {
        size_t l = strcspn(s, ",");
        if (l == el && !strncasecmp(s, dot + 1, l)) return true;
        s += l + (s[l] == ',');
    }
    return false;
}

static void fold_walk(char *path, size_t cap, int depth)
{
    FF_DIR d;
    FILINFO fi;
    if (f_opendir(&d, path) != FR_OK) return;
    vTaskDelay(1); /* a long walk: let the idle task run (task watchdog) */
    size_t pl = strlen(path);
    bool has = false;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fname[0] == '.' || (fi.fattrib & (AM_SYS | AM_HID))) continue;
        if (!(fi.fattrib & AM_DIR)) {
            has |= claimed(fi.fname);
            continue;
        }
        if (depth >= 4 || !strcasecmp(fi.fname, "STATES") || !strcasecmp(fi.fname, "INFO")) continue;
        if (pl + strlen(fi.fname) + 2 >= cap) continue;
        snprintf(path + pl, cap - pl, "%s%s", path[pl - 1] == '/' ? "" : "/", fi.fname);
        if (!sysrom_hidden_dir(path)) fold_walk(path, cap, depth + 1); /* a core's system ROMs are not games */
        path[pl] = 0;
    }
    f_closedir(&d);
    if (!has) return;
    size_t need = strlen(path) + 2;
    if (s_fold_len + need > 32768) return;
    snprintf(s_fold + s_fold_len, need, "%s\n", path);
    s_fold_len += need - 1;
    s_nfold++;
}

void rominfo_folders_drop(void) { s_fold_ok = false; }

int rominfo_folders(const char **out, bool refresh, char *msg, size_t n)
{
    msg[0] = 0;
    if (!s_types) s_types = heap_caps_malloc(TYPES_LEN, MALLOC_CAP_SPIRAM);
    if (!s_fold) s_fold = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM);
    if (!s_types || !s_fold) {
        snprintf(msg, n, "no memory");
        return -1;
    }
    types_load();
    uint32_t key = esp_rom_crc32_le(0, (const uint8_t *)s_types, strlen(s_types));
    if (s_fold_ok && !refresh && key == s_fold_key && s_fold_sys == sysrom_gen()) {
        *out = s_fold;
        return s_nfold;
    }
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return -1;
    s_fold_len = 0, s_nfold = 0, s_fold[0] = 0;
    static char path[260];
    int vols = 0;
    for (int v = 0; v < 2; v++) {
        char vol[3] = {(char)('0' + v), ':', 0};
        if (f_mount(&s_fs, vol, 1) != FR_OK) continue;
        vols++;
        snprintf(path, sizeof path, "%s/", vol);
        fold_walk(path, sizeof path, 1);
        f_mount(NULL, vol, 0);
    }
    card_end();
    if (!vols) {
        snprintf(msg, n, "card not readable");
        return -1;
    }
    s_fold_ok = true, s_fold_key = key, s_fold_sys = sysrom_gen();
    *out = s_fold;
    snprintf(msg, n, "%d ROM folders (%lld ms)", s_nfold, (esp_timer_get_time() - t0) / 1000);
    printf("rominfo: %s\n", msg);
    return s_nfold;
}

/* ---------------------------------------------------------------- library */
/* docs/LIBRARY.md: N:/ROMS on both partitions, every folder to
 * LIB_DEPTH_MAX, files a stored core opens (s_types), the lib_skip rules
 * and system-ROM folders left out. Inside one card session. */
#define LIB_RI_MAX 2000
static rom_info_t *s_lib_ri; /* one folder's INDEX.TXT */
static library_t *s_lib;

/* A card read error stops the walk: a partial list is never kept as the library. */
static FRESULT s_lib_err;
static char s_lib_err_at[LIB_DIR_LEN];
static bool lib_fail(FRESULT r, const char *path)
{
    if (r == FR_OK) return false;
    if (s_lib_err == FR_OK) s_lib_err = r, snprintf(s_lib_err_at, sizeof s_lib_err_at, "%s", path);
    return true;
}

/* depth: 0 for N:/ROMS itself, LIB_DEPTH_MAX for its deepest folders */
static void lib_walk(char *path, size_t cap, int depth)
{
    FF_DIR d;
    FILINFO fi;
    FRESULT r;
    vTaskDelay(1); /* a long walk: let the idle task run (task watchdog) */
    /* the folder's INDEX.TXT first, so its games get their names */
    int nri = 0;
    {
        char ip[LIB_DIR_LEN + 20];
        snprintf(ip, sizeof ip, "%s/INFO/INDEX.TXT", path);
        UINT got = 0;
        r = f_open(&s_f, ip, FA_READ);
        if (r == FR_OK) {
            r = f_read(&s_f, s_index_buf, INDEX_MAX, &got);
            f_close(&s_f);
            if (lib_fail(r, ip)) return;
            s_index_buf[got] = 0;
            nri = parse_index(s_index_buf, s_lib_ri, LIB_RI_MAX);
        } else if (r != FR_NO_FILE && r != FR_NO_PATH && lib_fail(r, ip)) return;
    }
    if (lib_fail(f_opendir(&d, path), path)) return;
    int di = -1;
    size_t pl = strlen(path);
    while ((r = f_readdir(&d, &fi)) == FR_OK && fi.fname[0]) {
        bool dir = fi.fattrib & AM_DIR;
        if (lib_skip(fi.fname, dir, fi.fattrib & (AM_SYS | AM_HID))) continue;
        if (dir) continue; /* folders after the files: the walk reuses path */
        if (!claimed(fi.fname)) continue;
        if (di < 0 && (di = lib_add_dir(s_lib, path)) < 0) break;
        const rom_info_t *ri = NULL;
        for (int k = 0; k < nri && !ri; k++)
            if (!strcasecmp(s_lib_ri[k].file, fi.fname)) ri = &s_lib_ri[k];
        lib_add_game(s_lib, di, fi.fname, ri);
    }
    f_closedir(&d);
    if (lib_fail(r, path) || lib_fail(f_opendir(&d, path), path)) return;
    while ((r = f_readdir(&d, &fi)) == FR_OK && fi.fname[0] && s_lib_err == FR_OK) {
        if (!(fi.fattrib & AM_DIR) || lib_skip(fi.fname, true, fi.fattrib & (AM_SYS | AM_HID))) continue;
        if (depth >= LIB_DEPTH_MAX || pl + strlen(fi.fname) + 2 >= cap || pl + strlen(fi.fname) + 2 >= LIB_DIR_LEN) {
            s_lib->full = true; /* too deep, or the path too long: left out, and said so */
            continue;
        }
        snprintf(path + pl, cap - pl, "/%s", fi.fname);
        if (!sysrom_hidden_dir(path)) lib_walk(path, cap, depth + 1);
        path[pl] = 0;
    }
    f_closedir(&d);
    lib_fail(r, path);
}

int rominfo_library_build(library_t *l, char *msg, size_t n)
{
    msg[0] = 0;
    if (!s_types) s_types = heap_caps_malloc(TYPES_LEN, MALLOC_CAP_SPIRAM);
    if (!s_index_buf) s_index_buf = heap_caps_malloc(INDEX_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!s_lib_ri) s_lib_ri = heap_caps_malloc(LIB_RI_MAX * sizeof *s_lib_ri, MALLOC_CAP_SPIRAM);
    if (!s_types || !s_index_buf || !s_lib_ri || !lib_alloc(l)) {
        snprintf(msg, n, "no memory");
        return -1;
    }
    types_load();
    lib_clear(l);
    s_lib = l;
    s_lib_err = FR_OK;
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return -1;
    static char path[LIB_DIR_LEN + 16];
    int vols = 0, roms = 0;
    for (int v = 0; v < 2; v++) {
        char vol[3] = {(char)('0' + v), ':', 0};
        /* no partition there (or not FAT) is normal for the second one; a
         * read error is not, and fails the library like one inside the walk */
        FRESULT r = f_mount(&s_fs, vol, 1);
        if (r == FR_NO_FILESYSTEM) continue;
        if (lib_fail(r, vol)) {
            f_mount(NULL, vol, 0);
            break;
        }
        vols++;
        FILINFO fi;
        snprintf(path, sizeof path, "%s/ROMS", vol);
        r = f_stat(path, &fi);
        if (r == FR_OK && (fi.fattrib & AM_DIR)) {
            roms++;
            lib_walk(path, sizeof path, 0);
        } else if (r != FR_OK && r != FR_NO_FILE && r != FR_NO_PATH)
            lib_fail(r, path);
        f_mount(NULL, vol, 0);
        if (s_lib_err != FR_OK) break;
    }
    card_end();
    if (s_lib_err != FR_OK) {
        snprintf(msg, n, "card read error %d in %.80s", (int)s_lib_err, s_lib_err_at);
        printf("rominfo: library: %s\n", msg);
        lib_clear(l);
        return -1;
    }
    if (!vols) {
        snprintf(msg, n, "card not readable (no FAT partition)");
        lib_clear(l);
        return -1;
    }
    snprintf(msg, n, "%d games in %d folders%s%s (%lld ms)", l->n, l->ndirs, roms ? "" : ", no ROMS folder",
             l->full ? ", some left out (limits)" : "", (esp_timer_get_time() - t0) / 1000);
    printf("rominfo: library: %s\n", msg);
    return l->n;
}
#include "dos.inc"
