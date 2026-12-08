/* The game library's hardware-free part. See library.h and docs/LIBRARY.md. */
#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"

bool lib_skip(const char *name, bool dir, bool hidden)
{
    if (!name[0] || name[0] == '.' || name[0] == '_' || hidden) return true;
    if (dir) {
        static const char *const skip[] = {"INFO", "STATES", "SAVES", "OPTS", "System Volume Information"};
        for (size_t i = 0; i < sizeof skip / sizeof skip[0]; i++)
            if (!strcasecmp(name, skip[i])) return true;
    }
    return false;
}

bool lib_alloc(library_t *l)
{
    if (!l->g) l->g = heap_caps_calloc(LIB_GAMES_MAX, sizeof *l->g, MALLOC_CAP_SPIRAM);
    if (!l->dirs) l->dirs = heap_caps_calloc(LIB_DIRS_MAX, sizeof *l->dirs, MALLOC_CAP_SPIRAM);
    return l->g && l->dirs;
}

void lib_clear(library_t *l)
{
    l->n = l->ndirs = 0;
    l->full = false;
}

int lib_add_dir(library_t *l, const char *path)
{
    if (l->ndirs >= LIB_DIRS_MAX || strlen(path) >= LIB_DIR_LEN) {
        l->full = true;
        return -1;
    }
    snprintf(l->dirs[l->ndirs], LIB_DIR_LEN, "%s", path);
    return l->ndirs++;
}

bool lib_add_game(library_t *l, int d, const char *file, const rom_info_t *ri)
{
    if (d < 0 || d >= l->ndirs || l->n >= LIB_GAMES_MAX || strlen(file) >= sizeof l->g[0].ri.file) {
        l->full = true;
        return false;
    }
    lib_game_t *g = &l->g[l->n++];
    memset(g, 0, sizeof *g);
    if (ri) g->ri = *ri;
    snprintf(g->ri.file, sizeof g->ri.file, "%s", file);
    if (!g->ri.name[0]) {
        const char *dot = strrchr(file, '.');
        int len = dot && dot != file ? (int)(dot - file) : (int)strlen(file);
        snprintf(g->ri.name, sizeof g->ri.name, "%.*s", len, file);
    }
    g->dir = (uint16_t)d;
    return true;
}

static const library_t *s_cmp_lib; /* qsort has no context */
static int view_cmp(const void *a, const void *b)
{
    const lib_game_t *x = &s_cmp_lib->g[*(const int *)a], *y = &s_cmp_lib->g[*(const int *)b];
    int c = strcasecmp(x->ri.name, y->ri.name);
    if (!c) c = strcasecmp(s_cmp_lib->dirs[x->dir], s_cmp_lib->dirs[y->dir]);
    if (!c) c = strcasecmp(x->ri.file, y->ri.file);
    return c;
}

int lib_view(const library_t *l, bool (*claims)(void *ctx, const char *file), void *ctx, int *out, int max)
{
    int n = 0;
    for (int i = 0; i < l->n && n < max; i++)
        if (claims(ctx, l->g[i].ri.file)) out[n++] = i;
    s_cmp_lib = l;
    qsort(out, n, sizeof *out, view_cmp);
    return n;
}

bool lib_view_dup(const library_t *l, const int *v, int n, int k)
{
    const char *t = l->g[v[k]].ri.name;
    return (k > 0 && !strcasecmp(l->g[v[k - 1]].ri.name, t)) || (k + 1 < n && !strcasecmp(l->g[v[k + 1]].ri.name, t));
}

int lib_find(const library_t *l, const char *dir, const char *file)
{
    for (int i = 0; i < l->n; i++)
        if (!strcasecmp(l->g[i].ri.file, file) && !strcasecmp(l->dirs[l->g[i].dir], dir)) return i;
    return -1;
}

void lib_path(const library_t *l, int i, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", l->dirs[l->g[i].dir], l->g[i].ri.file);
}

const char *lib_dir_short(const library_t *l, int i)
{
    const char *d = l->dirs[l->g[i].dir], *s = strrchr(d, '/');
    return s && s[1] ? s + 1 : d;
}
