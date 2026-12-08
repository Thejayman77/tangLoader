/* Arcade sets from MAME zips: see arcade.h. */
#include "arcade.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_rom_crc.h"

/* ---- the set list (AS1) ---- */

static bool name_ok(const char *s, size_t n) /* a set or zip name: [a-z0-9_]{1,16} */
{
    if (n < 1 || n > 16) return false;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return false;
    return true;
}

static int hexv(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "set=NAME,TITLE[,ZIP...]" (without "set=") */
static bool set_line(const char *p, const char *e, as1_set_t *s)
{
    memset(s, 0, sizeof *s);
    const char *f[2 + AS1_MAX_ZIPS + 1];
    size_t fl[2 + AS1_MAX_ZIPS + 1];
    int nf = 0;
    for (const char *q = p;;) {
        const char *c = memchr(q, ',', e - q);
        const char *fe = c ? c : e;
        if (nf == 2 + AS1_MAX_ZIPS) return false; /* more than 4 other zips */
        f[nf] = q, fl[nf] = fe - q, nf++;
        if (!c) break;
        q = c + 1;
    }
    if (nf < 2 || !name_ok(f[0], fl[0]) || fl[1] < 1 || fl[1] > 48) return false;
    for (size_t i = 0; i < fl[1]; i++)
        if (f[1][i] < 0x20 || f[1][i] > 0x7e) return false;
    memcpy(s->name, f[0], fl[0]);
    memcpy(s->title, f[1], fl[1]);
    for (int i = 2; i < nf; i++) {
        if (!name_ok(f[i], fl[i])) return false;
        memcpy(s->zip[s->nzip++], f[i], fl[i]);
    }
    return true;
}

/* "NAME=CRC,SIZE@ADDR[@ADDR...]": CRC 8 lower-case hex digits, SIZE decimal,
 * each ADDR 6 hex digits (tangCade tools/sets.py, the same rules) */
static bool file_line(const char *p, const char *e, as1_file_t *f)
{
    memset(f, 0, sizeof *f);
    const char *eq = memchr(p, '=', e - p);
    if (!eq || eq == p || eq - p > 32 || p[0] == ' ') return false;
    for (const char *q = p; q < eq; q++)
        if (*q < 0x20 || *q > 0x7e) return false;
    memcpy(f->name, p, eq - p);
    const char *q = eq + 1;
    if (e - q < 10 || q[8] != ',') return false;
    for (int i = 0; i < 8; i++) {
        if (!((q[i] >= '0' && q[i] <= '9') || (q[i] >= 'a' && q[i] <= 'f'))) return false;
        f->crc = f->crc << 4 | (uint32_t)hexv(q[i]);
    }
    q += 9;
    int nd = 0;
    uint32_t sz = 0;
    while (q < e && *q >= '0' && *q <= '9') {
        if (++nd > 7) return false; /* past the 1 MB limit anyway */
        sz = sz * 10 + (uint32_t)(*q++ - '0');
    }
    if (!nd || sz < 1 || sz > AS1_SET_BYTES) return false;
    f->size = sz;
    if (q == e) return false; /* at least one address */
    while (q < e) {
        if (*q != '@' || e - q < 7 || f->naddr == 4) return false;
        uint32_t a = 0;
        for (int i = 1; i <= 6; i++) {
            int v = hexv(q[i]);
            if (v < 0) return false;
            a = a << 4 | (uint32_t)v;
        }
        if (a + sz > AS1_STREAM_END) return false;
        f->addr[f->naddr++] = a;
        q += 7;
    }
    return true;
}

int as1_parse(const uint8_t *t, size_t n, as1_list_t *out, int *bad_line)
{
    size_t len = 0;
    while (len < n && t[len]) len++;
    const char *p = (const char *)t, *end = p + len;
    *bad_line = 0;
    out->nsets = out->nfiles = 0;
    if (len < 4 || (memcmp(p, "AS1\n", 4) && memcmp(p, "AS2\n", 4))) return 0;
    bool as2 = p[2] == '2';
    p += 4;
    int line = 2;
    as1_set_t *cur = NULL;
    for (; p < end; line++) {
        const char *nl = memchr(p, '\n', end - p);
        if (!nl) return *bad_line = line, -1; /* the last line cut off */
        if (nl - p >= 4 && !memcmp(p, "set=", 4)) {
            if (out->nsets == AS1_MAX_SETS) return *bad_line = line, -1;
            cur = &out->set[out->nsets];
            if (!set_line(p + 4, nl, cur)) return *bad_line = line, -1;
            for (int i = 0; i < out->nsets; i++)
                if (!strcmp(out->set[i].name, cur->name)) return *bad_line = line, -1;
            cur->first = out->nfiles;
            out->nsets++;
        } else {
            if (!cur || out->nfiles == AS1_MAX_FILES) return *bad_line = line, -1;
            bool opt = as2 && *p == '?';   /* AS2: an optional file */
            if (!file_line(p + opt, nl, &out->file[out->nfiles])) return *bad_line = line, -1;
            out->file[out->nfiles].opt = opt;
            if (++cur->nfiles > AS1_SET_FILES) return *bad_line = line, -1;
            if (opt && ++cur->nopt > AS2_MAX_OPT) return *bad_line = line, -1;
            cur->bytes += out->file[out->nfiles].size;
            out->nfiles++;
            if (cur->bytes > AS1_SET_BYTES) return *bad_line = line, -1;
        }
        p = nl + 1;
    }
    if (out->nsets < 1) return -1;
    for (int s = 0; s < out->nsets; s++) {
        const as1_set_t *st = &out->set[s];
        if (st->nfiles < 1) return -1;
        /* no two of its stream regions overlap */
        for (int i = st->first; i < st->first + st->nfiles; i++)
            for (int a = 0; a < out->file[i].naddr; a++)
                for (int j = i; j < st->first + st->nfiles; j++)
                    for (int b = j == i ? a + 1 : 0; b < out->file[j].naddr; b++) {
                        uint32_t a0 = out->file[i].addr[a], a1 = a0 + out->file[i].size;
                        uint32_t b0 = out->file[j].addr[b], b1 = b0 + out->file[j].size;
                        if (a0 < b1 && b0 < a1) return -1;
                    }
    }
    return out->nsets;
}

int as1_find(const as1_list_t *l, const char *name)
{
    for (int i = 0; i < l->nsets; i++)
        if (!strcasecmp(l->set[i].name, name)) return i;
    return -1;
}

int as1_count_sets(const uint8_t *t, size_t n)
{
    int k = 0;
    for (size_t i = 0; i + 5 <= n && t[i]; i++)
        if ((i == 0 || t[i - 1] == '\n') && !memcmp(t + i, "set=", 4)) k++;
    return k;
}

uint32_t arc_file_offset(const as1_list_t *l, int set, int k)
{
    uint32_t o = 0;
    for (int i = 0; i < k; i++) o += l->file[l->set[set].first + i].size;
    return o;
}

/* ---- zips: stored and deflate, no encryption, no zip64 ---- */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

#define CD_MAX (256 * 1024) /* a directory bigger than this is not a MAME set's */

typedef struct {
    const arc_src_t *s;
    const char *name;
    uint8_t *cd;
    uint32_t cd_size, cd_off;
} zip_t;

/* Read the central directory. False: why in msg. */
static bool zip_open(zip_t *z, char *msg, size_t n)
{
    const arc_src_t *s = z->s;
    uint32_t tail = s->size < 22 + 65535 ? s->size : 22 + 65535;
    if (tail < 22) return snprintf(msg, n, "%s: not a zip", z->name), false;
    uint8_t *b = heap_caps_malloc(tail, MALLOC_CAP_SPIRAM);
    if (!b) return snprintf(msg, n, "%s: out of memory", z->name), false;
    if (!s->read(s->ctx, s->size - tail, b, tail)) {
        free(b);
        return snprintf(msg, n, "%s: read error", z->name), false;
    }
    /* the end record: its comment runs exactly to the end of the file */
    int64_t e = -1;
    for (int64_t i = (int64_t)tail - 22; i >= 0; i--)
        if (le32(b + i) == 0x06054b50 && i + 22 + le16(b + i + 20) == tail) {
            e = i;
            break;
        }
    if (e < 0) {
        free(b);
        return snprintf(msg, n, "%s: damaged (no directory)", z->name), false;
    }
    const uint8_t *r = b + e;
    uint32_t pos = s->size - tail + (uint32_t)e;
    bool z64 = le16(r + 8) == 0xFFFF || le16(r + 10) == 0xFFFF || le32(r + 12) == 0xFFFFFFFF || le32(r + 16) == 0xFFFFFFFF ||
               (e >= 20 && le32(b + e - 20) == 0x07064b50);
    bool multi = le16(r + 4) || le16(r + 6) || le16(r + 8) != le16(r + 10);
    z->cd_size = le32(r + 12);
    z->cd_off = le32(r + 16);
    free(b);
    if (z64) return snprintf(msg, n, "%s: zip64 not supported", z->name), false;
    if (multi) return snprintf(msg, n, "%s: split zips not supported", z->name), false;
    if (z->cd_off > pos || z->cd_size > pos - z->cd_off || z->cd_size > CD_MAX)
        return snprintf(msg, n, "%s: damaged (directory)", z->name), false;
    z->cd = heap_caps_malloc(z->cd_size ? z->cd_size : 1, MALLOC_CAP_SPIRAM);
    if (!z->cd) return snprintf(msg, n, "%s: out of memory", z->name), false;
    if (!s->read(s->ctx, z->cd_off, z->cd, z->cd_size)) return snprintf(msg, n, "%s: read error", z->name), false;
    return true;
}

typedef struct {
    uint16_t flags, method;
    uint32_t crc, csize, usize, lho;
    const char *name;
    int nlen;
} entry_t;

/* The directory's i-th entry, walking from *at. False at the end; *bad set
 * when the directory is damaged. */
static bool zip_next(const zip_t *z, uint32_t *at, entry_t *e, bool *bad)
{
    if (*at >= z->cd_size) return false;
    const uint8_t *p = z->cd + *at;
    if (z->cd_size - *at < 46 || le32(p) != 0x02014b50) return *bad = true, false;
    e->flags = le16(p + 8), e->method = le16(p + 10);
    e->crc = le32(p + 16), e->csize = le32(p + 20), e->usize = le32(p + 24);
    e->nlen = le16(p + 28);
    uint32_t len = 46u + e->nlen + le16(p + 30) + le16(p + 32);
    e->lho = le32(p + 42);
    if (z->cd_size - *at < len) return *bad = true, false;
    e->name = (const char *)p + 46;
    *at += len;
    return true;
}

static bool base_is(const entry_t *e, const char *want) /* the member's file name, without folders, is want */
{
    int b = e->nlen;
    while (b > 0 && e->name[b - 1] != '/' && e->name[b - 1] != '\\') b--;
    size_t wl = strlen(want);
    return (size_t)(e->nlen - b) == wl && !strncasecmp(e->name + b, want, wl);
}

/* One file of the set into out: found by CRC and size in the first zip that
 * has it; read, inflated and checked. An optional file that is nowhere (no
 * member of its CRC and size, none of its name): false with *absent set. */
static bool get_file(zip_t *z, int nz, const as1_file_t *f, uint8_t *out, const char *zip0, char *msg, size_t n,
                     bool *absent)
{
    *absent = false;
    for (int k = 0; k < nz; k++) {
        if (!z[k].cd) continue;
        uint32_t at = 0;
        entry_t e;
        bool bad = false;
        while (zip_next(&z[k], &at, &e, &bad)) {
            if (e.crc != f->crc || e.usize != f->size) continue;
            if (e.flags & 1) return snprintf(msg, n, "%s: encrypted, not supported", z[k].name), false;
            if (e.method != 0 && e.method != 8) return snprintf(msg, n, "%s: compression not supported", z[k].name), false;
            if (e.csize == 0xFFFFFFFF || e.lho == 0xFFFFFFFF) return snprintf(msg, n, "%s: zip64 not supported", z[k].name), false;
            uint8_t lh[30];
            if (e.lho > z[k].cd_off || z[k].cd_off - e.lho < 30 || !z[k].s->read(z[k].s->ctx, e.lho, lh, 30) ||
                le32(lh) != 0x04034b50)
                return snprintf(msg, n, "%s: damaged (%s)", z[k].name, f->name), false;
            uint32_t data = e.lho + 30u + le16(lh + 26) + le16(lh + 28);
            if (data > z[k].cd_off || e.csize > z[k].cd_off - data || (e.method == 0 && e.csize != f->size))
                return snprintf(msg, n, "%s: damaged (%s)", z[k].name, f->name), false;
            int r;
            if (e.method == 0)
                r = z[k].s->read(z[k].s->ctx, data, out, f->size) ? ARC_INF_OK : ARC_INF_READ;
            else
                r = arc_inflate(z[k].s, data, e.csize, out, f->size);
            if (r == ARC_INF_READ) return snprintf(msg, n, "%s: read error", z[k].name), false;
            if (r == ARC_INF_LONG) return snprintf(msg, n, "%s: more than %lu bytes", f->name, (unsigned long)f->size), false;
            if (r == ARC_INF_SHORT) return snprintf(msg, n, "%s: fewer than %lu bytes", f->name, (unsigned long)f->size), false;
            if (r != ARC_INF_OK) return snprintf(msg, n, "%s: damaged (inflate)", z[k].name), false;
            uint32_t crc = esp_rom_crc32_le(0, out, f->size);
            if (crc != f->crc) return snprintf(msg, n, "%s: CRC is %08lx, needs %08lx", f->name, (unsigned long)crc, (unsigned long)f->crc), false;
            return true;
        }
        if (bad) return snprintf(msg, n, "%s: damaged (directory)", z[k].name), false;
    }
    /* not there: say what is wrong with a member of that name, if one is there */
    for (int k = 0; k < nz; k++) {
        if (!z[k].cd) continue;
        uint32_t at = 0;
        entry_t e;
        bool bad = false;
        while (zip_next(&z[k], &at, &e, &bad)) {
            if (!base_is(&e, f->name)) continue;
            if (e.usize != f->size)
                return snprintf(msg, n, "%s: %lu bytes, needs %lu", f->name, (unsigned long)e.usize, (unsigned long)f->size), false;
            return snprintf(msg, n, "%s: CRC is %08lx, needs %08lx", f->name, (unsigned long)e.crc, (unsigned long)f->crc), false;
        }
    }
    if (f->opt) return *absent = true, false;
    return snprintf(msg, n, "%s: missing %s", zip0, f->name), false;
}

bool arc_extract(const as1_list_t *l, int set, const arc_src_t *src, const char *const *zipname, int nsrc,
                 uint8_t *buf, uint8_t *present, char *msg, size_t n)
{
    zip_t z[1 + AS1_MAX_ZIPS];
    memset(z, 0, sizeof z);
    if (nsrc > 1 + AS1_MAX_ZIPS) nsrc = 1 + AS1_MAX_ZIPS;
    bool ok = true;
    for (int k = 0; ok && k < nsrc; k++) {
        z[k].s = &src[k];
        z[k].name = zipname[k];
        if (src[k].exists || k == 0) ok = zip_open(&z[k], msg, n); /* another zip not on the card: its files may be elsewhere */
    }
    const as1_set_t *st = &l->set[set];
    uint32_t off = 0;
    for (int i = 0; ok && i < st->nfiles; i++) {
        const as1_file_t *f = &l->file[st->first + i];
        bool absent;
        ok = get_file(z, nsrc, f, buf + off, zipname[0], msg, n, &absent);
        if (!ok && absent) { /* an optional file that is not there: skipped */
            memset(buf + off, 0, f->size);
            ok = true;
        }
        if (present) present[i] = !absent;
        off += f->size;
    }
    for (int k = 0; k < nsrc; k++) free(z[k].cd);
    return ok;
}

/* ---- the library ---- */

int arc_claim(const arc_core_t *c, int n, const char *file, int *set)
{
    size_t l = strlen(file);
    if (l < 5 || l - 4 > 16 || strcasecmp(file + l - 4, ".zip")) return -1;
    char name[17];
    memcpy(name, file, l - 4);
    name[l - 4] = 0;
    int best = -1;
    for (int i = 0; i < n; i++) {
        int s = as1_find(c[i].list, name);
        if (s < 0) continue;
        if (best < 0 || c[i].rank > c[best].rank || (c[i].rank == c[best].rank && c[i].id < c[best].id)) {
            best = i;
            *set = s;
        }
    }
    return best;
}

bool arc_set_equal(const as1_list_t *a, int sa, const as1_list_t *b, int sb)
{
    const as1_set_t *x = &a->set[sa], *y = &b->set[sb];
    if (strcmp(x->name, y->name) || strcmp(x->title, y->title) || x->nzip != y->nzip || x->nfiles != y->nfiles) return false;
    for (int i = 0; i < x->nzip; i++)
        if (strcmp(x->zip[i], y->zip[i])) return false;
    for (int i = 0; i < x->nfiles; i++) {
        const as1_file_t *f = &a->file[x->first + i], *g = &b->file[y->first + i];
        if (strcmp(f->name, g->name) || f->crc != g->crc || f->size != g->size || f->naddr != g->naddr || f->opt != g->opt)
            return false;
        for (int k = 0; k < f->naddr; k++)
            if (f->addr[k] != g->addr[k]) return false;
    }
    return true;
}
