#include "storage.h"
#include "arcade.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "miniz.h" /* ROM tinfl */
#include "sysrom.h"
#include "sysmain.h"

#ifndef STORAGE_BASE
#define STORAGE_BASE "/cores" /* the host test (tools/storage_test.c) uses a folder of its own */
#endif
#define BASE STORAGE_BASE
#define LABEL "cores"
#define UPLOAD_TMP BASE "/upload.tmp"

static void core_path(int id, char *buf, size_t n) { snprintf(buf, n, BASE "/%02d.tlc", id); }
static void meta_path(int id, char *buf, size_t n) { snprintf(buf, n, BASE "/%02d.meta", id); }
static void desc_path(int id, char *buf, size_t n) { snprintf(buf, n, BASE "/%02d.desc", id); }
static void sys_path(int id, char *buf, size_t n) { snprintf(buf, n, BASE "/%02d.sys", id); }
static void sets_path(int id, char *buf, size_t n) { snprintf(buf, n, BASE "/%02d.sets", id); }
static uint32_t s_sets_gen;
static void desc_clear(int id)
{
    char p[32];
    desc_path(id, p, sizeof p);
    unlink(p);
    sys_path(id, p, sizeof p);
    if (unlink(p) == 0) sysrom_hidden_drop();
    sets_path(id, p, sizeof p);
    if (unlink(p) == 0) s_sets_gen++;
}

/* The .meta files: LittleFS refuses to rename or delete a file another task
 * has open (EBUSY), and the menu reads every core's while the web writes them. */
static SemaphoreHandle_t s_meta_mx;
static void meta_lock(void) { if (s_meta_mx) xSemaphoreTake(s_meta_mx, portMAX_DELAY); }
static void meta_unlock(void) { if (s_meta_mx) xSemaphoreGive(s_meta_mx); }

static volatile uint32_t s_gen;
uint32_t storage_gen(void) { return s_gen; }

/* A RAM copy of each core's header and .meta: on LittleFS each open costs
 * about 3 ms, a missing file as much, and the home screen asks about all
 * 100 slots for each system. s_cg is bumped after every change to a .tlc
 * or .meta file (cache_drop); an entry read under an older s_cg is never
 * used, and one read while a change was made is never kept. */
static volatile uint32_t s_cg = 1;
static struct cache_e {
    uint32_t hg, mg; /* the s_cg each was read under; 0 none */
    bool hok, mok;
    core_header_t h;
    core_meta_t m;
} *s_cache;
static SemaphoreHandle_t s_cache_mx;
static void cache_lock(void) { if (s_cache_mx) xSemaphoreTake(s_cache_mx, portMAX_DELAY); }
static void cache_unlock(void) { if (s_cache_mx) xSemaphoreGive(s_cache_mx); }
static void cache_drop(void)
{
    cache_lock();
    if (!++s_cg) s_cg = 1;
    cache_unlock();
}
#ifdef STORAGE_TEST
void storage_test_cache_drop(void) { cache_drop(); } /* tools/storage_test.c writes files behind storage's back */
#endif
static struct cache_e *cache_at(int id)
{
    if (!s_cache) s_cache = heap_caps_calloc(CORE_ID_MAX + 1, sizeof *s_cache, MALLOC_CAP_SPIRAM);
    return s_cache && id >= 0 && id <= CORE_ID_MAX ? &s_cache[id] : NULL;
}

static void migrate_meta(void);
static void migrate_sys(void);

/* stat(), not access(): the LittleFS VFS does not answer access() */
static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* A new board has no filesystem. Never treat a mount failure as permission
 * to erase a damaged installation, including its lease or SD journal. */
static bool cores_erased(void)
{
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                          ESP_PARTITION_SUBTYPE_ANY, LABEL);
    if (!part || part->subtype != ESP_PARTITION_SUBTYPE_DATA_SPIFFS || part->encrypted || !part->size) return false;
    uint8_t *buf = malloc(4096);
    if (!buf) return false;
    bool blank = true;
    for (size_t offset = 0; blank && offset < part->size; offset += 4096) {
        size_t n = part->size - offset;
        if (n > 4096) n = 4096;
        if (esp_partition_read(part, offset, buf, n) != ESP_OK) {
            blank = false;
            break;
        }
        for (size_t i = 0; i < n; i++) {
            if (buf[i] != 0xff) { blank = false; break; }
        }
    }
    free(buf);
    return blank;
}

bool storage_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = BASE,
        .partition_label = LABEL,
        .format_if_mount_failed = 0,
    };
    esp_err_t e = esp_vfs_littlefs_register(&conf);
    if (e == ESP_FAIL && cores_erased()) {
        printf("storage: initializing empty cores partition\n");
        e = esp_littlefs_format(LABEL);
        if (e == ESP_OK) e = esp_vfs_littlefs_register(&conf);
    }
    if (e != ESP_OK) {
        printf("storage: mount failed (%s)\n", esp_err_to_name(e));
        return false;
    }
    unlink(UPLOAD_TMP);
    if (!s_meta_mx) s_meta_mx = xSemaphoreCreateMutex();
    if (!s_cache_mx) s_cache_mx = xSemaphoreCreateMutex();
    migrate_meta();
    migrate_sys();
    return true;
}

void storage_usage(size_t *total, size_t *used)
{
    *total = *used = 0;
    esp_littlefs_info(LABEL, total, used);
}

static bool header_ok(const core_header_t *h)
{
    return h->magic == CORE_MAGIC && h->data_len > 0 && h->data_len <= CORE_MAX_DATA &&
           (h->comp_format == CORE_FMT_DEFLATE ||
            (h->comp_format == CORE_FMT_STORED && h->comp_len == h->data_len));
}

static bool header_raw(int id, core_header_t *h)
{
    uint32_t g = s_cg;
    cache_lock();
    struct cache_e *e = cache_at(id);
    bool hit = e && e->hg == g && g == s_cg;
    bool ok = hit && e->hok;
    if (ok) *h = e->h;
    cache_unlock();
    if (hit) return ok;
    char p[32];
    core_path(id, p, sizeof p);
    FILE *f = fopen(p, "rb");
    ok = false;
    if (f) {
        ok = fread(h, sizeof *h, 1, f) == 1 && header_ok(h);
        fclose(f);
        h->name[sizeof h->name - 1] = 0;
        h->created[sizeof h->created - 1] = 0;
    }
    cache_lock();
    if (e && g == s_cg) {
        e->hok = ok, e->hg = g;
        if (ok) e->h = *h;
    }
    cache_unlock();
    return ok;
}

bool storage_header(int id, core_header_t *h)
{
    if (!header_raw(id, h)) return false;
    core_meta_t m;
    storage_meta_get(id, &m);
    if (m.label[0]) snprintf(h->name, sizeof h->name, "%s", m.label);
    return true;
}

void storage_list(core_list_cb cb, void *ctx)
{
    core_header_t h;
    for (int id = 0; id <= CORE_ID_MAX; id++)
        if (storage_header(id, &h)) cb(id, &h, ctx);
}

bool storage_delete(int id)
{
    char p[32];
    core_path(id, p, sizeof p);
    s_gen++;
    bool ok = unlink(p) == 0;
    cache_drop();
    storage_meta_clear(id);
    desc_clear(id);
    return ok;
}

/* ---- descriptors kept from a core's last launch: its options (.desc) and
 * its system ROMs (.sys), each with the core image's CRC ---- */
typedef struct __attribute__((packed)) {
    uint32_t crc; /* the core image's data CRC when kept */
    uint8_t d[STORAGE_DESC_LEN];
} desc_file_t;
_Static_assert(STORAGE_DESC_LEN == SYSROM_DESC_LEN, "one file layout for both descriptors");

/* d NULL: remove the kept one. True when the file changed. */
static bool kept_put(int id, void (*path)(int, char *, size_t), const uint8_t *d)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &ch)) return false;
    char p[32], t[32];
    path(id, p, sizeof p);
    if (!d) return unlink(p) == 0;
    static desc_file_t df, old;
    df.crc = ch.data_crc32;
    memcpy(df.d, d, sizeof df.d);
    FILE *f = fopen(p, "rb");
    bool same = f && fread(&old, 1, sizeof old, f) == sizeof old && !memcmp(&old, &df, sizeof df);
    if (f) fclose(f);
    if (same) return false; /* unchanged: no flash write */
    snprintf(t, sizeof t, BASE "/desc.tmp");
    f = fopen(t, "wb");
    if (!f) return false;
    bool ok = fwrite(&df, 1, sizeof df, f) == sizeof df;
    ok = fclose(f) == 0 && ok;
    unlink(p);
    if (!ok || rename(t, p) != 0) unlink(t);
    return true;
}

static bool kept_get(int id, void (*path)(int, char *, size_t), uint8_t *d)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &ch)) return false;
    static desc_file_t df;
    char p[32];
    path(id, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    bool ok = fread(&df, 1, sizeof df, f) == sizeof df && df.crc == ch.data_crc32; /* not a replaced core's */
    fclose(f);
    if (ok) memcpy(d, df.d, sizeof df.d);
    return ok;
}

void storage_desc_put(int id, const uint8_t *d)
{
    if (d) kept_put(id, desc_path, d);
}
bool storage_desc_get(int id, uint8_t *d) { return kept_get(id, desc_path, d); }

/* "none" is kept as an all-zero block (not a descriptor: sysrom_parse needs "SR1") */
void storage_sys_put(int id, const uint8_t *d)
{
    static const uint8_t none[SYSROM_DESC_LEN];
    if (kept_put(id, sys_path, d ? d : none)) sysrom_hidden_drop();
}
bool storage_sys_get(int id, uint8_t *d) { return kept_get(id, sys_path, d) && !memcmp(d, "SR1", 3); }
bool storage_sys_known(int id)
{
    static uint8_t d[SYSROM_DESC_LEN];
    return kept_get(id, sys_path, d);
}

/* ---- an arcade core's set list (.sets), with the image's CRC ---- */
typedef struct __attribute__((packed)) {
    uint32_t crc; /* the core image's data CRC when kept */
    uint8_t state;
    char reason[STORAGE_SETS_REASON];
    uint8_t text[AS1_BYTES];
} sets_file_t;

bool storage_sets_put(int id, int state, const char *reason, const uint8_t *text)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &ch)) return false;
    char p[32];
    sets_path(id, p, sizeof p);
    if (state == STORAGE_SETS_NONE) {
        if (unlink(p) == 0) s_sets_gen++;
        return !exists(p);
    }
    sets_file_t *sf = heap_caps_calloc(2, sizeof *sf, MALLOC_CAP_SPIRAM); /* 6 KB each: not in internal RAM */
    if (!sf) return false;
    sets_file_t *old = sf + 1;
    sf->crc = ch.data_crc32;
    sf->state = (uint8_t)state;
    if (reason) snprintf(sf->reason, sizeof sf->reason, "%s", reason);
    if (state == STORAGE_SETS_OK && text) memcpy(sf->text, text, sizeof sf->text);
    FILE *f = fopen(p, "rb");
    bool ok = f && fread(old, 1, sizeof *old, f) == sizeof *old && !memcmp(old, sf, sizeof *sf);
    if (f) fclose(f);
    if (!ok) { /* not the same: the new one whole first, then in place of the old */
        f = fopen(BASE "/sets.tmp", "wb");
        ok = f && fwrite(sf, 1, sizeof *sf, f) == sizeof *sf;
        if (f) ok = fclose(f) == 0 && ok;
        if (ok) {
            unlink(p);
            ok = rename(BASE "/sets.tmp", p) == 0;
            s_sets_gen++; /* the old one is gone either way */
        }
        if (!ok) unlink(BASE "/sets.tmp");
    }
    free(sf);
    return ok;
}

int storage_sets_get(int id, uint8_t *text, char *reason, size_t rn)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &ch)) return STORAGE_SETS_NONE;
    char p[32];
    sets_path(id, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return STORAGE_SETS_NONE;
    sets_file_t *sf = heap_caps_malloc(sizeof *sf, MALLOC_CAP_SPIRAM);
    bool ok = sf && fread(sf, 1, sizeof *sf, f) == sizeof *sf && sf->crc == ch.data_crc32 &&
              (sf->state == STORAGE_SETS_OK || sf->state == STORAGE_SETS_BAD); /* not a replaced core's */
    fclose(f);
    int state = ok ? sf->state : STORAGE_SETS_NONE;
    if (ok) {
        sf->reason[sizeof sf->reason - 1] = 0;
        if (reason && rn) snprintf(reason, rn, "%s", sf->reason);
        if (text) memcpy(text, sf->text, sizeof sf->text);
    }
    free(sf);
    return state;
}

uint32_t storage_sets_gen(void) { return s_sets_gen; }

/* ---- per-core metadata ---- */
static bool meta_read(int id, core_meta_t *m);

bool storage_meta_get(int id, core_meta_t *m)
{
    uint32_t g = s_cg;
    cache_lock();
    struct cache_e *e = cache_at(id);
    bool hit = e && e->mg == g && g == s_cg, had = hit && e->mok;
    if (hit) *m = had ? e->m : (core_meta_t){0};
    cache_unlock();
    if (hit) return had;
    bool ok = meta_read(id, m);
    cache_lock();
    if (e && g == s_cg) e->mok = ok, e->m = *m, e->mg = g;
    cache_unlock();
    return ok;
}

static bool meta_read(int id, core_meta_t *m)
{
    memset(m, 0, sizeof *m);
    char p[32], line[160];
    meta_path(id, p, sizeof p);
    meta_lock();
    FILE *f = fopen(p, "r");
    if (!f) {
        meta_unlock();
        return false;
    }
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "types=", 6)) snprintf(m->types, sizeof m->types, "%.*s", (int)sizeof m->types - 1, line + 6);
        else if (!strncmp(line, "db=", 3)) snprintf(m->db, sizeof m->db, "%.*s", (int)sizeof m->db - 1, line + 3);
        else if (!strncmp(line, "sys=", 4)) snprintf(m->sys, sizeof m->sys, "%.*s", (int)sizeof m->sys - 1, line + 4);
        else if (!strncmp(line, "label=", 6)) snprintf(m->label, sizeof m->label, "%.*s", (int)sizeof m->label - 1, line + 6);
        else if (!strncmp(line, "main=", 5)) m->rank = (uint32_t)strtoul(line + 5, NULL, 10);
    }
    fclose(f);
    meta_unlock();
    if (!m->sys[0]) m->rank = 0;
    return true;
}

/* "NES, .Fds;nes" -> "nes,fds" */
static bool norm_types(const char *in, char *out, size_t n)
{
    size_t o = 0;
    out[0] = 0;
    while (*in) {
        char w[16];
        size_t k = 0;
        while (*in && !isalnum((unsigned char)*in)) in++;
        while (isalnum((unsigned char)*in)) {
            if (k + 1 >= sizeof w) return false; /* an extension longer than 15 */
            w[k++] = (char)tolower((unsigned char)*in++);
        }
        w[k] = 0;
        if (!k) continue;
        bool dup = false; /* whole-word compare against what is already there */
        for (const char *s = out; *s && !dup;) {
            size_t l = strcspn(s, ",");
            dup = l == k && !strncmp(s, w, k);
            s += l + (s[l] == ',');
        }
        if (dup) continue;
        if (o + k + 2 > n) return false;
        o += snprintf(out + o, n - o, "%s%s", o ? "," : "", w);
    }
    return true;
}

static bool text_ok(const char *v, size_t max, const char *what, char *err, size_t errlen)
{
    for (const char *c = v; *c; c++)
        if ((unsigned char)*c < 0x20) {
            snprintf(err, errlen, "%s has a control character", what);
            return false;
        }
    if (strlen(v) >= max) {
        snprintf(err, errlen, "%s too long (at most %d characters)", what, (int)max - 1);
        return false;
    }
    return true;
}

#ifdef STORAGE_TEST
int storage_test_fail_id = -1; /* tools/storage_test.c: this core's metadata writes fail */
#endif

/* write a checked meta file (the old one stays until the new one is in place) */
static bool meta_write(int id, const core_meta_t *c, char *err, size_t errlen)
{
#ifdef STORAGE_TEST
    if (id == storage_test_fail_id) {
        snprintf(err, errlen, "core %d: write refused (test)", id);
        return false;
    }
#endif
    char p[32], t[32];
    meta_path(id, p, sizeof p);
    snprintf(t, sizeof t, BASE "/meta.tmp");
    meta_lock();
    FILE *f = fopen(t, "w");
    if (!f) {
        meta_unlock();
        snprintf(err, errlen, "cannot write %s", t);
        return false;
    }
    bool ok = fprintf(f, "types=%s\ndb=%s\nsys=%s\nlabel=%s\nmain=%lu\n", c->types, c->db, c->sys, c->label,
                      (unsigned long)(c->sys[0] ? c->rank : 0)) > 0;
    ok = fclose(f) == 0 && ok;
    char bak[32];
    snprintf(bak, sizeof bak, BASE "/meta.bak");
    unlink(bak);
    bool had = exists(p);
    if (ok && had && rename(p, bak) != 0) ok = false;
    if (ok && rename(t, p) != 0) {
        if (had) rename(bak, p);
        ok = false;
    }
    unlink(t);
    unlink(bak);
    cache_drop();
    meta_unlock();
    if (!ok) {
        snprintf(err, errlen, "cannot write %s (old settings kept)", p);
        return false;
    }
    s_gen++;
    return true;
}

/* The cores in system sys (in[], with their ranks), skipping core 'skip'. */
static bool sys_members(const char *sys, int skip, bool *in, uint32_t *rank)
{
    core_meta_t m;
    core_header_t h;
    bool any = false;
    for (int id = 0; id <= CORE_ID_MAX; id++) {
        in[id] = id != skip && sys[0] && storage_header(id, &h) && storage_meta_get(id, &m) && !strcasecmp(m.sys, sys);
        rank[id] = in[id] ? m.rank : 0;
        any |= in[id];
    }
    return any;
}

/* Settle system sys's main core (sysmain_settle), core 'skip' not counted:
 * after its main core left, and before another core joins or a swap. False
 * with a reason when the write failed: the caller must not go on with a
 * change that could move the main core. */
static bool settle(const char *sys, int skip, char *err, size_t errlen)
{
    bool in[CORE_ID_MAX + 1];
    uint32_t rank[CORE_ID_MAX + 1];
    int id;
    uint32_t r;
    if (!sys[0] || !sys_members(sys, skip, in, rank) || !sysmain_settle(in, rank, CORE_ID_MAX + 1, &id, &r)) return true;
    core_meta_t m;
    char e[80];
    storage_meta_get(id, &m);
    m.rank = r;
    if (!meta_write(id, &m, e, sizeof e)) {
        snprintf(err, errlen, "the main %s core (core %d) could not be recorded: %s", sys, id, e);
        printf("storage: %s\n", err);
        return false;
    }
    printf("storage: core %d stays the main %s core\n", id, sys);
    return true;
}

bool storage_meta_set(int id, const core_meta_t *m, char *err, size_t errlen)
{
    core_meta_t c = {0};
    if (!norm_types(m->types, c.types, sizeof c.types)) {
        snprintf(err, errlen, "file types too long (at most %d characters, 15 per type)", CORE_TYPES_MAX - 1);
        return false;
    }
    if (!text_ok(m->db, sizeof c.db, "ROM-info system name", err, errlen) ||
        !text_ok(m->sys, sizeof c.sys, "system", err, errlen) ||
        !text_ok(m->label, sizeof c.label, "display name", err, errlen))
        return false;
    snprintf(c.db, sizeof c.db, "%s", m->db);
    snprintf(c.label, sizeof c.label, "%s", m->label);
    /* the system's name without spaces around it */
    const char *a = m->sys;
    while (*a == ' ') a++;
    int l = (int)strlen(a);
    while (l && a[l - 1] == ' ') l--;
    snprintf(c.sys, sizeof c.sys, "%.*s", l, a);
    /* the rank (sysmain.h): kept within its system; joining one, the main
     * core only when it is the first there. One write either way. */
    core_meta_t old;
    storage_meta_get(id, &old);
    if (!c.sys[0]) c.rank = 0;
    else if (old.sys[0] && !strcasecmp(old.sys, c.sys)) c.rank = old.rank;
    else {
        bool in[CORE_ID_MAX + 1];
        uint32_t rank[CORE_ID_MAX + 1];
        /* the system's main core settled first, or this core (rank 0) could
         * win a tie by its slot: on failure nothing is changed */
        if (!settle(c.sys, id, err, errlen)) return false;
        c.rank = sysmain_join_rank(sys_members(c.sys, id, in, rank));
    }
    if (!meta_write(id, &c, err, errlen)) return false;
    char e[160];
    if (old.sys[0] && strcasecmp(old.sys, c.sys)) settle(old.sys, -1, e, sizeof e); /* it may have been main
        there; a failure is settled again (or refused) before that system's next join or swap */
    return true;
}

int storage_system_core(const char *sys)
{
    bool in[CORE_ID_MAX + 1];
    uint32_t rank[CORE_ID_MAX + 1];
    if (!sys_members(sys, -1, in, rank)) return -1;
    return sysmain_pick(in, rank, CORE_ID_MAX + 1);
}

bool storage_is_main(int id)
{
    core_meta_t m;
    return storage_meta_get(id, &m) && m.sys[0] && storage_system_core(m.sys) == id;
}

bool storage_make_default(int id, char *err, size_t errlen)
{
    core_meta_t m;
    core_header_t h;
    if (!storage_header(id, &h)) {
        snprintf(err, errlen, "core %d not found", id);
        return false;
    }
    if (!storage_meta_get(id, &m) || !m.sys[0]) {
        snprintf(err, errlen, "core %d has no system: set one first", id);
        return false;
    }
    if (storage_system_core(m.sys) == id) {
        snprintf(err, errlen, "core %d is already the main %s core", id, m.sys);
        return true;
    }
    bool in[CORE_ID_MAX + 1];
    uint32_t rank[CORE_ID_MAX + 1];
    sys_members(m.sys, -1, in, rank);
    m.rank = sysmain_top_rank(in, rank, CORE_ID_MAX + 1); /* one write: on failure the old main core stays */
    if (!meta_write(id, &m, err, errlen)) return false;
    snprintf(err, errlen, "core %d is the main %s core", id, m.sys);
    return true;
}

/* Exchange files pa and pb (either may be missing) through pt. A failed step
 * undoes the ones before it, so both moved or neither did (unless an undo
 * fails too, which is reported). */
static bool swap_files(const char *pa, const char *pb, const char *pt)
{
    bool ha = exists(pa), hb = exists(pb);
    unlink(pt);
    if (ha && rename(pa, pt) != 0) return false;
    if (hb && rename(pb, pa) != 0) {
        if (ha && rename(pt, pa) != 0) printf("storage: %s left as %s\n", pa, pt);
        return false;
    }
    if (ha && rename(pt, pb) != 0) {
        if ((hb && rename(pa, pb) != 0) || rename(pt, pa) != 0) printf("storage: undo of %s <-> %s failed\n", pa, pb);
        return false;
    }
    return true;
}

void storage_meta_clear(int id)
{
    char p[32];
    meta_path(id, p, sizeof p);
    core_meta_t m;
    storage_meta_get(id, &m);
    meta_lock();
    bool gone = unlink(p) == 0;
    cache_drop();
    meta_unlock();
    if (!gone) return;
    s_gen++;
    char e[160]; /* it may have been the main core: the next one, for good (a failure: see storage_meta_set) */
    settle(m.sys, -1, e, sizeof e);
}

bool storage_meta_claims(const core_meta_t *m, const char *filename)
{
    const char *dot = strrchr(filename, '.');
    if (!dot || !dot[1]) return false;
    const char *ext = dot + 1;
    size_t el = strlen(ext);
    for (const char *s = m->types; *s;) {
        size_t l = strcspn(s, ",");
        if (l == el && !strncasecmp(s, ext, l)) return true;
        s += l + (s[l] == ',');
    }
    return false;
}

int storage_cores_for(const char *filename, int *ids, int max)
{
    int n = 0;
    core_header_t h;
    core_meta_t m;
    for (int id = 0; id <= CORE_ID_MAX && n < max; id++)
        if (storage_meta_get(id, &m) && storage_meta_claims(&m, filename) && storage_header(id, &h)) ids[n++] = id;
    return n;
}

/* Cores stored before file types existed: the NES core opened .nes files by
 * its name. Give a core named *NES* without a .meta file those types once. */
static void migrate_meta(void)
{
    core_header_t h;
    core_meta_t m;
    for (int id = 0; id <= CORE_ID_MAX; id++) {
        if (!storage_header(id, &h) || storage_meta_get(id, &m)) continue;
        bool nes = false;
        for (const char *s = h.name; *s && !nes; s++) nes = !strncasecmp(s, "NES", 3);
        if (!nes) continue;
        core_meta_t c = {.types = "nes", .db = "Nintendo - Nintendo Entertainment System"};
        char err[80];
        bool ok = storage_meta_set(id, &c, err, sizeof err);
        printf("storage: core %d '%s': file types set to 'nes' (from its name)%s%s\n", id, h.name, ok ? "" : ": ",
               ok ? "" : err);
    }
}

/* Cores stored before systems existed: each (but the menu core) gets the
 * system its name says ("tangLoader NES" -> NES, "CoCo 2 v1.0" -> CoCo 2),
 * once (a core uploaded later without one stays off the home screen). */
static void migrate_sys(void)
{
    const char *done = BASE "/sys.done";
    if (exists(done)) return;
    core_header_t h;
    core_meta_t m;
    for (int id = 0; id <= CORE_ID_MAX; id++) {
        if (!storage_header(id, &h)) continue;
        storage_meta_get(id, &m);
        bool menu = false;
        for (const char *c = h.name; *c && !menu; c++) menu = !strncasecmp(c, "menu", 4);
        if (m.sys[0] || menu) continue;
        const char *n = h.name;
        if (!strncasecmp(n, "tangLoader ", 11) && n[11]) n += 11;
        int l = (int)strlen(n);
        const char *v = strrchr(n, ' '); /* a version at the end */
        if (v && (v[1] == 'v' || v[1] == 'V') && isdigit((unsigned char)v[2])) l = (int)(v - n);
        snprintf(m.sys, sizeof m.sys, "%.*s", l, n);
        char err[80];
        bool ok = storage_meta_set(id, &m, err, sizeof err);
        printf("storage: core %d '%s': system '%s'%s%s\n", id, h.name, m.sys, ok ? "" : ": ", ok ? "" : err);
    }
    FILE *f = fopen(done, "w");
    if (f) fclose(f);
}

int storage_free_id(void)
{
    core_header_t h;
    for (int id = 1; id <= CORE_ID_MAX; id++) {
        char p[32];
        core_path(id, p, sizeof p);
        if (access(p, F_OK) != 0 && !storage_header(id, &h)) return id;
    }
    return -1;
}

/* ---- streaming reader ---- */

#define IN_CHUNK 4096

struct core_reader {
    FILE *f;
    core_header_t h;
    uint32_t in_left;   /* payload bytes not yet read from the file */
    uint32_t out_total; /* decompressed bytes delivered */
    tinfl_decompressor inf;
    uint8_t in[IN_CHUNK];
    size_t in_pos, in_len;
    uint8_t dict[TINFL_LZ_DICT_SIZE];
    size_t dict_pos;
    bool done;
};

static core_reader_t *reader_from_file(FILE *f, core_header_t *h_out)
{
    core_reader_t *r = calloc(1, sizeof *r);
    if (!r) {
        printf("storage: out of memory for reader\n");
        fclose(f);
        return NULL;
    }
    r->f = f;
    if (fread(&r->h, sizeof r->h, 1, f) != 1 || !header_ok(&r->h)) {
        core_close(r);
        return NULL;
    }
    r->h.name[sizeof r->h.name - 1] = 0;
    r->h.created[sizeof r->h.created - 1] = 0;
    r->in_left = r->h.comp_len;
    tinfl_init(&r->inf);
    if (h_out) *h_out = r->h;
    return r;
}

core_reader_t *core_open(int id, core_header_t *h_out)
{
    char p[32];
    core_path(id, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    return reader_from_file(f, h_out);
}

static bool refill(core_reader_t *r)
{
    if (r->in_pos < r->in_len || r->in_left == 0) return true;
    size_t want = r->in_left < IN_CHUNK ? r->in_left : IN_CHUNK;
    size_t got = fread(r->in, 1, want, r->f);
    if (got != want) return false;
    r->in_pos = 0;
    r->in_len = got;
    r->in_left -= got;
    return true;
}

int core_next(core_reader_t *r, const uint8_t **data)
{
    if (r->done) return 0;
    if (r->h.comp_format == CORE_FMT_STORED) {
        if (!refill(r)) return -1;
        size_t n = r->in_len - r->in_pos;
        if (n == 0) {
            r->done = true;
            return 0;
        }
        *data = r->in + r->in_pos;
        r->in_pos = r->in_len;
        r->out_total += n;
        return (int)n;
    }
    for (;;) {
        if (!refill(r)) return -1;
        size_t in_bytes = r->in_len - r->in_pos;
        size_t out_bytes = TINFL_LZ_DICT_SIZE - r->dict_pos;
        mz_uint32 flags = r->in_left ? TINFL_FLAG_HAS_MORE_INPUT : 0;
        tinfl_status st = tinfl_decompress(&r->inf, r->in + r->in_pos, &in_bytes, r->dict,
                                           r->dict + r->dict_pos, &out_bytes, flags);
        r->in_pos += in_bytes;
        if (st < TINFL_STATUS_DONE) return -1;
        if (out_bytes) {
            *data = r->dict + r->dict_pos;
            r->dict_pos = (r->dict_pos + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
            r->out_total += out_bytes;
            if (st == TINFL_STATUS_DONE) r->done = true;
            return (int)out_bytes;
        }
        if (st == TINFL_STATUS_DONE) {
            r->done = true;
            return 0;
        }
        if (in_bytes == 0 && r->in_left == 0 && r->in_pos >= r->in_len) return -1; /* truncated */
    }
}

void core_close(core_reader_t *r)
{
    if (!r) return;
    if (r->f) fclose(r->f);
    free(r);
}

/* ---- upload ---- */

FILE *storage_upload_begin(void)
{
    unlink(UPLOAD_TMP);
    return fopen(UPLOAD_TMP, "wb");
}

void storage_upload_abort(FILE *f)
{
    if (f) fclose(f);
    unlink(UPLOAD_TMP);
}

/* Decompress the whole file and check length + CRC. */
static bool validate_file(const char *path, core_header_t *h, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "cannot reopen upload");
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    core_reader_t *r = reader_from_file(f, h);
    if (!r) {
        snprintf(err, errlen, "bad core header (not a TLC2 core file?)");
        return false;
    }
    if (size != (long)(sizeof *h + h->comp_len)) {
        snprintf(err, errlen, "file size %ld, header says %lu", size,
                 (unsigned long)(sizeof *h + h->comp_len));
        core_close(r);
        return false;
    }
    uint32_t crc = 0, total = 0;
    const uint8_t *d;
    int n;
    while ((n = core_next(r, &d)) > 0) {
        crc = esp_rom_crc32_le(crc, d, n);
        total += n;
    }
    core_close(r);
    if (n < 0 || total != h->data_len || crc != h->data_crc32) {
        snprintf(err, errlen, "payload check failed: %lu/%lu bytes, crc 0x%08lX/0x%08lX%s",
                 (unsigned long)total, (unsigned long)h->data_len, (unsigned long)crc,
                 (unsigned long)h->data_crc32, n < 0 ? " (inflate error)" : "");
        return false;
    }
    return true;
}

static int commit_tmp(const char *tmp, int id, char *err, size_t errlen)
{
    if (id < 0) id = storage_free_id();
    if (id < 0 || id > CORE_ID_MAX) {
        snprintf(err, errlen, "no free core id");
        unlink(tmp);
        return -1;
    }
    char p[32];
    core_path(id, p, sizeof p);
    /* a new core in an empty slot starts without file types (a leftover .meta
     * is not its own); replacing a core keeps them (usually a newer build) */
    if (!exists(p)) storage_meta_clear(id), desc_clear(id);
    unlink(p);
    s_gen++;
    bool ok = rename(tmp, p) == 0;
    cache_drop();
    if (!ok) {
        snprintf(err, errlen, "rename failed");
        unlink(tmp);
        return -1;
    }
    return id;
}

int storage_upload_commit(FILE *f, int id, char *err, size_t errlen)
{
    fclose(f);
    core_header_t h;
    if (!validate_file(UPLOAD_TMP, &h, err, errlen)) {
        unlink(UPLOAD_TMP);
        return -1;
    }
    return commit_tmp(UPLOAD_TMP, id, err, errlen);
}

int storage_store_raw(int id, const char *name, uint32_t len, core_source_fn src, void *ctx,
                      char *err, size_t errlen)
{
    FILE *f = storage_upload_begin();
    if (!f) {
        snprintf(err, errlen, "cannot create file");
        return -1;
    }
    core_header_t h = {.magic = CORE_MAGIC, .data_len = len, .comp_len = len,
                       .comp_format = CORE_FMT_STORED, .idcode = 0x0000081B};
    snprintf(h.name, sizeof h.name, "%s", name);
    fwrite(&h, sizeof h, 1, f); /* crc patched below */
    static uint8_t buf[4096];
    uint32_t crc = 0;
    for (uint32_t off = 0; off < len; off += sizeof buf) {
        size_t n = len - off < sizeof buf ? len - off : sizeof buf;
        if (src(buf, n, ctx) != 0 || fwrite(buf, 1, n, f) != n) {
            snprintf(err, errlen, "read/write failed at 0x%lX", (unsigned long)off);
            storage_upload_abort(f);
            return -1;
        }
        crc = esp_rom_crc32_le(crc, buf, n);
    }
    h.data_crc32 = crc;
    fseek(f, 0, SEEK_SET);
    fwrite(&h, sizeof h, 1, f);
    fclose(f);
    return commit_tmp(UPLOAD_TMP, id, err, errlen);
}

/* Exchange two core ids (either may be empty), each core with its
 * metadata. On failure nothing has moved. */
static bool swap_ids(int a, int b)
{
    char pa[32], pb[32], ma[32], mb[32], da[32], db[32], sa[32], sb[32], ta[32], tb[32];
    core_path(a, pa, sizeof pa);
    core_path(b, pb, sizeof pb);
    meta_path(a, ma, sizeof ma);
    meta_path(b, mb, sizeof mb);
    desc_path(a, da, sizeof da);
    desc_path(b, db, sizeof db);
    sys_path(a, sa, sizeof sa);
    sys_path(b, sb, sizeof sb);
    sets_path(a, ta, sizeof ta);
    sets_path(b, tb, sizeof tb);
    if (!swap_files(pa, pb, BASE "/swap.tmp")) return false;
    meta_lock();
    bool mok = swap_files(ma, mb, BASE "/swapm.tmp");
    meta_unlock();
    if (!mok) {
        if (!swap_files(pa, pb, BASE "/swap.tmp"))
            printf("storage: cores %d/%d swapped but not their file types, and the undo failed\n", a, b);
        return false;
    }
    /* the descriptors carry the image's CRC: one left behind is ignored, never misread */
    if (!swap_files(da, db, BASE "/swapd.tmp") || !swap_files(sa, sb, BASE "/swaps.tmp") ||
        !swap_files(ta, tb, BASE "/swapt.tmp"))
        desc_clear(a), desc_clear(b);
    sysrom_hidden_drop();
    s_sets_gen++;
    return true;
}

bool storage_swap(int a, int b)
{
    if (a == b || a < 0 || b < 0 || a > CORE_ID_MAX || b > CORE_ID_MAX) return false;
    core_header_t h;
    if (!storage_header(a, &h) && !storage_header(b, &h)) return false;
    /* a tie the slot numbers decide would change with the order: settle it first */
    core_meta_t ma, mb;
    storage_meta_get(a, &ma);
    storage_meta_get(b, &mb);
    char e[160];
    if (!settle(ma.sys, -1, e, sizeof e) || (strcasecmp(ma.sys, mb.sys) && !settle(mb.sys, -1, e, sizeof e))) return false;
    s_gen++;
    bool ok = swap_ids(a, b);
    cache_drop();
    return ok;
}

/* Move a core (and its metadata) to 'to', replacing what was there: a swap,
 * then the displaced core is deleted. */
bool storage_move(int from, int to)
{
    core_header_t h;
    if (from == to || from < 0 || to < 0 || from > CORE_ID_MAX || to > CORE_ID_MAX || !storage_header(from, &h))
        return false;
    s_gen++;
    bool ok = swap_ids(from, to);
    cache_drop();
    if (!ok) return false;
    char p[32];
    core_path(from, p, sizeof p);
    unlink(p);
    cache_drop();
    storage_meta_clear(from);
    desc_clear(from);
    return true;
}

/* ---------------------------------------------------------------- hardware ids */
typedef struct __attribute__((packed)) {
    uint32_t crc; /* the core image's data CRC when noted */
    int16_t hw;   /* -1 none */
} hwid_t;
static hwid_t s_hw[CORE_ID_MAX + 1];
static bool s_hw_loaded;

static void hw_load(void)
{
    if (s_hw_loaded) return;
    s_hw_loaded = true;
    for (int i = 0; i <= CORE_ID_MAX; i++) s_hw[i].hw = -1, s_hw[i].crc = 0;
    nvs_handle_t h;
    size_t len = sizeof s_hw;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "hwids", s_hw, &len) != ESP_OK || len != sizeof s_hw)
            for (int i = 0; i <= CORE_ID_MAX; i++) s_hw[i].hw = -1, s_hw[i].crc = 0;
        nvs_close(h);
    }
}

void storage_hwid_note(int id, int hwid)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || hwid < 0 || hwid > 255 || !storage_header(id, &ch)) return;
    hw_load();
    if (s_hw[id].hw == hwid && s_hw[id].crc == ch.data_crc32) return;
    s_hw[id].hw = (int16_t)hwid;
    s_hw[id].crc = ch.data_crc32;
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "hwids", s_hw, sizeof s_hw);
        nvs_commit(h);
        nvs_close(h);
    }
}

int storage_hwid(int id)
{
    core_header_t ch;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &ch)) return -1;
    hw_load();
    return s_hw[id].crc == ch.data_crc32 ? s_hw[id].hw : -1;
}


bool storage_verify_menu(uint32_t crc,uint32_t uc)
{
    char path[64],err[96];
    core_header_t h;
    core_path(0,path,sizeof path);
    return validate_file(path,&h,err,sizeof err) && h.data_crc32==crc && h.usercode==uc;
}
