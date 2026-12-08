/* Host test of save-state format 3 (main/state3.c): the descriptor checks
 * and a load's checks before it touches the core; the preview handshake
 * (main/statepv.c) against a simulated core.
 *   cc -std=c11 -Wall -Wextra -fsanitize=address,undefined -I main \
 *      tools/state3_test.c main/state3.c main/statepv.c -o /tmp/state3_test && /tmp/state3_test
 * Prints each case; exits 1 if any case goes the wrong way. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "state3.h"
#include "statepv.h"
#include "storage.h"

static int fails;

static void expect(const char *name, bool got, bool want, const char *why)
{
    printf("%-52s %s%s%s\n", name, got ? "accepted" : "refused", got ? "" : ": ", got ? "" : why);
    if (got != want) {
        printf("  FAIL: should be %s\n", want ? "accepted" : "refused");
        fails++;
    }
}

/* the Atari 2600 core's descriptor (src/a26_machine.vhd): chain 136 bytes
 * at 0x1000, RAMs 2176 bytes at 0x2000 */
static void atari_desc(uint8_t *d)
{
    static const uint8_t a[24] = {'T', 'L', 'S', 'D', 1, 2, 24, 0, 1, 0, 0x00, 0x10, 136, 0, 0, 0, 2, 0, 0x00, 0x20, 0x80, 0x08, 0, 0};
    memset(d, 0, ST3_DESC_LEN);
    memcpy(d, a, sizeof a);
}

/* the same with version 2 and the preview entry (src/a26_machine.vhd) */
static void atari_desc2(uint8_t *d)
{
    static const uint8_t a[48] = {'T', 'L', 'S', 'D', 2, 4, 48, 0, 1, 0, 0x00, 0x10, 136, 0, 0, 0, 2, 0, 0x00, 0x20, 0x80, 0x08, 0, 0,
                                  3, 0, 0x00, 0x40, 0x00, 0x96, 0, 0, 160, 0, 240, 0, 0x00, 0x00, 0x50, 7,
                                  4, 0, 0x00, 0x38, 0x00, 0x02, 0, 0};
    memset(d, 0, ST3_DESC_LEN);
    memcpy(d, a, sizeof a);
}

static bool parse(uint8_t *d, int bits, st3_eng_t *e, char *why)
{
    memset(e, 0, sizeof *e);
    e->core_id = 3, e->ver = 1, e->crc = 0x12345678, e->len = 4096, e->bs = 0, e->sc = 0;
    return st3_parse_desc(d, bits, e, why, 120);
}

/* ---- a simulated core: a26_video's preview controller, as far as the S3
 * sees it. Commands answer at once; what waits for a frame boundary takes
 * `lag` polls. Any write to 0xD12 clears `dropped`. */
static struct {
    int pinned, acquiring, disp, settle, rel, dropped; /* disp: 0 D, 1 to P, 2 P, 3 to D */
    int t, lag, never;                                 /* never: acquire never completes */
    int last_cmd, cmds;
} core;
static void core_tick(void)
{
    if (++core.t < core.lag) return;
    core.t = 0;
    if (core.acquiring && !core.never) core.acquiring = 0, core.pinned = 1, core.disp = 0;
    if (core.disp == 1) core.disp = 2;
    if (core.disp == 3) core.disp = 0, core.settle = 1;
    else if (core.settle) core.settle = 0;
    if (core.rel && (core.disp == 1 || core.disp == 2)) core.disp = 3; /* release goes back to D first (a26_video) */
    else if (core.rel && core.disp == 0 && !core.settle) core.rel = 0, core.pinned = 0, core.acquiring = 0;
}
static int sim_rd8(unsigned a)
{
    core_tick();
    if (a != R_PV_ST) return 0;
    int writable = core.pinned && core.disp == 0 && !core.settle;
    return core.acquiring | core.pinned << 1 | (core.disp == 2) << 2 | (core.disp == 1 || core.disp == 3 || core.rel) << 3 |
           writable << 4 | core.dropped << 5;
}
static bool sim_wr8(unsigned a, unsigned v)
{
    if (a != R_PV_CTL) return true;
    core.dropped = 0, core.last_cmd = (int)v, core.cmds++;
    if (v == 0 && (core.pinned || core.acquiring)) { core.rel = 1; if (!core.pinned) core.acquiring = 0; }
    if (v == 1 && !core.pinned) core.acquiring = 1;
    if (v == 2 && core.pinned && (core.disp == 1 || core.disp == 2)) core.disp = 3;
    if (v == 3 && core.pinned && core.disp == 0 && !core.settle) core.disp = 1;
    return true;
}
static void sim_pause(void) { core_tick(); }

int main(void)
{
    uint8_t d[ST3_DESC_LEN];
    st3_eng_t e;
    char why[120] = "";

    /* descriptors */
    atari_desc(d);
    expect("descriptor: Atari", parse(d, 1084, &e, why), true, why);
    if (e.sectors != 7) printf("  FAIL: %u sectors, want 7\n", (unsigned)e.sectors), fails++;
    atari_desc(d); d[0] = 'X';
    expect("descriptor: bad magic", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[4] = 3;
    expect("descriptor: version 3", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[5] = 0; d[6] = 8;
    expect("descriptor: no regions", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[5] = 6; d[6] = 56;
    expect("descriptor: 6 regions", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[6] = 25;
    expect("descriptor: total length wrong", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[16] = 3;
    expect("descriptor: unknown kind", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[17] = 0x01;
    expect("descriptor: unknown flags", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[18] = 0x80; d[19] = 0x10; /* RAM window at 0x1080: overlaps the chain */
    expect("descriptor: regions overlap", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[18] = 0x00; d[19] = 0xF8; d[22] = 0x01; /* 0xF800 + 0x10880 */
    expect("descriptor: region past 0xFFFF", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[18] = 0x00; d[19] = 0x0C; /* 0xC00 + 2176: over 0xD00-0xDFF */
    expect("descriptor: region over the engine registers", parse(d, 1084, &e, why), false, why);
    atari_desc(d);
    expect("descriptor: chain length mismatch", parse(d, 1100, &e, why), false, why);
    atari_desc(d); d[16] = 1;
    expect("descriptor: two chains", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[8] = 2;
    expect("descriptor: no chain", parse(d, 1084, &e, why), false, why);
    atari_desc(d); d[20] = 0; d[21] = 0; d[22] = 0x02; /* 128 KB window */
    expect("descriptor: region too long", parse(d, 1084, &e, why), false, why);
    atari_desc2(d);
    expect("descriptor v2: Atari with preview", parse(d, 1084, &e, why) && e.has_pv && e.nreg == 2 && e.sectors == 7 &&
           e.pv_width == 160 && e.pv_rows == 240 && e.pv_stream == 0x500000 && e.pv_bits == 7 && e.pal_addr == 0x3800 &&
           e.pal_len == 512, true, why);
    atari_desc2(d); d[4] = 1;
    expect("descriptor v1 with a preview entry", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[6] = 47;
    expect("descriptor v2: total length wrong", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[32] = 150;
    expect("descriptor v2: preview length != width x rows", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[38] = 0x00;  /* stream 0x000000: the ROM loader's */
    expect("descriptor v2: preview stream address in the ROM area", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[26] = 0x00; d[27] = 0x20;  /* preview window on the RAM window */
    expect("descriptor v2: preview overlaps a region", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[39] = 0;
    expect("descriptor v2: preview index bits 0", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[5] = 3; d[6] = 40;
    expect("descriptor v2: preview without its palette", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[44] = 0x00; d[45] = 0x01;
    expect("descriptor v2: palette the wrong size", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[42] = 0x00; d[43] = 0x40;
    expect("descriptor v2: palette over the preview window", parse(d, 1084, &e, why), false, why);
    atari_desc2(d); d[25] = 1;
    expect("descriptor v2: preview flags", parse(d, 1084, &e, why), false, why);

    /* files: a good one, then each damage */
    atari_desc(d);
    parse(d, 1084, &e, why);
    uint32_t size = e.sectors * 512;
    uint8_t *f = calloc(1, size), *g = malloc(size);
    for (uint32_t i = 512; i < size; i++) f[i] = (uint8_t)(i * 7 + (i >> 9));
    st3_hdr_t *h = (st3_hdr_t *)f;
    st3_fill(h, &e, f);
    snprintf(h->h.rom, sizeof h->h.rom, "TEST.A26");
    expect("file: good", st3_check(f, size, size, &e, why, sizeof why), true, why);
    expect("file: plausible (slot list)", st3_plausible(h, size), true, "");

#define DAMAGE(name, stmt, want)                                         \
    do {                                                                 \
        memcpy(g, f, size);                                              \
        st3_hdr_t *k = (st3_hdr_t *)g;                                   \
        (void)k;                                                         \
        stmt;                                                            \
        expect(name, st3_check(g, size, size, &e, why, sizeof why), want, why); \
    } while (0)
    DAMAGE("file: RAM payload bit flipped", g[3 * 512 + 100] ^= 0x10, false);
    DAMAGE("file: chain payload bit flipped", g[512 + 5] ^= 0x01, false);
    DAMAGE("file: last RAM byte flipped", g[2 * 512 + 2175] ^= 0x80, false);
    DAMAGE("file: padding after a region changed", g[512 + 200] ^= 0xFF, true); /* not state */
    DAMAGE("file: region flags differ", k->reg[1].flags = 1, false);
    DAMAGE("file: region address differs", k->reg[1].addr = 0x2100, false);
    DAMAGE("file: region sector differs", k->reg[1].sector = 3, false);
    DAMAGE("file: region count differs", k->nreg = 1, false);
    DAMAGE("file: other ROM (CRC)", k->h.info ^= 1, false);
    DAMAGE("file: other ROM length", k->h.rom_size = 8192, false);
    DAMAGE("file: other cartridge type", k->bs = 7, false);
    DAMAGE("file: Superchip differs", k->sc = 1, false);
    DAMAGE("file: other core", k->core_id = 4, false);
    DAMAGE("file: other engine version", k->h.core_ver = 2, false);
    DAMAGE("file: other chain length", k->h.bits = 1085, false);
    DAMAGE("file: format 2", k->h.format = 2, false);
    DAMAGE("file: bad magic", k->h.magic[0] = 'X', false);
    DAMAGE("file: checksum field changed", k->sum ^= 1, false);
    expect("file: cut short (file size)", st3_check(f, size, size - 1, &e, why, sizeof why), false, why);
    expect("file: cut short (read)", st3_check(f, size - 512, size, &e, why, sizeof why), false, why);
    expect("file: header only", st3_check(f, 100, 100, &e, why, sizeof why), false, why);
    expect("file: not plausible when cut short", st3_plausible(h, size - 512), false, "");
    free(f);
    free(g);

    /* an old file (header version 0, 7 sectors) under the v2 core: loads */
    {
        st3_eng_t e1, e2;
        atari_desc(d); parse(d, 1084, &e1, why);
        atari_desc2(d); parse(d, 1084, &e2, why);
        uint32_t sz = e1.sectors * 512;
        uint8_t *o = calloc(1, sz);
        for (uint32_t i = 512; i < sz; i++) o[i] = (uint8_t)(i * 13);
        st3_fill((st3_hdr_t *)o, &e1, o);
        ((st3_hdr_t *)o)->hver = 0;  /* as written before previews */
        expect("old 7-sector file under the v2 core", st3_check(o, sz, sz, &e2, why, sizeof why), true, why);
        expect("old file: preview unavailable", st3_preview_ok(o, sz, sz, &e2, why, sizeof why), false, why);
        free(o);

        /* a v2 file with a 200-row preview */
        int rows = 200;
        uint32_t fs = st3_sectors_with(&e2, rows) * 512;
        uint8_t *v = calloc(1, fs), *w = malloc(fs);
        for (uint32_t i = 512; i < e2.sectors * 512; i++) v[i] = (uint8_t)(i * 7);
        for (int i = 0; i < 512; i++) v[e2.sectors * 512 + i] = (uint8_t)(i * 5);                  /* palette */
        for (int i = 0; i < 160 * rows; i++) v[(e2.sectors + 1) * 512 + i] = (uint8_t)((i / 160 + i % 160) & 0x7F);
        st3_hdr_t *vh = (st3_hdr_t *)v;
        st3_fill(vh, &e2, v);
        st3_fill_preview(vh, &e2, rows, v);
        expect("v2 file: loads", st3_check(v, fs, fs, &e2, why, sizeof why), true, why);
        expect("v2 file: preview good", st3_preview_ok(v, fs, fs, &e2, why, sizeof why), true, why);
        expect("v2 file: preview good in the browser (no core)", st3_preview_ok(v, fs, fs, NULL, why, sizeof why), true, why);
#define PV(name, stmt, want_pv, want_load)                                                                 \
    do {                                                                                                  \
        memcpy(w, v, fs);                                                                                 \
        st3_hdr_t *k = (st3_hdr_t *)w;                                                                    \
        (void)k;                                                                                          \
        stmt;                                                                                             \
        expect(name, st3_preview_ok(w, fs, fs, &e2, why, sizeof why), want_pv, why);                      \
        expect("  ... and the state still loads", st3_check(w, fs, fs, &e2, why, sizeof why), want_load, why); \
    } while (0)
        expect("v2 file: preview block alone good (browser)", st3_preview_meta_ok(vh, fs, why, sizeof why), true, why);
        expect("preview header version 2", vh->hver == 2, true, "");
        PV("preview: a pixel flipped (version 2 does not sum the pixels)", w[(e2.sectors + 1) * 512 + 5000] ^= 1, true, true);
        PV("preview: a palette byte flipped", w[e2.sectors * 512 + 77] ^= 1, false, true);
        PV("preview: palette moved onto the pixels", k->pv.pal_sector = k->pv.sector + 3, false, true);
        PV("preview: palette length changed", k->pv.pal_len = 256, false, true);
        PV("preview: rows changed (metadata)", k->pv.rows = 199, false, true);
        PV("preview: index bits changed (metadata)", k->pv.bits = 6, false, true);
        PV("preview: width changed", k->pv.width = 159, false, true);
        PV("preview: sector moved", k->pv.sector = 9, false, true);
        PV("preview: not present", k->pv.present = 0, false, true);
        PV("preview: sum field changed", k->pv.sum ^= 1, false, true);
        expect("preview: file cut short", st3_preview_ok(v, fs - 512, fs - 512, &e2, why, sizeof why), false, why);
        expect("preview block: file cut short (browser)", st3_preview_meta_ok(vh, fs - 512, why, sizeof why), false, why);
        expect("  ... and the state still loads", st3_check(v, fs - 512, fs - 512, &e2, why, sizeof why), true, why);
        /* a header version 1 file (sum over block, pixels, palette): still good, and a pixel counts */
        {
            const st3_prev_t *p = &vh->pv;
            uint32_t c = st3_crc32(0, (const uint8_t *)p, 20);
            c = st3_crc32(c, v + p->sector * 512, p->len);
            c = st3_crc32(c, v + p->pal_sector * 512, p->pal_len);
            memcpy(w, v, fs);
            ((st3_hdr_t *)w)->hver = 1, ((st3_hdr_t *)w)->pv.sum = c;
            expect("v1 file: preview good", st3_preview_ok(w, fs, fs, &e2, why, sizeof why), true, why);
            w[(e2.sectors + 1) * 512 + 5000] ^= 1;
            expect("v1 file: a pixel flipped", st3_preview_ok(w, fs, fs, &e2, why, sizeof why), false, why);
        }
        st3_eng_t e3 = e2; e3.pv_width = 256;
        expect("preview: another core's picture format", st3_preview_ok(v, fs, fs, &e3, why, sizeof why), false, why);
        free(v); free(w);
    }

    /* ---- the preview handshake (main/statepv.c) */
    expect("pv: no register access set up -> refused", stpv_acquire(), false, "");
    stpv_io = (stpv_io_t){sim_rd8, sim_wr8, sim_pause};
    memset(&core, 0, sizeof core); core.lag = 3;
    expect("pv: acquire", stpv_acquire() && core.pinned, true, "");
    expect("pv: show the game's frame (already shown): writable", stpv_show_game(), true, "");
    /* a failed upload leaves `dropped` set; the next upload must start clean
     * without leaving the menu: show_game always sends the command */
    core.dropped = 1;
    int before = core.cmds;
    bool sg = stpv_show_game();
    expect("pv: after a dropped upload, show_game clears it (D already shown)", sg && !core.dropped && core.cmds == before + 1, true, "");
    sim_wr8(R_PV_CTL, 3);                       /* the next upload, good: shown */
    expect("pv: the next upload is shown", stpv_wait(PV_SHOWN, PV_SHOWN), true, "");
    expect("pv: back to the game's frame from P (switch, settle, writable)", stpv_show_game() && core.disp == 0, true, "");
    sim_wr8(R_PV_CTL, 3); stpv_wait(PV_SHOWN, PV_SHOWN);
    expect("pv: release from P shown", stpv_release() && !core.pinned, true, "");
    memset(&core, 0, sizeof core); core.lag = 3; core.never = 1;
    expect("pv: acquire that never completes -> refused", stpv_acquire(), false, "");
    expect("  ... and released (no ownership left)", core.last_cmd == 0 && !core.acquiring && !core.pinned, true, "");
    memset(&core, 0, sizeof core); core.lag = 3;
    expect("pv: show_game when not acquired -> refused", stpv_show_game(), false, "");

    /* which path: from the id read in the operation's session */
    expect("path: NES core (0x02) -> format 2", st3_path(0x02) == ST3_PATH_NES, true, "");
    expect("path: Atari core (0x03) -> format 3", st3_path(0x03) == ST3_PATH_GENERIC, true, "");
    expect("path: no id (-1) -> no operation", st3_path(-1) == ST3_PATH_NONE, true, "");
    expect("path: out-of-range id -> no operation", st3_path(256) == ST3_PATH_NONE, true, "");
    /* hardware id noted after a launch */
    expect("hwid: loaded and launched, id 3 -> noted", storage_hwid_from_launch(true, true, 3) == 3, true, "");
    expect("hwid: ops_load failed (stale id 2) -> nothing", storage_hwid_from_launch(false, false, 2) >= 0, false, "not noted");
    expect("hwid: loaded, launch failed -> nothing", storage_hwid_from_launch(true, false, 3) >= 0, false, "not noted");
    expect("hwid: launched, no id -> nothing", storage_hwid_from_launch(true, true, -1) >= 0, false, "not noted");
    printf(fails ? "FAIL: %d case(s)\n" : "PASS\n", fails);
    return fails ? 1 : 0;
}
