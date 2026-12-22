/* Host test of main/storage.c's systems and main cores (docs/LIBRARY.md,
 * "Systems and their cores"): the real storage operations on a folder of
 * their own, with core files made up and metadata writes made to fail.
 *   cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -DSTORAGE_TEST -DSTORAGE_BASE='"/tmp/tlst"' \
 *      -I tools/stubs -I main tools/storage_test.c main/storage.c -o /tmp/storage_test && /tmp/storage_test
 * Failures: every metadata write fails while a folder sits where the
 * temporary file goes (fopen of it fails, as on a full or broken file
 * system); storage_test_fail_id fails one core's writes only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvs.h"
#include "esp_littlefs.h"
#include "esp_partition.h"
#include "arcade.h"
#include "storage.h"

static int s_bad, s_checks;
#define CHECK(c, ...)                                  \
    do {                                               \
        s_checks++;                                    \
        if (!(c)) {                                    \
            s_bad++;                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

/* Blank flash is the only automatic initialization path. */
static esp_partition_t part = {8192, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, false};
static int formats, mount_failure, unreadable, nonempty;
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label)
{
    CHECK(type==ESP_PARTITION_TYPE_DATA && subtype==ESP_PARTITION_SUBTYPE_ANY &&
          !strcmp(label, "cores"), "wrong partition");
    return &part;
}
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *buf, size_t n)
{
    if (unreadable && off) return ESP_FAIL;
    memset(buf, 0xff, n);
    if (nonempty && off+n==p->size) ((unsigned char *)buf)[n-1]=0;
    return ESP_OK;
}
esp_err_t esp_littlefs_format(const char *label)
{
    CHECK(!strcmp(label, "cores"), "wrong format target");
    ++formats;
    mount_failure = 0;
    return ESP_OK;
}
esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *c)
{
    CHECK(!c->format_if_mount_failed, "unconditional format");
    return mount_failure ? ESP_FAIL : ESP_OK;
}

/* ---- what storage.c needs from elsewhere */
void sysrom_hidden_drop(void) {}
uint32_t esp_rom_crc32_le(uint32_t c, const uint8_t *b, size_t n)
{
    c = ~c;
    while (n--) {
        c ^= *b++;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h) { return ESP_FAIL; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *len) { return ESP_FAIL; }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len) { return ESP_FAIL; }
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_FAIL; }
void nvs_close(nvs_handle_t h) {}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k) { return ESP_FAIL; }

extern int storage_test_fail_id;

void storage_test_cache_drop(void);

/* ---- helpers */
static void mkcore(int id, const char *name) /* a stored core file: a header and one byte */
{
    core_header_t h = {.magic = CORE_MAGIC, .data_len = 1, .comp_len = 1, .comp_format = CORE_FMT_STORED};
    snprintf(h.name, sizeof h.name, "%s", name);
    char p[64];
    snprintf(p, sizeof p, STORAGE_BASE "/%02d.tlc", id);
    FILE *f = fopen(p, "wb");
    fwrite(&h, sizeof h, 1, f);
    fputc(0, f);
    fclose(f);
    storage_test_cache_drop();
}
static void rawmeta(int id, const char *sys, unsigned rank) /* a .meta file as an older firmware left it */
{
    char p[64];
    snprintf(p, sizeof p, STORAGE_BASE "/%02d.meta", id);
    FILE *f = fopen(p, "w");
    fprintf(f, "types=nes\ndb=\nsys=%s\nmain=%u\n", sys, rank);
    fclose(f);
    storage_test_cache_drop();
}
static bool set_sys(int id, const char *sys)
{
    core_meta_t m;
    char err[200];
    storage_meta_get(id, &m);
    snprintf(m.sys, sizeof m.sys, "%s", sys);
    return storage_meta_set(id, &m, err, sizeof err);
}
static const char *sys_of(int id)
{
    static core_meta_t m;
    storage_meta_get(id, &m);
    return m.sys;
}
static const char *name_of(int id)
{
    static core_header_t h;
    return storage_header(id, &h) ? h.name : "";
}
static void fail_writes(bool on)
{
    if (on) mkdir(STORAGE_BASE "/meta.tmp", 0755);
    else rmdir(STORAGE_BASE "/meta.tmp");
}
static void fresh(void)
{
    if (system("rm -rf " STORAGE_BASE) != 0) printf("rm failed\n");
    mkdir(STORAGE_BASE, 0755);
    storage_test_cache_drop();
}
static int mains(const char *sys) /* cores the home screen lists for sys: 0 or 1 */
{
    int n = 0;
    for (int id = 0; id <= CORE_ID_MAX; id++) n += storage_is_main(id) && !strcmp(sys_of(id), sys);
    return n;
}

int main(void)
{
    fresh();
    mount_failure = unreadable = 1;
    CHECK(!storage_init() && formats==0, "read failure must not format");
    unreadable = 0; nonempty = 1;
    CHECK(!storage_init() && formats==0, "preserve last nonblank byte");
    nonempty = 0;
    CHECK(storage_init() && formats==1, "initialize blank partition");
    CHECK(storage_init() && formats==1, "remount without formatting");
    char err[200];

    /* review of 22dba2d, 1: a sole rank-0 survivor is settled; a lower-slot core joining does not take over */
    mkcore(2, "NES A"), mkcore(7, "NES B");
    CHECK(set_sys(2, "NES") && set_sys(7, "NES"), "join");
    CHECK(storage_system_core("NES") == 2, "first core main");
    CHECK(storage_delete(2), "delete the main core");
    CHECK(storage_system_core("NES") == 7, "survivor main");
    core_meta_t m;
    storage_meta_get(7, &m);
    CHECK(m.rank >= 1, "survivor settled (rank %u)", (unsigned)m.rank);
    mkcore(1, "NES C");
    CHECK(set_sys(1, "NES") && storage_system_core("NES") == 7 && mains("NES") == 1,
          "lower-slot core joining after the delete: main %d", storage_system_core("NES"));

    /* review of 22dba2d, 2: a settle that cannot be written stops the join */
    fresh();
    mkcore(2, "NES A"), mkcore(3, "NES B"), mkcore(1, "NES C");
    rawmeta(2, "NES", 1), rawmeta(3, "NES", 1); /* two main=1 files (an older scheme's failed demotion) */
    CHECK(storage_system_core("NES") == 2 && mains("NES") == 1, "tie lists one");
    storage_test_fail_id = 2; /* only the main core's write fails: core 1's own would succeed */
    CHECK(!set_sys(1, "NES"), "join refused when the main core cannot be settled");
    CHECK(!sys_of(1)[0] && storage_system_core("NES") == 2, "nothing changed: core 1 '%s', main %d", sys_of(1),
          storage_system_core("NES"));
    storage_test_fail_id = -1;
    CHECK(set_sys(1, "NES") && storage_system_core("NES") == 2 && mains("NES") == 1, "join once writable: main %d",
          storage_system_core("NES"));

    /* the same with the tie at rank 0 (Codex's case): core 1 would win it outright */
    fresh();
    mkcore(2, "NES A"), mkcore(3, "NES B"), mkcore(1, "NES C");
    rawmeta(2, "NES", 0), rawmeta(3, "NES", 0);
    storage_test_fail_id = 2;
    CHECK(!set_sys(1, "NES") && storage_system_core("NES") == 2, "rank-0 tie: join refused, main %d",
          storage_system_core("NES"));
    storage_test_fail_id = -1;
    CHECK(set_sys(1, "NES") && storage_system_core("NES") == 2, "rank-0 tie: join once writable, main %d",
          storage_system_core("NES"));

    /* a swap is refused the same way, and once settled the main build follows its core */
    fresh();
    mkcore(2, "NES A"), mkcore(3, "NES B");
    rawmeta(2, "NES", 1), rawmeta(3, "NES", 1);
    storage_test_fail_id = 2;
    CHECK(!storage_swap(2, 3) && !strcmp(name_of(2), "NES A"), "swap refused, cores where they were");
    storage_test_fail_id = -1;
    CHECK(storage_swap(2, 3) && !strcmp(name_of(3), "NES A") && storage_system_core("NES") == 3,
          "swap: NES A stays main in slot 3 (main %d)", storage_system_core("NES"));
    CHECK(storage_swap(2, 3) && storage_system_core("NES") == 2, "and back");

    /* Main: a failed write keeps the old main core */
    fail_writes(true);
    CHECK(!storage_make_default(3, err, sizeof err) && storage_system_core("NES") == 2, "failed Main: %s", err);
    fail_writes(false);
    CHECK(storage_make_default(3, err, sizeof err) && storage_system_core("NES") == 3 && mains("NES") == 1, "Main");

    /* move over the main core: the other one takes over, settled */
    fresh();
    mkcore(2, "NES A"), mkcore(4, "NES B"), mkcore(9, "Other");
    CHECK(set_sys(2, "NES") && set_sys(4, "NES"), "two cores");
    CHECK(storage_move(9, 2) && storage_system_core("NES") == 4, "main core replaced by a move: main %d",
          storage_system_core("NES"));
    storage_meta_get(4, &m);
    CHECK(m.rank >= 1, "and settled");
    mkcore(0, "NES D");
    CHECK(set_sys(0, "NES") && storage_system_core("NES") == 4, "slot 0 joining: main %d", storage_system_core("NES"));

    /* leaving a system: the one left there is settled */
    fresh();
    mkcore(2, "NES A"), mkcore(5, "NES B");
    CHECK(set_sys(2, "NES") && set_sys(5, "NES") && set_sys(2, "Famicom"), "core 2 leaves NES");
    CHECK(storage_system_core("NES") == 5 && storage_system_core("Famicom") == 2, "each system its main");
    mkcore(1, "NES C");
    CHECK(set_sys(1, "NES") && storage_system_core("NES") == 5, "a join after that: main %d", storage_system_core("NES"));
    CHECK(set_sys(5, "") && storage_system_core("NES") == 1 && mains("NES") == 1, "no system: the other one");

    /* arcade set lists (.sets): kept with the image's CRC, following the core */
    fresh();
    mkcore(3, "Pac-Man board"), mkcore(4, "Other");
    static uint8_t t[AS1_BYTES], u[AS1_BYTES];
    memset(t, 0, sizeof t);
    memcpy(t, "AS1\nset=pacman,Pac-Man\n", 24);
    char why[STORAGE_SETS_REASON];
    uint32_t g0 = storage_sets_gen();
    CHECK(storage_sets_get(3, u, why, sizeof why) == STORAGE_SETS_NONE, "nothing kept: pending");
    storage_sets_put(3, STORAGE_SETS_OK, "", t);
    CHECK(storage_sets_get(3, u, why, sizeof why) == STORAGE_SETS_OK && !memcmp(t, u, sizeof t), "kept and read back");
    CHECK(storage_sets_gen() != g0, "a change bumps the generation");
    g0 = storage_sets_gen();
    storage_sets_put(3, STORAGE_SETS_OK, "", t);
    CHECK(storage_sets_gen() == g0, "the same list again: no write");
    storage_sets_put(4, STORAGE_SETS_BAD, "no set list", NULL);
    CHECK(storage_sets_get(4, NULL, why, sizeof why) == STORAGE_SETS_BAD && !strcmp(why, "no set list"), "absent kept with its reason");
    CHECK(storage_swap(3, 4) && storage_sets_get(4, u, NULL, 0) == STORAGE_SETS_OK && !memcmp(t, u, sizeof t) &&
              storage_sets_get(3, NULL, NULL, 0) == STORAGE_SETS_BAD, "a swap: each list follows its core");
    CHECK(storage_move(4, 6) && storage_sets_get(6, u, NULL, 0) == STORAGE_SETS_OK && storage_sets_get(4, NULL, NULL, 0) == STORAGE_SETS_NONE,
          "a move: the list follows");
    {
        core_header_t h = {.magic = CORE_MAGIC, .data_len = 1, .comp_len = 1, .comp_format = CORE_FMT_STORED, .data_crc32 = 0x1234};
        snprintf(h.name, sizeof h.name, "Pac-Man board v2");
        char p[64];
        snprintf(p, sizeof p, STORAGE_BASE "/%02d.tlc", 6);
        FILE *f = fopen(p, "wb");
        fwrite(&h, sizeof h, 1, f);
        fputc(0, f);
        fclose(f);
        storage_test_cache_drop();
    }
    CHECK(storage_sets_get(6, NULL, NULL, 0) == STORAGE_SETS_NONE, "a replaced core: its old list is not used (pending again)");
    storage_sets_put(6, STORAGE_SETS_OK, "", t);
    CHECK(storage_delete(6) && storage_sets_get(6, NULL, NULL, 0) == STORAGE_SETS_NONE, "a delete takes the list");
    mkcore(6, "again");
    CHECK(storage_sets_get(6, NULL, NULL, 0) == STORAGE_SETS_NONE, "a new core in that slot: nothing kept");
    storage_sets_put(3, STORAGE_SETS_NONE, NULL, NULL);
    CHECK(storage_sets_get(3, NULL, NULL, 0) == STORAGE_SETS_NONE, "cleared");
    /* a write that fails: reported, and the kept list stays */
    CHECK(storage_sets_put(3, STORAGE_SETS_OK, "", t) && storage_sets_get(3, NULL, NULL, 0) == STORAGE_SETS_OK, "kept again");
    mkdir(STORAGE_BASE "/sets.tmp", 0755); /* the temporary file cannot be created */
    CHECK(!storage_sets_put(3, STORAGE_SETS_BAD, "x", NULL), "a failed write is reported");
    CHECK(storage_sets_get(3, u, NULL, 0) == STORAGE_SETS_OK && !memcmp(t, u, sizeof t), "the old list survives it");
    CHECK(storage_sets_put(3, STORAGE_SETS_OK, "", t), "the same list again: nothing to write, true");
    rmdir(STORAGE_BASE "/sets.tmp");
    CHECK(storage_sets_put(3, STORAGE_SETS_BAD, "x", NULL) && storage_sets_get(3, NULL, NULL, 0) == STORAGE_SETS_BAD, "writable again");


    /* Display names are metadata: preserve identity, survive moves, and reset. */
    fresh();
    mkcore(2, "Original NES"), mkcore(3, "Other");
    CHECK(set_sys(2, "NES"), "name test system");
    storage_meta_get(2, &m);
    strcpy(m.types, "nes");
    strcpy(m.db, "Nintendo");
    strcpy(m.label, "My NES & friends");
    CHECK(storage_meta_set(2, &m, err, sizeof err), "set label");
    CHECK(!strcmp(name_of(2), m.label), "header cache shows label");
    storage_test_cache_drop();
    CHECK(!strcmp(name_of(2), m.label), "label persists");
    core_header_t raw;
    FILE *original = fopen(STORAGE_BASE "/02.tlc", "rb");
    CHECK(original && fread(&raw, sizeof raw, 1, original) == 1 && !strcmp(raw.name, "Original NES"), "core file not rewritten");
    if (original) fclose(original);
    storage_meta_get(2, &m);
    CHECK(!strcmp(m.types, "nes") && !strcmp(m.db, "Nintendo") && !strcmp(m.sys, "NES") && storage_is_main(2), "associations preserved");
    storage_test_fail_id = 2;
    strcpy(m.label, "Failed name");
    CHECK(!storage_meta_set(2, &m, err, sizeof err) && !strcmp(name_of(2), "My NES & friends"), "failed rename preserves old name");
    storage_test_fail_id = -1;
    strcpy(m.label, "bad\nname");
    CHECK(!storage_meta_set(2, &m, err, sizeof err), "reject metadata injection");
    CHECK(storage_swap(2, 3) && !strcmp(name_of(3), "My NES & friends"), "label follows swap");
    CHECK(storage_move(3, 7) && !strcmp(name_of(7), "My NES & friends"), "label follows move");
    storage_meta_get(7, &m);
    m.label[0] = 0;
    CHECK(storage_meta_set(7, &m, err, sizeof err) && !strcmp(name_of(7), "Original NES"), "empty label restores original");
    fresh();
    rmdir(STORAGE_BASE);
    printf("%d checks, %d wrong\n%s\n", s_checks, s_bad, s_bad ? "FAIL" : "PASS");
    return s_bad != 0;
}
