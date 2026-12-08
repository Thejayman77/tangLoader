/* Save-state format 3: see state3.h. No hardware here. */
#include "state3.h"

#include <stdio.h>
#include <string.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool st3_parse_desc(const uint8_t *d, int bits, st3_eng_t *e, char *why, size_t n)
{
    e->nreg = 0;
    e->sectors = 0;
    e->bits = bits;
    e->has_pv = false;
    if (memcmp(d, "TLSD", 4)) return snprintf(why, n, "the core has no save states"), false;
    int ver = d[4], cnt = d[5], tot = d[6] | d[7] << 8;
    if (ver != 1 && ver != 2) return snprintf(why, n, "save-state description version %d (this firmware reads 1 and 2)", ver), false;
    if (cnt < 1 || cnt > ST3_MAX_REG + 1 || tot > ST3_DESC_LEN) return snprintf(why, n, "save-state description malformed"), false;
    if (bits < 16 || bits > 2048) return snprintf(why, n, "chain length %d out of range", bits), false;
    uint32_t sec = 1;
    int chains = 0, p = 8;
    /* every window, machine or preview, for the overlap check */
    uint32_t wa[ST3_MAX_REG + 1], wl[ST3_MAX_REG + 1];
    int nw = 0;
    for (int i = 0; i < cnt; i++) {
        if (p + 8 > tot) return snprintf(why, n, "save-state description malformed"), false;
        const uint8_t *r = d + p;
        int kind = r[0], flags = r[1];
        uint32_t addr = r[2] | r[3] << 8, len = le32(r + 4), end = addr + len;
        if (flags) return snprintf(why, n, "region %d: flags 0x%02X unknown to this firmware", i, flags), false;
        if (len < 1 || len > 0x10000 || end > 0x10000 || (addr < 0xE00 && end > 0xD00))
            return snprintf(why, n, "region %d out of bounds", i), false;
        for (int j = 0; j < nw; j++)
            if (addr < wa[j] + wl[j] && wa[j] < end) return snprintf(why, n, "regions overlap (region %d)", i), false;
        wa[nw] = addr, wl[nw] = len, nw++;
        if (kind == ST3_PREVIEW) {
            if (ver < 2 || p + 16 > tot) return snprintf(why, n, "save-state description malformed"), false;
            if (e->has_pv) return snprintf(why, n, "two preview regions"), false;
            int w = r[8] | r[9] << 8, rows = r[10] | r[11] << 8, bits = r[15];
            uint32_t st = r[12] | r[13] << 8 | (uint32_t)r[14] << 16;
            if (w < 1 || w > 256 || rows < 1 || rows > 240 || len != (uint32_t)w * rows || bits < 1 || bits > 7)
                return snprintf(why, n, "preview region malformed"), false;
            if (st < 0x100000 || st + len > 0x800000) return snprintf(why, n, "preview stream address out of bounds"), false;
            e->has_pv = true, e->pv_addr = (uint16_t)addr, e->pv_width = (uint16_t)w, e->pv_rows = (uint16_t)rows;
            e->pv_stream = st, e->pv_bits = (uint8_t)bits;
            p += 16;
            continue;
        }
        if (kind == ST3_PALETTE) {
            if (ver < 2 || e->pal_len) return snprintf(why, n, "save-state description malformed"), false;
            e->pal_addr = (uint16_t)addr, e->pal_len = (uint16_t)len;
            p += 8;
            continue;
        }
        if (kind != ST3_CHAIN && kind != ST3_WIN) return snprintf(why, n, "region %d: kind %d unknown to this firmware", i, kind), false;
        if (e->nreg == ST3_MAX_REG) return snprintf(why, n, "save-state description malformed"), false;
        st3_reg_t *g = &e->reg[e->nreg++];
        g->kind = (uint8_t)kind, g->flags = 0, g->addr = (uint16_t)addr, g->len = len, g->sector = sec;
        if (g->kind == ST3_CHAIN && (chains++ || g->len != (uint32_t)(bits + 7) / 8))
            return snprintf(why, n, "chain region does not match the chain length"), false;
        sec += (g->len + 511) / 512;
        p += 8;
    }
    if (p != tot) return snprintf(why, n, "save-state description malformed"), false;
    if (!chains) return snprintf(why, n, "no chain region"), false;
    /* a preview needs its palette: 4 bytes for each of its 2^bits colors */
    if (e->has_pv != (e->pal_len != 0) || (e->has_pv && e->pal_len != 4u << e->pv_bits))
        return snprintf(why, n, "preview palette missing or the wrong size"), false;
    e->sectors = sec;
    if (st3_sectors_with(e, e->has_pv ? e->pv_rows : 0) > ST3_MAX_SECTORS) return snprintf(why, n, "state too large"), false;
    return true;
}

uint32_t st3_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

uint32_t st3_sum(const st3_reg_t *reg, int nreg, const uint8_t *file)
{
    uint32_t c = 0;
    for (int i = 0; i < nreg; i++) c = st3_crc32(c, file + reg[i].sector * 512, reg[i].len);
    return c;
}

void st3_fill(st3_hdr_t *h, const st3_eng_t *e, const uint8_t *file)
{
    memcpy(h->h.magic, "TLST", 4);
    h->h.format = ST3_FORMAT;
    h->h.core_ver = (uint16_t)e->ver;
    h->h.bits = (uint16_t)e->bits;
    h->h.rsvd = 0;
    h->h.info = e->crc;
    h->h.rom_size = e->len;
    h->core_id = (uint8_t)e->core_id, h->bs = e->bs, h->sc = e->sc, h->nreg = (uint8_t)e->nreg;
    memset(h->reg, 0, sizeof h->reg);
    memcpy(h->reg, e->reg, sizeof(st3_reg_t) * e->nreg);
    h->sum = st3_sum(e->reg, e->nreg, file);
    h->hver = 1;
    memset(&h->pv, 0, sizeof h->pv);
}

/* file layout with a preview: the machine regions, the palette's sector,
 * then the pixels */
uint32_t st3_sectors_with(const st3_eng_t *e, int rows)
{
    return e->sectors + (rows > 0 ? 1 + ((uint32_t)e->pv_width * rows + 511) / 512 : 0);
}

/* header version 1: the block, the pixels, the palette; version 2: the block
 * and the palette (the pixels go from the core straight to the card, never
 * through the S3, so it cannot sum them without reading them back) */
static uint32_t pv_sum(int hver, const st3_prev_t *pv, const uint8_t *file)
{
    uint32_t c = st3_crc32(0, (const uint8_t *)pv, 20);
    if (hver < 2) c = st3_crc32(c, file + pv->sector * 512, pv->len);
    return st3_crc32(c, file + pv->pal_sector * 512, pv->pal_len);
}

void st3_fill_preview(st3_hdr_t *h, const st3_eng_t *e, int rows, const uint8_t *file)
{
    memset(&h->pv, 0, sizeof h->pv);
    h->hver = 2;
    if (!e->has_pv || rows < 1 || rows > e->pv_rows) return;
    st3_prev_t *v = &h->pv;
    v->present = 1, v->bits = e->pv_bits, v->width = e->pv_width, v->rows = (uint16_t)rows, v->pal_len = e->pal_len;
    v->pal_sector = e->sectors, v->sector = e->sectors + 1, v->len = (uint32_t)e->pv_width * rows;
    v->sum = pv_sum(h->hver, v, file);
}

bool st3_preview_meta_ok(const st3_hdr_t *h, uint32_t fsize, char *why, size_t n)
{
    if (memcmp(h->h.magic, "TLST", 4) || h->h.format != ST3_FORMAT) return snprintf(why, n, "not a state file"), false;
    if (h->hver < 1 || !h->pv.present) return snprintf(why, n, "no preview in this state"), false;
    const st3_prev_t *v = &h->pv;
    if (v->width < 1 || v->width > 256 || v->rows < 1 || v->rows > 240 || v->len != (uint32_t)v->width * v->rows ||
        v->bits < 1 || v->bits > 7 || v->pal_len != 4u << v->bits)
        return snprintf(why, n, "preview malformed"), false;
    uint32_t end = v->sector * 512 + v->len;
    if (v->sector < 1 || v->sector > ST3_MAX_SECTORS || v->pal_sector < 1 || v->pal_sector > ST3_MAX_SECTORS ||
        end > fsize || v->pal_sector * 512 + v->pal_len > fsize ||
        (v->pal_sector >= v->sector && v->pal_sector < v->sector + (v->len + 511) / 512))
        return snprintf(why, n, "preview cut short"), false;
    return true;
}

bool st3_preview_ok(const uint8_t *file, uint32_t have, uint32_t fsize, const st3_eng_t *e, char *why, size_t n)
{
    const st3_hdr_t *h = (const st3_hdr_t *)file;
    if (have < sizeof *h) return snprintf(why, n, "not a state file"), false;
    if (!st3_preview_meta_ok(h, fsize, why, n)) return false;
    const st3_prev_t *v = &h->pv;
    if (e && (!e->has_pv || v->bits != e->pv_bits || v->width != e->pv_width || v->rows > e->pv_rows))
        return snprintf(why, n, "preview not for this core"), false;
    if ((h->hver < 2 && v->sector * 512 + v->len > have) || v->pal_sector * 512 + v->pal_len > have)
        return snprintf(why, n, "preview cut short"), false;
    if (pv_sum(h->hver, v, file) != v->sum) return snprintf(why, n, "preview damaged (checksum)"), false;
    return true;
}


bool st3_check(const uint8_t *file, uint32_t have, uint32_t fsize, const st3_eng_t *e, char *msg, size_t n)
{
    const st3_hdr_t *h = (const st3_hdr_t *)file;
    if (have < sizeof *h || memcmp(h->h.magic, "TLST", 4)) return snprintf(msg, n, "not a state file"), false;
    if (h->h.format != ST3_FORMAT) return snprintf(msg, n, "the state is for another kind of core"), false;
    if (h->core_id != e->core_id) return snprintf(msg, n, "the state was made by another core (id %d)", h->core_id), false;
    if (h->h.core_ver != e->ver || h->h.bits != e->bits) return snprintf(msg, n, "the state was made by another build of the core"), false;
    if (h->h.info != e->crc || h->h.rom_size != e->len || h->bs != e->bs || h->sc != e->sc)
        return snprintf(msg, n, "the state is for a different game (or another cartridge type)"), false;
    if (h->nreg != e->nreg) return snprintf(msg, n, "the state's regions differ from the core's"), false;
    for (int i = 0; i < e->nreg; i++) {
        const st3_reg_t *a = &h->reg[i], *b = &e->reg[i];
        if (a->kind != b->kind || a->flags != b->flags || a->addr != b->addr || a->len != b->len || a->sector != b->sector)
            return snprintf(msg, n, "the state's regions differ from the core's"), false;
    }
    if (fsize < e->sectors * 512 || have < e->sectors * 512) return snprintf(msg, n, "the state file is cut short"), false;
    if (st3_sum(e->reg, e->nreg, file) != h->sum) return snprintf(msg, n, "the state file is damaged (checksum)"), false;
    return true;
}

bool st3_plausible(const st3_hdr_t *h, uint32_t fsize)
{
    if (memcmp(h->h.magic, "TLST", 4) || h->h.format != ST3_FORMAT || h->nreg < 1 || h->nreg > ST3_MAX_REG) return false;
    uint32_t end = 1;
    for (int i = 0; i < h->nreg; i++) {
        if (h->reg[i].sector != end || h->reg[i].len < 1 || h->reg[i].len > 0x10000) return false;
        end += (h->reg[i].len + 511) / 512;
    }
    return end <= ST3_MAX_SECTORS && fsize >= end * 512;
}

int st3_path(int core_id)
{
    if (core_id < 0 || core_id > 255) return ST3_PATH_NONE;
    return core_id == 0x02 ? ST3_PATH_NES : ST3_PATH_GENERIC;
}
