#include "bg.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cardfs.h"
#include "esp_timer.h"
#include "gfx.h"
#include "ff.h"
#include "ops.h"
#include "sd.h"
#include "shell.h"

#define BG_W 1024
#define BG_H 600
#define BG_ROWS GFX_BG_ROWS      /* SDRAM rows per slot (gfx.h) */
#define BG_ROW0 GFX_BG_ROW0
#define BG_SECTORS ((1024 + BG_W * BG_H) / 512) /* palette + pixels, after the header */
#define BG_REGS 0x200080
#define BG_SDRAM GFX_RAW
#define RUNS_MAX 32

typedef struct {
    char path[96];
    uint32_t gen;  /* ops_generation() it was loaded (or found missing) under */
    bool ok;       /* loaded whole */
    bool missing;  /* no usable file */
    uint32_t used; /* for replacing the least recently used */
} slot_t;

static slot_t s_slot[BG_SLOTS];
static uint32_t s_use;

/* the load in progress: the file's sectors after the header, as card runs */
static struct {
    bool on;
    int slot;
    char path[96];
    uint32_t gen;
    uint32_t lba[RUNS_MAX], cnt[RUNS_MAX];
    int nruns;
    uint32_t done; /* sectors streamed */
    int steps;
    int64_t t0, busy_us;
} s_job;
static char s_last[160];

/* <BG_DIR>/<entry><suffix>.TLB */
static void entry_path(const char *sys, const char *suffix, char *out, size_t n)
{
    char name[48];
    snprintf(name, sizeof name, "%s", sys);
    for (char *c = name; *c; c++)
        if (strchr("/\\:*?\"<>|", *c) || (unsigned char)*c < 0x20) *c = '_';
    snprintf(out, n, BG_DIR "/%s%s.TLB", name, suffix);
}
void bg_path(const char *sys, char *out, size_t n) { entry_path(sys, "", out, n); }

static bool current(const slot_t *s) { return s->path[0] && s->gen == ops_generation(); }

int bg_slot(const char *path)
{
    for (int i = 0; i < BG_SLOTS; i++)
        if (s_slot[i].ok && current(&s_slot[i]) && !strcasecmp(s_slot[i].path, path)) {
            s_slot[i].used = ++s_use;
            return i;
        }
    return -1;
}

/* files found missing or unusable: kept apart from the slots (they hold no
 * picture), until Refresh library; an FPGA reload does not change the card */
#define MISS_N 24
static char s_miss[MISS_N][96];
static int s_miss_next;

bool bg_missing(const char *path)
{
    for (int i = 0; i < MISS_N; i++)
        if (s_miss[i][0] && !strcasecmp(s_miss[i], path)) return true;
    return false;
}

static void ent_forget(void);
void bg_forget(void)
{
    memset(s_slot, 0, sizeof s_slot);
    memset(s_miss, 0, sizeof s_miss);
    s_job.on = false;
    ent_forget();
}

bool bg_loading(const char *path) { return s_job.on && s_job.gen == ops_generation() && !strcasecmp(s_job.path, path); }

/* a slot for path: a stale or empty one, else the least recently used (never keep) */
static int slot_for(const char *path, int keep)
{
    int best = -1;
    for (int i = 0; i < BG_SLOTS; i++) {
        if (i == keep) continue;
        if (!current(&s_slot[i]) || !strcasecmp(s_slot[i].path, path)) return i;
        if (best < 0 || s_slot[i].used < s_slot[best].used) best = i;
    }
    return best;
}

static void mark_missing(const char *path, int keep)
{
    (void)keep;
    if (bg_missing(path)) return;
    snprintf(s_miss[s_miss_next], sizeof s_miss[0], "%s", path);
    s_miss_next = (s_miss_next + 1) % MISS_N;
}

/* open the file, check it, and note its sector runs (in a card session) */
static int job_start(const char *path, int keep, char *msg, size_t n)
{
    static FATFS fs;
    static FIL f;
    static DWORD clmt[2 * RUNS_MAX + 2];
    static uint8_t hdr[512];
    char vol[3] = {path[0], ':', 0};
    if (f_mount(&fs, vol, 1) != FR_OK) {
        snprintf(msg, n, "card not readable");
        return BG_ERROR;
    }
    int r = BG_MISSING;
    UINT got = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        snprintf(msg, n, "no %s", path);
    } else {
        if (f_read(&f, hdr, 512, &got) != FR_OK || got != 512 || memcmp(hdr, "TLBG", 4) || hdr[4] != 1 ||
            (hdr[6] | hdr[7] << 8) != BG_W || (hdr[8] | hdr[9] << 8) != BG_H || f_size(&f) < 512 + BG_SECTORS * 512u) {
            snprintf(msg, n, "%s: not a 1024x600 background (version 1)", path);
        } else {
            f.cltbl = clmt;
            clmt[0] = sizeof clmt / sizeof clmt[0];
            if (f_lseek(&f, CREATE_LINKMAP) != FR_OK) {
                snprintf(msg, n, "%s: too fragmented (copy it again)", path);
            } else { /* the sectors after the header, as (lba, count) runs */
                static uint32_t lba[RUNS_MAX], cnt[RUNS_MAX];
                uint32_t pos = 0, first = 1, left = BG_SECTORS;
                int k = 0;
                for (int i = 1; left && clmt[i] && k < RUNS_MAX; i += 2) {
                    uint32_t len = clmt[i] * fs.csize, l0 = fs.database + (clmt[i + 1] - 2) * fs.csize;
                    if (first < pos + len) {
                        uint32_t skip = first - pos, c = len - skip < left ? len - skip : left;
                        lba[k] = l0 + skip, cnt[k] = c, k++;
                        first += c, left -= c;
                    }
                    pos += len;
                }
                if (left) snprintf(msg, n, "%s: too fragmented (copy it again)", path);
                else {
                    int slot = slot_for(path, keep);
                    s_job = (typeof(s_job)){.on = true, .slot = slot, .gen = ops_generation(), .nruns = k,
                                            .t0 = esp_timer_get_time()};
                    memcpy(s_job.lba, lba, sizeof lba);
                    memcpy(s_job.cnt, cnt, sizeof cnt);
                    snprintf(s_job.path, sizeof s_job.path, "%s", path);
                    r = BG_MORE;
                }
            }
        }
        f_close(&f);
    }
    f_mount(NULL, vol, 0);
    return r;
}

int bg_step(const char *path, int sectors, int keep, char *msg, size_t n)
{
    msg[0] = 0;
    if (bg_slot(path) >= 0) return BG_DONE;
    if (bg_missing(path)) return BG_MISSING;
    if (s_job.on && (s_job.gen != ops_generation() || strcasecmp(s_job.path, path) || s_job.slot == keep))
        s_job.on = false; /* abandoned: another picture is wanted (or the FPGA was reloaded) */
    int64_t t0 = esp_timer_get_time();
    if (!card_begin(msg, n)) return BG_ERROR;
    int r = BG_MORE;
    if (!s_job.on) {
        r = job_start(path, keep, msg, n);
        if (r == BG_MISSING) mark_missing(path, keep);
    }
    if (r == BG_MORE && s_job.slot >= 0) {
        slot_t *s = &s_slot[s_job.slot];
        if (s->ok || s->missing || strcasecmp(s->path, path)) { /* the slot is being rewritten */
            *s = (slot_t){.gen = ops_generation()};
            snprintf(s->path, sizeof s->path, "%s", path);
        }
        uint32_t base = BG_SDRAM + (uint32_t)(BG_ROW0 + s_job.slot * BG_ROWS) * 1024;
        int budget = sectors;
        uint32_t at = 0; /* sector index of run i's start */
        bool ok = true;
        for (int i = 0; ok && i < s_job.nruns && budget > 0; i++) {
            if (s_job.done < at + s_job.cnt[i]) {
                uint32_t skip = s_job.done - at, k = s_job.cnt[i] - skip;
                if (k > (uint32_t)budget) k = budget;
                ok = sd_stream(s_job.lba[i] + skip, k, base + s_job.done * 512);
                if (ok) s_job.done += k, budget -= (int)k;
            }
            at += s_job.cnt[i];
        }
        s_job.steps++;
        if (!ok) {
            s_job.on = false;
            snprintf(msg, n, "%s: card read failed", path);
            r = BG_ERROR;
        } else if (s_job.done >= BG_SECTORS) {
            s->ok = true, s->used = ++s_use;
            s_job.on = false;
            r = BG_DONE;
        }
    } else if (r == BG_MORE) {
        s_job.on = false;
        snprintf(msg, n, "no slot free");
        r = BG_ERROR;
    }
    card_end();
    s_job.busy_us += esp_timer_get_time() - t0;
    if (r == BG_DONE) {
        snprintf(s_last, sizeof s_last, "%s: %d sectors in %d steps, %lld ms card time, %lld ms in all", path, BG_SECTORS,
                 s_job.steps, s_job.busy_us / 1000, (esp_timer_get_time() - s_job.t0) / 1000);
        snprintf(msg, n, "%s", s_last);
    }
    return r;
}

bool bg_show(int slot, int dim)
{
    uint32_t row = slot >= 0 ? BG_ROW0 + (uint32_t)slot * BG_ROWS : 0;
    uint8_t r[3] = {row & 0xFF, (row >> 8) & 0x1F, (uint8_t)((slot >= 0 ? 1 : slot == BG_LOADING ? 8 : 0) | (dim & 3) << 1)};
    return shell_stream_to_core(BG_REGS, r, 3);
}

void bg_status(char *out, size_t n)
{
    int o = snprintf(out, n, "backgrounds (FPGA configuration %lu):\n", (unsigned long)ops_generation());
    for (int i = 0; i < BG_SLOTS && o < (int)n; i++)
        if (s_slot[i].path[0])
            o += snprintf(out + o, n - o, "  slot %d: %s %s%s\n", i, s_slot[i].path,
                          s_slot[i].ok ? "loaded" : s_slot[i].missing ? "missing" : "partial",
                          current(&s_slot[i]) ? "" : " (stale)");
    for (int i = 0; i < MISS_N && o < (int)n; i++)
        if (s_miss[i][0]) o += snprintf(out + o, n - o, "  missing: %s\n", s_miss[i]);
    if (s_job.on && o < (int)n) o += snprintf(out + o, n - o, "  loading %s: %lu/%d sectors\n", s_job.path, (unsigned long)s_job.done, BG_SECTORS);
    if (s_last[0] && o < (int)n) snprintf(out + o, n - o, "  last: %s\n", s_last);
}

/* ---- each entry's logo and title (small: one card session for both) ---- */
typedef struct {
    char name[48];
    uint32_t gen;  /* ops_generation() they were loaded (or found missing) under */
    uint32_t used;
    bg_img_t logo, title;
} ent_t;
static ent_t s_ent[GFX_ENT_N];

static void ent_forget(void) { memset(s_ent, 0, sizeof s_ent); }

int bg_ent(const char *name)
{
    for (int i = 0; i < GFX_ENT_N; i++)
        if (s_ent[i].name[0] && s_ent[i].gen == ops_generation() && !strcasecmp(s_ent[i].name, name)) {
            s_ent[i].used = ++s_use;
            return i;
        }
    return -1;
}
const bg_img_t *bg_logo(int e) { return e >= 0 && e < GFX_ENT_N ? &s_ent[e].logo : NULL; }
const bg_img_t *bg_title(int e) { return e >= 0 && e < GFX_ENT_N ? &s_ent[e].title : NULL; }

/* file sectors first.. first + count - 1 (by its cluster map) to stream address addr on */
static bool runs_stream(const FATFS *fs, const DWORD *clmt, uint32_t first, uint32_t count, uint32_t addr)
{
    uint32_t pos = 0;
    for (int i = 1; count && clmt[i]; i += 2) {
        uint32_t len = clmt[i] * fs->csize, lba = fs->database + (clmt[i + 1] - 2) * fs->csize;
        if (first < pos + len) {
            uint32_t skip = first - pos, k = len - skip < count ? len - skip : count;
            if (!sd_stream(lba + skip, k, addr)) return false;
            first += k, count -= k, addr += k * 512;
        }
        pos += len;
    }
    return count == 0;
}

/* One picture (a .TLB of any size up to maxw x maxh) into the SDRAM at row,
 * inside a card session: the palette raw, the lines through the image
 * window. Its region has 'rows' rows: the palette, the lines, and the lines
 * the last sector reaches (its lines, rounded up to whole sectors). False
 * with *msg when missing or unusable. */
static bool img_load(const char *path, int row, int rows, int maxw, int maxh, bg_img_t *im, char *msg, size_t n)
{
    static FATFS fs;
    static FIL f;
    static DWORD clmt[2 * RUNS_MAX + 2];
    static uint8_t hdr[512];
    char vol[3] = {path[0], ':', 0};
    memset(im, 0, sizeof *im);
    if (f_mount(&fs, vol, 1) != FR_OK) {
        snprintf(msg, n, "card not readable");
        return false;
    }
    bool ok = false;
    UINT got = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) snprintf(msg, n, "no %s", path);
    else {
        int w = 0, h = 0;
        if (f_read(&f, hdr, 512, &got) != FR_OK || got != 512 || memcmp(hdr, "TLBG", 4) || hdr[4] != 1 ||
            (w = hdr[6] | hdr[7] << 8) < 1 || w > maxw || (h = hdr[8] | hdr[9] << 8) < 1 || h > maxh ||
            1 + ((w * h + 511) / 512 * 512 + w - 1) / w > rows || f_size(&f) < 1536 + (FSIZE_t)w * h)
            snprintf(msg, n, "%s: not a picture of at most %dx%d (version 1)", path, maxw, maxh);
        else {
            f.cltbl = clmt;
            clmt[0] = sizeof clmt / sizeof clmt[0];
            if (f_lseek(&f, CREATE_LINKMAP) != FR_OK) snprintf(msg, n, "%s: too fragmented (copy it again)", path);
            else { /* file sectors 1-2: the palette, raw; from 3: the lines, through the window */
                uint32_t pix = ((uint32_t)w * h + 511) / 512;
                ok = runs_stream(&fs, clmt, 1, 2, GFX_ROW_ADDR(row)) && gfx_window(row, w) &&
                     runs_stream(&fs, clmt, 3, pix, GFX_WIN);
                if (ok) im->row = row, im->w = w, im->h = h, im->ok = true;
                else snprintf(msg, n, "%s: card read failed", path);
            }
        }
        f_close(&f);
    }
    f_mount(NULL, vol, 0);
    return ok;
}

int bg_ent_load(const char *name, int keep, char *msg, size_t n)
{
    msg[0] = 0;
    int e = bg_ent(name);
    if (e >= 0) return e;
    for (int i = 0; i < GFX_ENT_N; i++) { /* a stale or empty one, else the least recently used (never keep) */
        if (i == keep) continue;
        if (!s_ent[i].name[0] || s_ent[i].gen != ops_generation()) {
            e = i;
            break;
        }
        if (e < 0 || s_ent[i].used < s_ent[e].used) e = i;
    }
    if (e < 0) return -1;
    if (!card_begin(msg, n)) return -1;
    ent_t *t = &s_ent[e];
    memset(t, 0, sizeof *t);
    int row = GFX_ENT_ROW0 + e * GFX_ENT_ROWS;
    char p[96], m1[120] = "", m2[120] = "";
    entry_path(name, " logo", p, sizeof p);
    img_load(p, row, GFX_LOGO_ROWS, 192, 140, &t->logo, m1, sizeof m1);
    entry_path(name, " title", p, sizeof p);
    img_load(p, row + GFX_LOGO_ROWS, GFX_TITLE_ROWS, 784, 48, &t->title, m2, sizeof m2);
    card_end();
    snprintf(t->name, sizeof t->name, "%s", name);
    t->gen = ops_generation(), t->used = ++s_use;
    snprintf(msg, n, "%s: logo %s, title %s", name, t->logo.ok ? "loaded" : m1, t->title.ok ? "loaded" : m2);
    return e;
}
