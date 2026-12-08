/* Core-described in-game menu options: see coreopt.h. */
#include "coreopt.h"

#include <stdio.h>
#include <string.h>

#include "esp_rom_crc.h"
#include "nvs.h"
#include "shell.h"

#define R_DESC 0xE00
#define R_VAL 0xEC0
#define DESC_LEN 192

static coreopt_t s_opt[COREOPT_MAX];
static int s_n, s_core = -1;
static uint32_t s_hash;
static uint8_t s_desc[DESC_LEN];
static bool s_desc_ok;

/* one field up to a delimiter in 'ends' (or the end); false if longer than n-1 */
static bool take(const char **p, const char *end, const char *ends, char *out, size_t n)
{
    size_t k = 0;
    while (*p < end && !strchr(ends, **p)) {
        if (k + 1 >= n) return false;
        out[k++] = *(*p)++;
    }
    out[k] = 0;
    return true;
}

int coreopt_parse(const uint8_t *d, size_t n, coreopt_t *out, int max, uint32_t *hash)
{
    size_t i = 0;
    while (i < n && !d[i]) i++;
    size_t e = i;
    while (e < n && d[e]) e++; /* the text ends at the first NUL after it, or the block's end */
    const char *p = (const char *)d + i, *end = (const char *)d + e;
    if (hash) *hash = esp_rom_crc32_le(0, d + i, e - i);
    if (e - i < 4 || (memcmp(p, "TO1\n", 4) && memcmp(p, "TO2\n", 4))) return -1;
    bool v2 = p[2] == '2';
    int maxval = v2 ? COREOPT_VALS : 8;
    p += 4;
    int c = 0;
    while (p < end && c < max) {
        coreopt_t *o = &out[c];
        memset(o, 0, sizeof *o);
        const char *line = p;
        if (v2 && *p == '~') o->game = true, p++;
        bool ok = take(&p, end, "=\n", o->label, sizeof o->label) && p < end && *p == '=' && o->label[0];
        if (ok) p++;
        bool more = ok; /* a value is due: after '=' and after every ',' */
        while (ok && more) {
            if (o->nval >= maxval || !take(&p, end, ",\n", o->val[o->nval], COREOPT_VAL) || !o->val[o->nval][0])
                ok = false; /* too many, too long, or empty ("A,,B", "A,B," or "Label=") */
            else {
                o->nval++;
                more = p < end && *p == ',';
                if (more) p++;
            }
        }
        while (p < end && *p != '\n') p++;
        if (!ok || o->nval < 2) { /* stop: a later option must not take this one's register */
            printf("coreopt: option %d is not valid, it and the ones after it are not shown: %.*s\n", c, (int)(p - line), line);
            break;
        }
        if (p < end) p++;
        c++;
    }
    return c;
}

void coreopt_game_apply(coreopt_t *o, int n, const char *text)
{
    for (int i = 0; i < n; i++) {
        if (!o[i].game) continue;
        o[i].cur = 0;
        size_t ll = strlen(o[i].label);
        for (const char *p = text; p && *p;) {
            const char *e = strchr(p, '\n');
            size_t len = e ? (size_t)(e - p) : strlen(p);
            if (len > 0 && p[len - 1] == '\r') len--;
            if (len > ll && !strncmp(p, o[i].label, ll) && p[ll] == '=')
                for (int v = 0; v < o[i].nval; v++)
                    if (strlen(o[i].val[v]) == len - ll - 1 && !strncmp(p + ll + 1, o[i].val[v], len - ll - 1)) o[i].cur = v;
            p = e ? e + 1 : NULL;
        }
    }
}

int coreopt_game_text(const coreopt_t *o, int n, char *out, size_t cap)
{
    size_t k = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < n; i++)
        if (o[i].game && o[i].cur > 0 && o[i].cur < o[i].nval) {
            int w = snprintf(out + k, cap > k ? cap - k : 0, "%s=%s\n", o[i].label, o[i].val[o[i].cur]);
            if (w > 0 && k + w < cap) k += w;
        }
    return (int)k;
}

int coreopt_game_count(const coreopt_t *o, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++) c += o[i].game;
    return c;
}

int coreopt_game_text_now(char *out, size_t cap) { return coreopt_game_text(s_opt, s_n, out, cap); }
const uint8_t *coreopt_desc(void) { return s_desc_ok ? s_desc : NULL; }
int coreopt_core(void) { return s_n ? s_core : -1; }
void coreopt_forget(void) { s_desc_ok = false, s_n = 0, s_core = -1; }

static void nvs_key(int core_id, char *k) { snprintf(k, 8, "co%02X", core_id & 0xFF); }

/* Does the running core have tl_coreopt? It answers at 0xEBF (the
 * descriptor's last byte). Asked twice, so one lost read does not hide it. */
static bool present(void)
{
    if (shell_version() < 4) return false;
    return shell_creg_r8(R_DESC + DESC_LEN - 1) >= 0 || shell_creg_r8(R_DESC + DESC_LEN - 1) >= 0;
}

/* -1: the core has options but they could not be read; else the count */
static int load(int core_id)
{
    s_n = 0;
    s_core = core_id;
    s_desc_ok = false;
    if (!present()) return 0;
    uint8_t *d = s_desc;
    if (!shell_creg_block_read(R_DESC, d, DESC_LEN)) return -1;
    int n = coreopt_parse(d, DESC_LEN, s_opt, COREOPT_MAX, &s_hash);
    if (n < 0) { /* it answers there, so it is tl_coreopt: a bad read, not "no options" */
        printf("coreopt: core 0x%02X answers at 0xE00 but no TO1/TO2 descriptor came back\n", core_id);
        return -1;
    }
    s_desc_ok = true;
    if (!n) return 0;
    uint8_t v[COREOPT_MAX];
    if (!shell_creg_read(R_VAL, v, n)) return -1;
    for (int i = 0; i < n; i++) s_opt[i].cur = v[i] < s_opt[i].nval ? v[i] : 0;
    s_n = n;
    return n;
}

int coreopt_load(int core_id)
{
    int n = load(core_id);
    return n < 0 ? 0 : n;
}

typedef struct {
    uint32_t hash;
    uint8_t v[COREOPT_MAX];
} saved_t;

bool coreopt_launch(int core_id, const char *game_text)
{
    int n = load(core_id);
    if (n < 0) return false; /* has options, unreadable: the game must not start on a mix */
    if (!n) return true;     /* no options */
    nvs_handle_t h;
    saved_t sv;
    size_t len = sizeof sv;
    char k[8];
    nvs_key(core_id, k);
    bool have = nvs_open("tl", NVS_READONLY, &h) == ESP_OK;
    if (have) {
        have = nvs_get_blob(h, k, &sv, &len) == ESP_OK && len == sizeof sv && sv.hash == s_hash;
        nvs_close(h);
    }
    /* nothing saved, or the core's options changed: its own power-up values;
     * per-game ones from the ROM's file, Auto without one */
    for (int i = 0; i < s_n; i++)
        if (have && !s_opt[i].game && sv.v[i] < s_opt[i].nval) s_opt[i].cur = sv.v[i];
    coreopt_game_apply(s_opt, s_n, game_text);
    uint8_t want[COREOPT_MAX], back[COREOPT_MAX];
    for (int i = 0; i < s_n; i++) want[i] = (uint8_t)s_opt[i].cur;
    /* all of them, then read back: the game starts with every choice or not at all */
    if (!shell_creg_write(R_VAL, want, s_n) || !shell_creg_read(R_VAL, back, s_n) || memcmp(want, back, s_n)) {
        printf("coreopt: core 0x%02X: the saved options could not be set\n", core_id);
        return false;
    }
    return true;
}

int coreopt_count(void) { return s_n; }
const coreopt_t *coreopt_get(int i) { return i >= 0 && i < s_n ? &s_opt[i] : NULL; }

coreopt_result_t coreopt_set(int i, int v)
{
    if (i < 0 || i >= s_n || v < 0 || v >= s_opt[i].nval) return COREOPT_FAILED;
    uint8_t back = 0xFF;
    if (!shell_creg_w8(R_VAL + i, (uint8_t)v) || !shell_creg_read(R_VAL + i, &back, 1) || back != v) return COREOPT_FAILED;
    s_opt[i].cur = v;
    if (s_opt[i].game) return COREOPT_GAME;
    saved_t sv = {.hash = s_hash};
    for (int k = 0; k < s_n; k++) sv.v[k] = (uint8_t)s_opt[k].cur;
    nvs_handle_t h;
    char k[8];
    nvs_key(s_core, k);
    bool saved = nvs_open("tl", NVS_READWRITE, &h) == ESP_OK;
    if (saved) {
        saved = nvs_set_blob(h, k, &sv, sizeof sv) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    if (!saved) printf("coreopt: option %d set in the game but not saved (NVS)\n", i);
    return saved ? COREOPT_SAVED : COREOPT_APPLIED;
}
