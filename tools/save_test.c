/* Host test of saves under failure (docs/SAVES.md): the real main/save.c and
 * main/savefile.c, with the core, the card writer and FatFs simulated.
 *   cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined \
 *      -I tools/save_stubs -I tools/stubs -I main tools/save_test.c main/save.c main/savefile.c \
 *      -o /tmp/save_test && /tmp/save_test
 *
 * 1. save.c: a write that fails, then Reset game (the same game registered
 *    again): the failure must still be said and the write tried again with
 *    nothing else changing; it clears only when a write succeeds. A launch
 *    of another game starts clean.
 * 2. savefile.c: a replace of NAME.SAV with a failure, or a power cut, at
 *    every one of its card operations, with an old file and with none: what
 *    a launch reads (savefile_source, read-only) and what is left after the
 *    next write's savefile_recover must be the old contents or the new, never
 *    neither and never a mix, with no NAME.TMP or NAME.BAK left; a replace
 *    that reported success must have left the new contents. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"
#include "save.h"
#include "savefile.h"

static int s_bad, s_checks;
#define CHECK(c, ...)                                  \
    do {                                               \
        s_checks++;                                    \
        if (!(c)) {                                    \
            s_bad++;                                   \
            printf("FAIL line %d: ", __LINE__);         \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

/* ---------------------------------------------------------------- the core and the card writer (for save.c) */
int64_t g_now_us;
static uint8_t s_core[64];       /* the core's mirror (0x8000+) */
static uint16_t s_cnt;           /* its game-write counter (0xA01/0xA02) */
static bool s_card_ok = true;    /* card_save_write succeeds */
static uint8_t s_card[64];       /* what the card holds */
static int s_card_writes;

int shell_version(void) { return 4; }
int shell_creg_r8(uint16_t a) { return 0; }
bool shell_creg_w8(uint16_t a, uint8_t v) { return true; }
void shell_reset_state(void) {}
bool shell_creg_read(uint16_t a, uint8_t *d, int n)
{
    if (a == 0xA01 && n == 2) return d[0] = s_cnt & 0xFF, d[1] = s_cnt >> 8, true;
    return false;
}
bool shell_creg_block_read(uint16_t a, uint8_t *d, int n)
{
    if (a != 0x8000 || n > 64) return false;
    memcpy(d, s_core, n);
    return true;
}
uint32_t ops_generation(void) { return 1; }
bool ops_session_begin(char *m, size_t n) { return true; }
void ops_session_end(void) {}
bool osd_is_open(void) { return false; }
bool state_read_sdram(uint32_t a, uint8_t *d, int n, bool paused) { return false; }
bool card_save_write(const char *rom, const uint8_t *data, int len, char *msg, size_t n)
{
    s_card_writes++;
    if (!s_card_ok) return snprintf(msg, n, "card write failed (test)"), false;
    memcpy(s_card, data, len);
    return snprintf(msg, n, "saved (test)"), true;
}

/* the menu's poll: poll, and flush when due */
static bool poll_once(void)
{
    bool due = save_poll();
    if (due) save_flush();
    return due;
}

static void test_reset_after_failure(void)
{
    const char *dd = "0:/ROMS/ARCADE/DIGDUG1.ZIP";
    memset(s_core, 0xFF, sizeof s_core);
    memset(s_card, 0xFF, sizeof s_card);
    g_now_us = 1000000;
    save_launch_arcade(dd, s_card, 64);
    CHECK(save_is_arcade() && !save_unsaved(), "fresh launch: arcade save on, nothing unsaved");
    poll_once(); /* the counter's first reading */
    /* a high score goes in */
    s_core[5] = 0x12, s_cnt++;
    poll_once();
    g_now_us += 3100000;
    s_card_ok = false;
    int w0 = s_card_writes;
    CHECK(poll_once() && s_card_writes == w0 + 1, "the write is tried 3 s after the change");
    CHECK(save_unsaved(), "a failed write is said");
    /* Reset game: the S3 tries to save first (fails again), then the same game is registered again
     * with what the card holds (the old contents); the chip keeps the score */
    CHECK(!save_final(false) || (save_flush(), true), "Reset's save first");
    save_launch_arcade(dd, s_card, 64);
    CHECK(save_unsaved(), "after Reset the failure is still said (no write has succeeded)");
    /* the card works again: the next poll tries the write with nothing else changing */
    s_card_ok = true;
    w0 = s_card_writes;
    poll_once();
    CHECK(s_card_writes == w0 + 1, "after Reset the write is tried again by itself (%d writes)", s_card_writes - w0);
    CHECK(!memcmp(s_card, s_core, 64), "the card holds the score");
    CHECK(!save_unsaved(), "the warning goes once a write succeeds");
    /* nothing to retry: another poll writes nothing */
    w0 = s_card_writes;
    g_now_us += 5000000;
    poll_once();
    CHECK(s_card_writes == w0, "no write without a change");
    /* a failure, then another game: that game starts clean */
    s_core[6] = 0x34, s_cnt++;
    poll_once();
    g_now_us += 3100000;
    s_card_ok = false;
    poll_once();
    CHECK(save_unsaved(), "failed again");
    s_card_ok = true;
    save_launch_arcade("0:/ROMS/ARCADE/OTHER.ZIP", s_card, 64);
    CHECK(!save_unsaved(), "another game's launch starts without the old game's failure");
}

/* ---------------------------------------------------------------- an in-memory FatFs with faults (for savefile.c) */
typedef struct { char name[64]; uint8_t d[64]; UINT n; bool used; } mfile_t;
static mfile_t s_fs[8];
static int s_ops, s_fail_at = -1, s_cut_at = -1; /* the op that fails; from this op on all fail (a power cut) */
static mfile_t *s_open_f;

static bool fault(void)
{
    int k = s_ops++;
    return k == s_fail_at || (s_cut_at >= 0 && k >= s_cut_at);
}
static mfile_t *find(const char *p)
{
    for (int i = 0; i < 8; i++)
        if (s_fs[i].used && !strcmp(s_fs[i].name, p)) return &s_fs[i];
    return NULL;
}
static mfile_t *make(const char *p)
{
    mfile_t *f = find(p);
    for (int i = 0; !f && i < 8; i++)
        if (!s_fs[i].used) f = &s_fs[i];
    f->used = true, f->n = 0;
    snprintf(f->name, sizeof f->name, "%s", p);
    return f;
}
FRESULT f_stat(const char *p, FILINFO *fi)
{
    if (fault()) return FR_DISK_ERR;
    mfile_t *f = find(p);
    if (!f) return FR_NO_FILE;
    fi->fsize = f->n;
    return FR_OK;
}
FRESULT f_open(FIL *fp, const char *p, BYTE m)
{
    if (fault()) return FR_DISK_ERR;
    if (m & FA_CREATE_ALWAYS) s_open_f = make(p);
    else if (!(s_open_f = find(p))) return FR_NO_FILE;
    return FR_OK;
}
FRESULT f_write(FIL *fp, const void *b, UINT n, UINT *w)
{
    *w = 0;
    if (fault()) return FR_DISK_ERR;
    UINT half = n / 2; /* written in two steps: a cut between them leaves a partly written file */
    memcpy(s_open_f->d, b, half);
    s_open_f->n = half;
    if (fault()) return *w = half, FR_DISK_ERR;
    memcpy(s_open_f->d + half, (const uint8_t *)b + half, n - half);
    s_open_f->n = n;
    *w = n;
    return FR_OK;
}
FRESULT f_read(FIL *fp, void *b, UINT n, UINT *got)
{
    if (fault()) return FR_DISK_ERR;
    *got = n < s_open_f->n ? n : s_open_f->n;
    memcpy(b, s_open_f->d, *got);
    return FR_OK;
}
FRESULT f_close(FIL *fp) { return fault() ? FR_DISK_ERR : FR_OK; }
FRESULT f_rename(const char *a, const char *b)
{
    if (fault()) return FR_DISK_ERR;
    mfile_t *f = find(a);
    if (!f) return FR_NO_FILE;
    if (find(b)) return FR_EXIST;
    snprintf(f->name, sizeof f->name, "%s", b);
    return FR_OK;
}
FRESULT f_unlink(const char *p)
{
    if (fault()) return FR_DISK_ERR;
    mfile_t *f = find(p);
    if (!f) return FR_NO_FILE;
    f->used = false;
    return FR_OK;
}

static const char *SAV = "0:/ROMS/ARCADE/SAVES/DIGDUG1.SAV";
static void fs_reset(bool with_old, const uint8_t *old)
{
    memset(s_fs, 0, sizeof s_fs);
    if (with_old) {
        mfile_t *f = make(SAV);
        memcpy(f->d, old, 64), f->n = 64;
    }
    s_ops = 0, s_fail_at = s_cut_at = -1;
}
/* 0 neither, 1 old, 2 new, 3 something else */
static int what(const char *p, const uint8_t *old, const uint8_t *nw)
{
    mfile_t *f = find(p);
    if (!f) return 0;
    if (f->n == 64 && !memcmp(f->d, old, 64)) return 1;
    if (f->n == 64 && !memcmp(f->d, nw, 64)) return 2;
    return 3;
}

static void test_replace_faults(void)
{
    uint8_t old[64], nw[64];
    memset(old, 0x11, 64), memset(nw, 0x22, 64);
    /* how many card operations one replace makes */
    fs_reset(true, old);
    savefile_replace(SAV, nw, 64);
    int nops = s_ops;
    CHECK(what(SAV, old, nw) == 2 && !find("0:/ROMS/ARCADE/SAVES/DIGDUG1.TMP") && !find("0:/ROMS/ARCADE/SAVES/DIGDUG1.BAK"),
          "a clean replace leaves the new file only");
    int cases = 0;
    for (int with_old = 0; with_old < 2; with_old++)
        for (int cut = 0; cut < 2; cut++)
            for (int k = 0; k <= nops; k++) {
                fs_reset(with_old, old);
                if (cut) s_cut_at = k;
                else s_fail_at = k;
                FRESULT r = savefile_replace(SAV, nw, 64);
                s_fail_at = s_cut_at = -1; /* power back / the fault gone */
                cases++;
                char src[300];
                bool found = savefile_source(SAV, src, sizeof src);
                int w = found ? what(src, old, nw) : 0;
                const char *how = cut ? "power cut" : "failure";
                if (with_old) CHECK(w == 1 || w == 2, "%s at op %d: the launch reads %d (1 old, 2 new) from %s", how, k, w, found ? src : "nothing");
                else CHECK(w == 0 || w == 2, "%s at op %d, no old file: the launch reads %d", how, k, w);
                if (r == FR_OK) CHECK(w == 2, "%s at op %d: success reported, the launch reads %d", how, k, w);
                if (r != FR_OK && !cut && with_old) CHECK(w == 1, "%s at op %d: failure reported, the old save must stay (%d)", how, k, w);
                /* the next write's recover */
                savefile_recover(SAV);
                int w2 = what(SAV, old, nw);
                CHECK(w2 == w, "%s at op %d: recover changed the save (%d -> %d)", how, k, w, w2);
                CHECK(!find("0:/ROMS/ARCADE/SAVES/DIGDUG1.TMP") && !find("0:/ROMS/ARCADE/SAVES/DIGDUG1.BAK"),
                      "%s at op %d: TMP or BAK left after recover", how, k);
                /* and a following replace works */
                CHECK(savefile_replace(SAV, nw, 64) == FR_OK && what(SAV, old, nw) == 2, "%s at op %d: the next replace", how, k);
            }
    printf("savefile: %d card operations a replace, %d fault cases\n", nops, cases);
}

int main(void)
{
    test_reset_after_failure();
    test_replace_faults();
    printf("%s: %d checks, %d failed\n", s_bad ? "FAIL" : "PASS", s_checks, s_bad);
    return s_bad != 0;
}
