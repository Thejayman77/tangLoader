/* System-ROM descriptors: see sysrom.h. */
#include "sysrom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "shell.h"
#include "storage.h"

#define R_SYSROM 0xF00

int sysrom_parse(const uint8_t *d, size_t n, sysrom_t *out, int max)
{
    size_t e = 0;
    while (e < n && d[e]) e++; /* the text ends at the first NUL, or the block's end */
    const char *p = (const char *)d, *end = p + e;
    if (e < 4 || memcmp(p, "SR1\n", 4)) return 0;
    p += 4;
    int c = 0;
    while (p < end) {
        const char *nl = memchr(p, '\n', end - p);
        if (!nl) return -1; /* every line ends with a newline */
        const char *eq = memchr(p, '=', nl - p), *at = eq ? memchr(eq, '@', nl - eq) : NULL;
        if (c >= max || !eq || !at || eq == p || (size_t)(eq - p) >= SYSROM_PATH) return -1;
        sysrom_t *r = &out[c];
        memcpy(r->path, p, eq - p);
        r->path[eq - p] = 0;
        if (r->path[0] == '/' || strstr(r->path, "..") || strchr(r->path, ':') || !strchr(r->path, '/'))
            return -1; /* relative to a volume's root, inside a folder */
        char num[16];
        if (at - eq - 1 < 1 || at - eq - 1 > 8 || nl - at - 1 < 1 || nl - at - 1 > 8) return -1;
        memcpy(num, eq + 1, at - eq - 1), num[at - eq - 1] = 0;
        char *ne;
        unsigned long sz = strtoul(num, &ne, 10);
        if (*ne || num[0] < '0' || num[0] > '9') return -1;
        memcpy(num, at + 1, nl - at - 1), num[nl - at - 1] = 0;
        unsigned long ad = strtoul(num, &ne, 16);
        if (*ne || !num[0] || num[0] == '-' || num[0] == '+' || num[0] == ' ') return -1;
        if (sz < 1 || ad < 0x200000 || ad + sz > 0x400000) return -1; /* the reserved region */
        r->size = sz, r->addr = ad;
        c++;
        p = nl + 1;
    }
    return c;
}

int sysrom_read_core(uint8_t d[SYSROM_DESC_LEN])
{
    if (shell_version() < 3) return 0;
    /* asked twice, so one lost read does not hide it (as coreopt's) */
    if (shell_creg_r8(R_SYSROM + SYSROM_DESC_LEN - 1) < 0 && shell_creg_r8(R_SYSROM + SYSROM_DESC_LEN - 1) < 0) return 0;
    return shell_creg_block_read(R_SYSROM, d, SYSROM_DESC_LEN) ? 1 : -1;
}

/* ---- hidden folders: every kept descriptor's folders, "A/B\n" each ---- */
static char s_hid[1024];
static bool s_hid_ok;
static uint32_t s_hid_gen, s_drops;

void sysrom_hidden_drop(void) { s_hid_ok = false, s_drops++; }
uint32_t sysrom_gen(void) { return s_drops + storage_gen(); }

static bool has_line(const char *dir, size_t dl)
{
    for (const char *s = s_hid, *e; *s && (e = strchr(s, '\n')); s = e + 1)
        if ((size_t)(e - s) == dl && !strncasecmp(s, dir, dl)) return true;
    return false;
}

static void hid_build(void)
{
    size_t len = 0;
    s_hid[0] = 0;
    static uint8_t d[SYSROM_DESC_LEN];
    static sysrom_t r[SYSROM_MAX];
    for (int id = 0; id <= CORE_ID_MAX; id++) {
        if (!storage_sys_get(id, d)) continue;
        int n = sysrom_parse(d, sizeof d, r, SYSROM_MAX);
        for (int i = 0; i < n; i++) {
            const char *sl = strrchr(r[i].path, '/');
            int fl = (int)(sl - r[i].path);
            char one[SYSROM_PATH + 2];
            snprintf(one, sizeof one, "%.*s\n", fl, r[i].path);
            if (has_line(r[i].path, fl)) continue; /* already there */
            if (len + strlen(one) < sizeof s_hid) {
                memcpy(s_hid + len, one, strlen(one) + 1);
                len += strlen(one);
            }
        }
    }
    s_hid_ok = true;
    s_hid_gen = storage_gen();
}

bool sysrom_hidden_dir(const char *path)
{
    if (!(path[0] >= '0' && path[0] <= '9' && path[1] == ':')) return false;
    path += 2;
    while (*path == '/') path++;
    size_t pl = strlen(path);
    while (pl && path[pl - 1] == '/') pl--;
    if (!pl) return false;
    if (!s_hid_ok || s_hid_gen != storage_gen()) hid_build();
    return has_line(path, pl);
}
