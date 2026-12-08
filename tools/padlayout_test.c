/* Host test of main/padlayout.c: which pad layout applies under which core,
 * and that saving and deleting report what was really stored
 * (docs/USB.md, "Controllers screen").
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I tools/stubs -I main tools/padlayout_test.c \
 *      main/padlayout.c -o /tmp/padlayout_test && /tmp/padlayout_test
 * Cases: the keys; automatic, default and a core's own layout; the menu core
 * never using a core's own; deleting a core's layout restoring the default
 * (or automatic) at once; switching cores; save, commit and erase failures
 * reported as failures with nothing changed; a stored entry of the wrong size
 * ignored without touching the caller's map. */
#include <stdio.h>
#include <string.h>

#include "nvs.h"
#include "padlayout.h"

/* ---- an in-memory NVS with failures on demand */
#define NK 16
static struct { char k[16]; uint8_t v[80]; size_t n; int used; } s_kv[NK];
static int fail_set, fail_commit, fail_erase, fail_open_rw;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h)
{
    (void)ns;
    *h = 1;
    return m == NVS_READWRITE && fail_open_rw ? ESP_FAIL : ESP_OK;
}
static int find(const char *k)
{
    for (int i = 0; i < NK; i++)
        if (s_kv[i].used && !strcmp(s_kv[i].k, k)) return i;
    return -1;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *len)
{
    (void)h;
    int i = find(k);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    if (*len < s_kv[i].n) return ESP_FAIL;
    memcpy(v, s_kv[i].v, s_kv[i].n);
    *len = s_kv[i].n;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len)
{
    (void)h;
    if (fail_set) return ESP_FAIL;
    int i = find(k);
    for (int j = 0; i < 0 && j < NK; j++)
        if (!s_kv[j].used) i = j;
    s_kv[i].used = 1;
    snprintf(s_kv[i].k, 16, "%s", k);
    memcpy(s_kv[i].v, v, len);
    s_kv[i].n = len;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return fail_commit ? ESP_FAIL : ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k)
{
    (void)h;
    if (fail_erase) return ESP_FAIL;
    int i = find(k);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    s_kv[i].used = 0;
    return ESP_OK;
}

static int fails;
#define CHECK(c, what)                    \
    do {                                  \
        if (!(c)) {                       \
            printf("FAIL: %s\n", what);   \
            fails++;                      \
        }                                 \
    } while (0)

#define V 0x0955
#define P 0x7214
#define I 0
static uint8_t A[64], B[64], C[64], got[64];
static int load(int core)
{
    memset(got, 0xEE, 64);
    return padlayout_load(V, P, I, core, got);
}

int main(void)
{
    memset(A, 0xA1, 64), memset(B, 0xB2, 64), memset(C, 0xC3, 64);
    char k[16];
    padlayout_key(k, V, P, I, -1);
    CHECK(!strcmp(k, "m095572140"), "default key as before");
    padlayout_key(k, V, P, I, 0x04);
    CHECK(!strcmp(k, "m09557214004"), "core key");

    /* nothing stored: automatic, map untouched */
    CHECK(load(0x04) == PADLAYOUT_AUTO && got[0] == 0xEE, "nothing: automatic");
    /* a default: every core and the menu use it */
    CHECK(padlayout_save(V, P, I, -1, A), "save default");
    CHECK(load(0x04) == PADLAYOUT_DEFAULT && got[0] == 0xA1, "CoCo inherits the default");
    CHECK(load(0x01) == PADLAYOUT_DEFAULT && got[0] == 0xA1, "menu: default");
    CHECK(!padlayout_core_has(V, P, I, 0x04), "CoCo has none of its own");
    /* the CoCo's own */
    CHECK(padlayout_save(V, P, I, 0x04, B), "save CoCo's own");
    CHECK(padlayout_core_has(V, P, I, 0x04), "CoCo has its own");
    /* switching cores: each picks its own */
    int seq[] = {0x04, 0x02, 0x04, 0x01, 0x03, 0x04};
    int want_l[] = {PADLAYOUT_CORE, PADLAYOUT_DEFAULT, PADLAYOUT_CORE, PADLAYOUT_DEFAULT, PADLAYOUT_DEFAULT, PADLAYOUT_CORE};
    uint8_t want_b[] = {0xB2, 0xA1, 0xB2, 0xA1, 0xA1, 0xB2};
    for (int i = 0; i < 6; i++) {
        char m[80];
        int l = load(seq[i]);
        snprintf(m, sizeof m, "switch to core 0x%02X: layout %d map %02X", seq[i], l, got[0]);
        CHECK(l == want_l[i] && got[0] == want_b[i], m);
    }
    /* the menu core never uses a core's own, even if one were stored under its id */
    CHECK(padlayout_save(V, P, I, 0x01, C), "a key under the menu's id (shouldn't happen)");
    CHECK(load(0x01) == PADLAYOUT_DEFAULT && got[0] == 0xA1, "menu ignores it");
    CHECK(!padlayout_core_has(V, P, I, 0x01), "menu: never its own");
    padlayout_erase(V, P, I, 0x01);
    /* unknown core: default */
    CHECK(load(-1) == PADLAYOUT_DEFAULT, "unknown core: default");

    /* failures: reported, nothing changed */
    fail_set = 1;
    CHECK(!padlayout_save(V, P, I, 0x04, C), "set failure reported");
    fail_set = 0, fail_commit = 1;
    CHECK(!padlayout_save(V, P, I, 0x03, C), "commit failure reported");
    fail_commit = 0;
    CHECK(load(0x04) == PADLAYOUT_CORE && got[0] == 0xB2, "after the failed save: CoCo's own unchanged");
    padlayout_erase(V, P, I, 0x03); /* (the stub kept the blob a failed commit "lost") */
    fail_erase = 1;
    CHECK(!padlayout_erase(V, P, I, 0x04), "erase failure reported");
    fail_erase = 0;
    CHECK(load(0x04) == PADLAYOUT_CORE, "after the failed erase: still its own");
    fail_open_rw = 1;
    CHECK(!padlayout_save(V, P, I, 0x04, C) && !padlayout_erase(V, P, I, 0x04), "can't open: both fail");
    fail_open_rw = 0;

    /* delete the CoCo's own: the default again, at once */
    CHECK(padlayout_erase(V, P, I, 0x04), "erase CoCo's own");
    CHECK(load(0x04) == PADLAYOUT_DEFAULT && got[0] == 0xA1, "after deleting: inherits the default");
    CHECK(padlayout_erase(V, P, I, 0x04), "erasing again (none): still true");
    /* without a default: automatic */
    CHECK(padlayout_save(V, P, I, 0x04, B) && padlayout_erase(V, P, I, -1), "own, no default");
    CHECK(load(0x04) == PADLAYOUT_CORE, "own without a default");
    CHECK(padlayout_erase(V, P, I, 0x04) && load(0x04) == PADLAYOUT_AUTO && got[0] == 0xEE, "deleted, no default: automatic");

    /* a stored entry of the wrong size: ignored, the map untouched */
    nvs_handle_t h;
    nvs_open("tl", NVS_READWRITE, &h);
    padlayout_key(k, V, P, I, -1);
    nvs_set_blob(h, k, C, 10);
    CHECK(load(0x04) == PADLAYOUT_AUTO && got[0] == 0xEE, "short entry: automatic, map untouched");

    printf(fails ? "FAILED: %d\n" : "PASS\n", fails);
    return fails != 0;
}
