/* Host test of system ROMs (docs/CORE_PROTOCOL.md, "System ROMs"):
 * main/sysrom.c (descriptor parser, hidden folders), main/sysflow.c (the
 * check before a launch) and main/rominfo.c's ROM-folder list.
 *   cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -I tools/stubs -I main \
 *      tools/sysrom_test.c main/sysrom.c main/sysflow.c main/rominfo.c main/library.c -o /tmp/sysrom_test && /tmp/sysrom_test
 * Cases:
 * - folders: the web page's ROM-folder list is cached; the CoCo's
 *   descriptor is learned at its first launch (storage_sys_put); SYSTEM
 *   leaves the list without a refresh, its cartridges stay.
 * - first start: CoCo loaded just to read its descriptor, a ROM missing:
 *   the launch is refused with the file named, and the menu core is put
 *   back so the failed-launch screen can show (root list and web page);
 *   no reload when the menu core is still there; no check without a kept
 *   descriptor.
 * - the parser: the CoCo's descriptor, no descriptor, and every broken line.
 * - hidden folders: case, volume and slashes. */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_rom_crc.h"
#include "ff.h"
#include "storage.h"
#include "sysflow.h"
#include "sysrom.h"
#include "library.h"
#include "ops.h"

int rominfo_folders(const char **out, bool refresh, char *msg, size_t n);

static int fails;
#define CHECK(c, what)                    \
    do {                                  \
        if (!(c)) {                       \
            printf("FAIL: %s\n", what);   \
            fails++;                      \
        }                                 \
    } while (0)

/* ---- a card (volume 0): a tiny in-memory FatFs for rominfo's folder walk */
static const char *tree[] = {"0:/ROMS/", "0:/ROMS/COCO2/", "0:/ROMS/COCO2/GAME.CCC", "0:/ROMS/COCO2/SYSTEM/",
                             "0:/ROMS/COCO2/SYSTEM/BAS12.ROM", "0:/ROMS/COCO2/SYSTEM/EXTBAS11.ROM", 0};
static int n_walks;
/* volume 1 is an absent partition (FatFs: FR_NO_FILESYSTEM); the library
 * test injects errors at mounting each volume and at N:/ROMS */
static FRESULT inj_mount0 = FR_OK, inj_mount1 = FR_NO_FILESYSTEM, inj_roms = FR_OK;
FRESULT f_mount(FATFS *fs, const char *p, BYTE o)
{
    if (!fs) return FR_OK; /* unmount */
    return p[0] == '0' ? inj_mount0 : inj_mount1;
}
FRESULT f_opendir(FF_DIR *d, const char *p)
{
    snprintf(d->path, sizeof d->path, "%s%s", p, p[strlen(p) - 1] == '/' ? "" : "/");
    d->at = 0;
    if (!strcmp(d->path, "0:/")) n_walks++;
    return FR_OK;
}
FRESULT f_readdir(FF_DIR *d, FILINFO *fi)
{
    fi->fname[0] = 0;
    size_t pl = strlen(d->path);
    for (int i = d->at; tree[i]; i++) {
        const char *t = tree[i];
        if (strncmp(t, d->path, pl) || !t[pl]) continue;
        const char *rest = t + pl, *sl = strchr(rest, '/');
        if (sl && sl[1]) continue; /* deeper */
        snprintf(fi->fname, sizeof fi->fname, "%.*s", sl ? (int)(sl - rest) : (int)strlen(rest), rest);
        fi->fattrib = sl ? AM_DIR : 0;
        fi->fsize = 8192;
        d->at = i + 1;
        return FR_OK;
    }
    d->at = 1 << 20;
    return FR_OK;
}
FRESULT f_closedir(FF_DIR *d) { return FR_OK; }
FRESULT f_open(FIL *f, const char *p, BYTE m) { return FR_NO_FILE; }
FRESULT f_close(FIL *f) { return FR_OK; }
FRESULT f_read(FIL *f, void *b, UINT n, UINT *g) { *g = 0; return FR_OK; }
FRESULT f_write(FIL *f, const void *b, UINT n, UINT *w) { *w = 0; return FR_DENIED; }
FRESULT f_lseek(FIL *f, FSIZE_t o) { return FR_OK; }
FRESULT f_mkdir(const char *p) { return FR_DENIED; }
FRESULT f_rename(const char *a, const char *b) { return FR_DENIED; }
FRESULT f_unlink(const char *p) { return FR_DENIED; }
FRESULT f_stat(const char *p, FILINFO *fi)
{
    if (strcmp(p, "0:/ROMS")) return FR_NO_FILE;
    fi->fattrib = AM_DIR;
    return inj_roms;
}
uint32_t esp_rom_crc32_le(uint32_t c, const uint8_t *b, size_t n)
{
    c = ~c;
    while (n--) {
        c ^= *b++;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}
bool card_begin(char *m, size_t n) { return true; }
bool card_begin_for(ops_user_t user, char *m, size_t n) { return card_begin(m,n); }
FRESULT savefile_replace(const char *file, const uint8_t *data, UINT len) { return FR_DENIED; }
void card_end(void) {}
void card_write_enable(bool on) {}
const char *card_fr_str(int r) { return "?"; }
bool sd_stream(uint32_t a, uint32_t b, uint32_t c) { return false; }
int shell_version(void) { return 4; }
int shell_creg_r8(uint16_t a) { return -1; }
bool shell_creg_block_read(uint16_t a, uint8_t *d, int n) { return false; }
bool shell_stream_to_core(uint32_t a, const uint8_t *s, int n) { return false; }
bool gfx_window(int row, int stride) { return false; }
bool gfx_slot(int k, int row, int x, int y, int src_w, int dw, int h, bool key0) { return false; }
bool gfx_slot_off(int k) { return false; }

/* ---- stored cores: core 4 (CoCo) opens ccc,rom; its descriptor is kept once learned */
static int learned;
static const char *coco =
    "SR1\nROMS/COCO2/SYSTEM/BAS12.ROM=8192@200000\nROMS/COCO2/SYSTEM/EXTBAS11.ROM=8192@210000\n";
bool storage_meta_get(int id, core_meta_t *m)
{
    memset(m, 0, sizeof *m);
    if (id != 4) return false;
    strcpy(m->types, "ccc,rom");
    return true;
}
bool storage_sys_get(int id, uint8_t *d)
{
    if (id != 4 || !learned) return false;
    memset(d, 0, SYSROM_DESC_LEN);
    memcpy(d, coco, strlen(coco));
    return true;
}
uint32_t storage_gen(void) { return 7; }
static void storage_sys_put_coco(void) /* what storage_sys_put does when the kept copy changes */
{
    learned = 1;
    sysrom_hidden_drop();
}

static int listed(const char *list, const char *dir)
{
    for (const char *p = list, *e; *p && (e = strchr(p, '\n')); p = e + 1)
        if ((size_t)(e - p) == strlen(dir) && !strncasecmp(p, dir, e - p)) return 1;
    return 0;
}

static void test_folders(void)
{
    const char *list;
    char msg[160];
    int n = rominfo_folders(&list, false, msg, sizeof msg);
    CHECK(n == 2 && listed(list, "0:/ROMS/COCO2") && listed(list, "0:/ROMS/COCO2/SYSTEM"), "folders: both listed before");
    rominfo_folders(&list, false, msg, sizeof msg);
    CHECK(n_walks == 1, "folders: second call from the cache");
    storage_sys_put_coco(); /* the CoCo's first launch */
    n = rominfo_folders(&list, false, msg, sizeof msg);
    CHECK(n_walks == 2, "folders: the cache was dropped");
    CHECK(n == 1 && listed(list, "0:/ROMS/COCO2") && !listed(list, "0:/ROMS/COCO2/SYSTEM"),
          "folders: SYSTEM gone, cartridges stay");
    n = rominfo_folders(&list, false, msg, sizeof msg);
    CHECK(n_walks == 2 && n == 1, "folders: cached again");
}

/* ---- the check before a launch, with a simulated board */
static int kept_ok, check_ok, running, n_check, n_load;
static const char *reason = "Missing ROMS/COCO2/SYSTEM/BAS12.ROM";
static bool f_kept(int id, uint8_t *d) { return kept_ok; }
static bool f_check(const uint8_t *d, const char *p, char *m, size_t n)
{
    n_check++;
    if (!check_ok) snprintf(m, n, "%s", reason);
    return check_ok;
}
static int f_running(void) { return running; }
static bool f_load(void)
{
    n_load++;
    running = SYSFLOW_MENU_CORE_ID;
    return true;
}
static const sysflow_ops_t flow_ops = {f_kept, f_check, f_running, f_load};
static bool flow(int k, int c, int r, bool *back, char *msg)
{
    kept_ok = k, check_ok = c, running = r, n_check = n_load = 0;
    return sysflow_precheck(&flow_ops, 4, "", msg, 120, back);
}

static void test_first_start(void)
{
    char msg[120];
    bool back;
    /* root list (or web page) first start: CoCo (0x04) on the FPGA, its descriptor now kept, BAS12 missing */
    bool ok = flow(1, 0, 0x04, &back, msg);
    CHECK(!ok, "first start: refused");
    CHECK(!strcmp(msg, reason), "first start: the reason names the file");
    CHECK(n_load == 1 && back && running == SYSFLOW_MENU_CORE_ID, "first start: menu core back for the screen");
    ok = flow(1, 0, -1, &back, msg);
    CHECK(!ok && n_load == 1 && back, "unknown running core: menu core loaded");
    ok = flow(1, 0, SYSFLOW_MENU_CORE_ID, &back, msg);
    CHECK(!ok && n_load == 0 && !back, "from the browser: menu core still there, not reloaded");
    ok = flow(1, 1, 0x04, &back, msg);
    CHECK(ok && n_load == 0 && !back, "ROMs present: launch goes on");
    ok = flow(0, 0, SYSFLOW_MENU_CORE_ID, &back, msg);
    CHECK(ok && n_check == 0 && n_load == 0, "no kept descriptor: no check");
}

/* ---- the parser and hidden folders */
static int parse(const char *t)
{
    uint8_t b[SYSROM_DESC_LEN] = {0};
    sysrom_t r[SYSROM_MAX];
    memcpy(b, t, strlen(t));
    return sysrom_parse(b, sizeof b, r, SYSROM_MAX);
}
#define EQ(x, w)                                                   \
    do {                                                           \
        int v_ = (x);                                              \
        if (v_ != (w)) {                                           \
            printf("FAIL: %s = %d, want %d\n", #x, v_, (int)(w));  \
            fails++;                                               \
        }                                                          \
    } while (0)

static void test_parser(void)
{
    uint8_t b[SYSROM_DESC_LEN] = {0};
    sysrom_t r[SYSROM_MAX];
    memcpy(b, coco, strlen(coco));
    EQ(sysrom_parse(b, sizeof b, r, SYSROM_MAX), 2);
    CHECK(!strcmp(r[0].path, "ROMS/COCO2/SYSTEM/BAS12.ROM") && r[0].size == 8192 && r[0].addr == 0x200000 &&
              !strcmp(r[1].path, "ROMS/COCO2/SYSTEM/EXTBAS11.ROM") && r[1].addr == 0x210000,
          "parser: CoCo fields");
    EQ(parse(""), 0);
    EQ(parse("TO1\nA=B,C\n"), 0);
    EQ(parse("SR1\n"), 0);
    EQ(parse("SR1\nA/B.ROM=8192@200000"), -1);     /* no final newline */
    EQ(parse("SR1\nB.ROM=8192@200000\n"), -1);     /* not in a folder */
    EQ(parse("SR1\n/A/B.ROM=8192@200000\n"), -1);  /* absolute */
    EQ(parse("SR1\nA/../B.ROM=8192@200000\n"), -1);
    EQ(parse("SR1\n0:/A/B.ROM=8192@200000\n"), -1);
    EQ(parse("SR1\nA/B.ROM=8192@1FFFFF\n"), -1);   /* below the region */
    EQ(parse("SR1\nA/B.ROM=8192@3FF000\n"), -1);   /* past its end */
    EQ(parse("SR1\nA/B.ROM=4096@3FF000\n"), 1);    /* to the end exactly */
    EQ(parse("SR1\nA/B.ROM=0@200000\n"), -1);
    EQ(parse("SR1\nA/B.ROM=-5@200000\n"), -1);
    EQ(parse("SR1\nA/B.ROM=8x@200000\n"), -1);
    EQ(parse("SR1\nA/B.ROM=8192@20000g\n"), -1);
    EQ(parse("SR1\nA/B.ROM=8192200000\n"), -1);
    EQ(parse("SR1\n=8192@200000\n"), -1);
    EQ(parse("SR1\nA/1=1@200000\nA/2=1@200001\nA/3=1@200002\nA/4=1@200003\nA/5=1@200004\n"), -1); /* over the max */
    EQ(sysrom_hidden_dir("0:/ROMS/COCO2/SYSTEM"), 1);
    EQ(sysrom_hidden_dir("1:/roms/coco2/system/"), 1);
    EQ(sysrom_hidden_dir("0://ROMS/COCO2/SYSTEM"), 1);
    EQ(sysrom_hidden_dir("0:/ROMS/COCO2"), 0);
    EQ(sysrom_hidden_dir("0:/ROMS/COCO2/SYSTEMS"), 0);
    EQ(sysrom_hidden_dir("0:/ROMS/COCO2/SYSTEM/X"), 0);
    EQ(sysrom_hidden_dir("ROMS/COCO2/SYSTEM"), 0);
}

/* the library read (rominfo_library_build): an absent partition or ROMS
 * folder is fine, a read error at mounting or at ROMS fails it */
static void test_library(void)
{
    library_t l = {0};
    char msg[120];
    int n = rominfo_library_build(&l, msg, sizeof msg);
    CHECK(n == 1 && l.n == 1 && !strcmp(l.g[0].ri.file, "GAME.CCC"), "library: one cartridge, volume 1 absent");
    inj_mount0 = FR_DISK_ERR;
    CHECK(rominfo_library_build(&l, msg, sizeof msg) < 0 && l.n == 0 && strstr(msg, "error 1 in 0:"),
          "library: volume 0 mount error fails, named");
    inj_mount0 = FR_NO_FILESYSTEM;
    CHECK(rominfo_library_build(&l, msg, sizeof msg) < 0, "library: no readable volume fails");
    inj_mount0 = FR_OK, inj_mount1 = FR_NOT_READY;
    CHECK(rominfo_library_build(&l, msg, sizeof msg) < 0, "library: volume 1 read error fails");
    inj_mount1 = FR_NO_FILESYSTEM, inj_roms = FR_DISK_ERR;
    CHECK(rominfo_library_build(&l, msg, sizeof msg) < 0 && l.n == 0, "library: ROMS stat error fails");
    inj_roms = FR_NO_FILE;
    n = rominfo_library_build(&l, msg, sizeof msg);
    CHECK(n == 0 && strstr(msg, "no ROMS folder"), "library: no ROMS folder is fine");
    inj_roms = FR_OK;
    CHECK(rominfo_library_build(&l, msg, sizeof msg) == 1, "library: readable again");
}

int main(void)
{
    test_folders(); /* first: the descriptor isn't kept yet */
    test_first_start();
    test_parser();
    test_library(); /* last: after test_folders the CoCo's SYSTEM folder is hidden */
    printf(fails ? "FAILED: %d\n" : "PASS\n", fails);
    return fails != 0;
}
